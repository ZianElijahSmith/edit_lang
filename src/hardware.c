/* What this computer is made of: hardware_info for programs, :hardware and :locations for the prompt.
 * Linux tells it in small files, most of them in /sys. Here they're only read, and none of them needs root.
 * What a computer doesn't tell is 0, "" or an empty list. Serial numbers are left out: people share this. */
#include "edit.h"
#include "colors.h"
#include "prompt.h"

#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

/* ---------- Tables ---------- */

typedef struct { char **cells; size_t count, size; } Table;   /* row after row */

/* Names come from devices, and a device can say anything. Codes for the terminal become "?". */
static void clean(char *text) {
    for (unsigned char *c = (unsigned char *)text; *c; c++) {
        if (*c < 0x20 || *c == 0x7f) *c = '?';
        else if (*c == 0xc2 && c[1] >= 0x80 && c[1] < 0xa0) { c[0] = '?'; c[1] = '?'; }
    }
}

__attribute__((format(printf, 2, 3)))
static void add_cell(Table *table, const char *format, ...) {
    char text[1024];
    va_list values;
    va_start(values, format);
    vsnprintf(text, sizeof(text), format, values);
    va_end(values);
    clean(text);
    if (table->count == table->size) {
        table->size = table->size ? table->size * 2 : 64;
        char **bigger = realloc(table->cells, table->size * sizeof(*bigger));
        if (!bigger) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        table->cells = bigger;
    }
    table->cells[table->count++] = copy_string(text);
}

static void free_table(Table *table) {
    for (size_t i = 0; i < table->count; i++) free(table->cells[i]);
    free(table->cells);
    *table = (Table){ 0 };
}

static size_t letters_in(const char *text, size_t bytes) {
    size_t letters = 0;
    for (size_t i = 0; i < bytes; i++) letters += ((unsigned char)text[i] & 0xc0) != 0x80;
    return letters;
}

/* How many bytes of the text go on a line with this much room: whole words, if one fits. */
static size_t line_length(const char *text, size_t room) {
    size_t bytes = 0, letters = 0, space = 0;
    for (; text[bytes]; bytes++) {
        if (((unsigned char)text[bytes] & 0xc0) == 0x80) continue;
        if (letters++ == room) return text[bytes] == ' ' || !space ? bytes : space;
        if (text[bytes] == ' ') space = bytes;
    }
    return bytes;
}

static void print_line(const char *left, const char *middle, const char *right, const size_t *widths, size_t columns) {
    fputs(left, stdout);
    for (size_t c = 0; c < columns; c++) {
        for (size_t i = 0; i < widths[c] + 2; i++) fputs("─", stdout);
        fputs(c + 1 < columns ? middle : right, stdout);
    }
    putchar('\n');
}

#define MOST_COLUMNS 3
#define NARROWEST 18   /* a last column with less than this isn't nice to read */

/* The last column gets what's left of the window, and goes on on the next line if that's too little. In a window
 * that's too narrow for a table, like a phone's, the last column goes below the others. */
static void print_table(const char *const *heads, size_t columns, const Table *table) {
    size_t widths[MOST_COLUMNS] = { 0 }, others = 1, last = columns - 1;
    for (size_t c = 0; c < columns; c++) widths[c] = letters_in(heads[c], strlen(heads[c]));
    for (size_t i = 0; i < table->count; i++) {
        size_t letters = letters_in(table->cells[i], strlen(table->cells[i]));
        if (letters > widths[i % columns]) widths[i % columns] = letters;
    }
    for (size_t c = 0; c < last; c++) others += widths[c] + 3;
    size_t window = isatty(STDOUT_FILENO) ? screen_columns() : SIZE_MAX;
    bool narrow = window < others + 3 + (widths[last] < NARROWEST ? widths[last] : NARROWEST);
    if (!narrow && window - others - 3 < widths[last]) widths[last] = window - others - 3;

    if (!narrow) {
        print_line("┌", "┬", "┐", widths, columns);
        for (size_t c = 0; c < columns; c++) {
            printf("│ %s%s%s%*s ", color(COLOR_INFO), heads[c], color_end(), (int)(widths[c] - letters_in(heads[c], strlen(heads[c]))), "");
        }
        printf("│\n");
        print_line("├", "┼", "┤", widths, columns);
    }
    for (size_t i = 0; i + last < table->count && !rt_stop_wanted(); i += columns) {
        const char *rest = table->cells[i + last];
        for (size_t line = 0; line == 0 || *rest; line++) {
            for (size_t c = 0; c < last; c++) {
                const char *cell = line == 0 ? table->cells[i + c] : "";
                size_t space = narrow ? 0 : widths[c] - letters_in(cell, strlen(cell));
                if (narrow && line == 0) printf("%s%s%s%s", c ? "  " : "", c ? "" : color(COLOR_INFO), cell, c ? "" : color_end());
                else if (!narrow) printf("│ %s%*s ", cell, (int)space, "");
            }
            if (narrow && line == 0) putchar('\n');
            size_t room = narrow ? (window > 12 ? window - 5 : 8) : widths[last], bytes = line_length(rest, room);
            if (narrow) printf("    %.*s\n", (int)bytes, rest);
            else printf("│ %.*s%*s │\n", (int)bytes, rest, (int)(widths[last] - letters_in(rest, bytes)), "");
            rest += bytes;
            rest += strspn(rest, " ");
        }
    }
    if (!narrow) print_line("└", "┴", "┘", widths, columns);
}

/* ---------- Reading ---------- */

typedef struct { int level; char kind[16]; long long size, line; } Cache;
typedef struct { char name[96]; long long degrees; } Temperature;
typedef struct { char name[32], model[96]; const char *kind; long long size; } Disk;
typedef struct { char place[32], kind[128], name[256]; unsigned vendor, device; } Device;

#define MOST_CACHES 8
typedef struct {
    char         computer[200], processor[200];
    long long    cores, threads, speed, speed_max;   /* MHz */
    long long    memory, memory_free;                /* bytes */
    Cache        caches[MOST_CACHES];
    size_t       cache_count, temperature_count, disk_count, pci_count, usb_count;
    Temperature *temperatures;
    Disk        *disks;
    Device      *pci, *usb;
} Hardware;

/* Room for one more in a list, filled with 0 */
#define ONE_MORE(list, count) (list = one_more(list, count, sizeof(*(list))), &(list)[(count)++])
static void *one_more(void *list, size_t count, size_t size) {
    if (count % 16 == 0) list = realloc(list, (count + 16) * size);
    if (!list) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    memset((char *)list + count * size, 0, size);
    return list;
}

/* What's in a small file, without the spaces around it. False, and "", if it can't be read. */
__attribute__((format(printf, 3, 4)))
static bool read_small(char *buffer, size_t size, const char *format, ...) {
    char path[600];
    va_list values;
    va_start(values, format);
    vsnprintf(path, sizeof(path), format, values);
    va_end(values);
    buffer[0] = '\0';
    FILE *file = fopen(path, "re");
    if (!file) return false;
    size_t length = fread(buffer, 1, size - 1, file);
    bool fine = !ferror(file);
    fclose(file);
    if (!fine) length = 0;
    buffer[length] = '\0';   /* a file in /proc/device-tree has a 0 at its end */
    length = strlen(buffer);
    while (length > 0 && isspace((unsigned char)buffer[length - 1])) buffer[--length] = '\0';
    size_t start = strspn(buffer, " \t\n");
    memmove(buffer, buffer + start, length - start + 1);
    clean(buffer);
    return fine;
}
#define READ(buffer, ...) read_small(buffer, sizeof(buffer), __VA_ARGS__)

/* The names in a folder, in the order a person expects: 2-7 before 2-10. But 0000:00:14.0, on PCI, is hex: there
 * the letters come after the digits. The caller frees. */
static bool g_hex_names;
static int compare_places(const char *a, const char *b) {
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            char *after_a, *after_b;
            unsigned long x = strtoul(a, &after_a, 10), y = strtoul(b, &after_b, 10);
            if (x != y) return x < y ? -1 : 1;
            a = after_a;
            b = after_b;
        } else if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        else { a++; b++; }
    }
    return (unsigned char)*a - (unsigned char)*b;
}
static int by_place(const struct dirent **a, const struct dirent **b) {
    return g_hex_names ? strcmp((*a)->d_name, (*b)->d_name) : compare_places((*a)->d_name, (*b)->d_name);
}
static int not_hidden(const struct dirent *entry) { return entry->d_name[0] != '.'; }
static size_t names_in(const char *folder, struct dirent ***names) {
    int count = scandir(folder, names, not_hidden, by_place);
    if (count >= 0) return (size_t)count;
    *names = NULL;
    return 0;
}
static void free_names(struct dirent **names, size_t count) {
    for (size_t i = 0; i < count; i++) free(names[i]);
    free(names);
}

static char *read_whole(const char *path) {
    FILE *file = fopen(path, "re");
    char *text = NULL;
    size_t size = 0, used = 0;
    while (file) {
        if (size - used < 2) {
            size = size ? size * 2 : 65536;
            text = realloc(text, size);
            if (!text) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        }
        size_t got = fread(text + used, 1, size - used - 1, file);
        used += got;
        text[used] = '\0';
        if (got == 0) { fclose(file); break; }
    }
    return text;
}

/* In pci.ids and usb.ids a line "8086  Intel Corporation" has lines "<Tab>0a16  Graphics" below it. The kinds of
 * devices look the same, but with "C 03" in front. */
static void find_names(const char *ids, const char *first, const char *second, char *above, size_t above_size, char *below, size_t below_size) {
    char wanted[16];
    above[0] = below[0] = '\0';
    snprintf(wanted, sizeof(wanted), "\n%s  ", first);
    const char *line = ids ? strstr(ids, wanted) : NULL;
    if (!line) return;
    line += strlen(wanted);
    snprintf(above, above_size, "%.*s", (int)strcspn(line, "\n"), line);
    while ((line = strchr(line, '\n')) && (line[1] == '\t' || line[1] == '#')) {
        line++;
        if (line[0] != '\t' || strncmp(line + 1, second, strlen(second)) != 0 || line[1 + strlen(second)] != ' ') continue;
        line += 1 + strlen(second);
        line += strspn(line, " ");
        snprintf(below, below_size, "%.*s", (int)strcspn(line, "\n"), line);
        return;
    }
}

static void read_computer(Hardware *all) {
    char maker[80], model[100];
    READ(maker, "/sys/class/dmi/id/sys_vendor");
    READ(model, "/sys/class/dmi/id/product_name");
    if (!*model) READ(model, "/proc/device-tree/model");
#if defined(__ANDROID__)
    char property[PROP_VALUE_MAX] = "";
    if (__system_property_get("ro.product.manufacturer", property) > 0) snprintf(maker, sizeof(maker), "%s", property);
    if (__system_property_get("ro.product.model", property) > 0) snprintf(model, sizeof(model), "%s", property);
#endif
    bool twice = strncasecmp(model, maker, strlen(maker)) == 0;   /* "Raspberry Pi ..." of the maker "Raspberry Pi" */
    snprintf(all->computer, sizeof(all->computer), "%s%s%s", twice ? "" : maker, twice || !*maker || !*model ? "" : " ", model);
    clean(all->computer);
}

/* ARM processors only tell a number. A phone has two or three kinds in it. */
static const char *arm_name(unsigned part) {
    static const struct { unsigned part; const char *name; } NAMES[] = {
        { 0xb76, "ARM1176" }, { 0xc07, "Cortex-A7" }, { 0xc08, "Cortex-A8" }, { 0xc09, "Cortex-A9" }, { 0xc0f, "Cortex-A15" },
        { 0xd03, "Cortex-A53" }, { 0xd04, "Cortex-A35" }, { 0xd05, "Cortex-A55" }, { 0xd07, "Cortex-A57" }, { 0xd08, "Cortex-A72" },
        { 0xd09, "Cortex-A73" }, { 0xd0a, "Cortex-A75" }, { 0xd0b, "Cortex-A76" }, { 0xd0c, "Neoverse-N1" }, { 0xd0d, "Cortex-A77" },
        { 0xd41, "Cortex-A78" }, { 0xd44, "Cortex-X1" }, { 0xd46, "Cortex-A510" }, { 0xd47, "Cortex-A710" }, { 0xd48, "Cortex-X2" },
        { 0xd4d, "Cortex-A715" }, { 0xd4e, "Cortex-X3" }, { 0xd80, "Cortex-A520" }, { 0xd81, "Cortex-A720" }, { 0xd82, "Cortex-X4" },
    };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) if (NAMES[i].part == part) return NAMES[i].name;
    return NULL;
}

/* The value of the first line "name : value" */
static bool cpu_line(const char *info, const char *name, char *buffer, size_t size) {
    buffer[0] = '\0';
    for (const char *line = info; line && *line; line = strchr(line, '\n'), line = line ? line + 1 : NULL) {
        if (strncmp(line, name, strlen(name)) != 0) continue;
        const char *value = line + strlen(name);
        value += strspn(value, " \t");
        if (*value != ':') continue;
        value++;
        value += strspn(value, " \t");
        snprintf(buffer, size, "%.*s", (int)strcspn(value, "\n"), value);
        return true;
    }
    return false;
}

static void read_processor(Hardware *all) {
    char *info = read_whole("/proc/cpuinfo"), text[100];
    if (!cpu_line(info, "model name", all->processor, sizeof(all->processor))) {
        struct { unsigned part; int count; } kinds[8];
        size_t kind_count = 0, used = 0;
        for (const char *at = info; at && (at = strstr(at, "CPU part")); at++) {
            const char *value = strchr(at, ':');
            unsigned part = value ? (unsigned)strtoul(value + 1, NULL, 16) : 0;
            size_t k = 0;
            while (k < kind_count && kinds[k].part != part) k++;
            if (k == 8) continue;
            if (k == kind_count) { kinds[k].part = part; kinds[k].count = 0; kind_count++; }
            kinds[k].count++;
        }
        for (size_t k = 0; k < kind_count && used < sizeof(all->processor) - 40; k++) {
            const char *name = arm_name(kinds[k].part);
            used += (size_t)snprintf(all->processor + used, sizeof(all->processor) - used, "%s%d x ", k ? ", " : "", kinds[k].count);
            if (name) used += (size_t)snprintf(all->processor + used, sizeof(all->processor) - used, "ARM %s", name);
            else used += (size_t)snprintf(all->processor + used, sizeof(all->processor) - used, "ARM part 0x%x", kinds[k].part);
        }
    }
    clean(all->processor);

    long there = sysconf(_SC_NPROCESSORS_CONF);
    all->threads = sysconf(_SC_NPROCESSORS_ONLN);
    long long *seen = one_more(NULL, 0, sizeof(*seen) * (size_t)(there > 0 ? there : 1));   /* package and core, once each */
    for (long cpu = 0; cpu < there; cpu++) {
        if (READ(text, "/sys/devices/system/cpu/cpu%ld/topology/core_id", cpu)) {
            long long core = atoll(text);
            READ(text, "/sys/devices/system/cpu/cpu%ld/topology/physical_package_id", cpu);
            core += atoll(text) * 1000000;
            long long i = 0;
            while (i < all->cores && seen[i] != core) i++;
            if (i == all->cores) seen[all->cores++] = core;
        }
        if (READ(text, "/sys/devices/system/cpu/cpu%ld/cpufreq/scaling_cur_freq", cpu) && atoll(text) / 1000 > all->speed) all->speed = atoll(text) / 1000;
        if (READ(text, "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", cpu) && atoll(text) / 1000 > all->speed_max) all->speed_max = atoll(text) / 1000;
    }
    free(seen);
    if (all->cores == 0) all->cores = all->threads;
    if (all->speed == 0 && cpu_line(info, "cpu MHz", text, sizeof(text))) all->speed = atoll(text);   /* in a virtual machine */
    free(info);

    for (int i = 0; i < MOST_CACHES; i++) {
        Cache *cache = &all->caches[all->cache_count];
        if (!READ(text, "/sys/devices/system/cpu/cpu0/cache/index%d/size", i)) break;
        cache->size = atoll(text) * (strchr(text, 'M') ? 1 << 20 : 1 << 10);
        READ(text, "/sys/devices/system/cpu/cpu0/cache/index%d/level", i);
        cache->level = atoi(text);
        READ(text, "/sys/devices/system/cpu/cpu0/cache/index%d/coherency_line_size", i);
        cache->line = atoll(text);
        READ(text, "/sys/devices/system/cpu/cpu0/cache/index%d/type", i);
        snprintf(cache->kind, sizeof(cache->kind), "%s", *text == 'D' ? "data" : *text == 'I' ? "code" : "both");
        all->cache_count++;
    }
}

static void read_memory(Hardware *all) {
    char *info = read_whole("/proc/meminfo"), text[60];
    if (cpu_line(info, "MemTotal", text, sizeof(text))) all->memory = atoll(text) * 1024;
    if (cpu_line(info, "MemAvailable", text, sizeof(text))) all->memory_free = atoll(text) * 1024;
    if (all->memory == 0) all->memory = (long long)sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE);
    free(info);
}

/* A whole number of degrees, from thousandths of one. Some phones tell whole degrees, others tenths. */
static long long whole_degrees(const char *text) {
    long long value = atoll(text), size = value < 0 ? -value : value;
    return size >= 1000 ? (value + (value < 0 ? -500 : 500)) / 1000 : size > 150 ? value / 10 : value;
}

static void read_temperatures(Hardware *all) {
    struct dirent **names;
    char text[60], chip[40], label[40];
    size_t count = names_in("/sys/class/hwmon", &names);
    for (size_t i = 0; i < count; i++) {
        READ(chip, "/sys/class/hwmon/%s/name", names[i]->d_name);
        for (int n = 1; n <= 64; n++) {
            if (!READ(text, "/sys/class/hwmon/%s/temp%d_input", names[i]->d_name, n) || !*text) { if (n > 16) break; continue; }
            READ(label, "/sys/class/hwmon/%s/temp%d_label", names[i]->d_name, n);
            Temperature *now = ONE_MORE(all->temperatures, all->temperature_count);
            snprintf(now->name, sizeof(now->name), "%s%s%s", chip, *label ? " " : "", label);
            now->degrees = whole_degrees(text);
        }
    }
    free_names(names, count);
    if (all->temperature_count) return;   /* the zones are the same sensors again */
    count = names_in("/sys/class/thermal", &names);
    for (size_t i = 0; i < count; i++) {
        if (strncmp(names[i]->d_name, "thermal_zone", 12) != 0) continue;
        if (!READ(text, "/sys/class/thermal/%s/temp", names[i]->d_name) || !*text) continue;
        Temperature *now = ONE_MORE(all->temperatures, all->temperature_count);
        READ(now->name, "/sys/class/thermal/%s/type", names[i]->d_name);
        now->degrees = whole_degrees(text);
    }
    free_names(names, count);
}

static void read_disks(Hardware *all) {
    struct dirent **names;
    char text[60], path[300];
    size_t count = names_in("/sys/block", &names);
    for (size_t i = 0; i < count; i++) {
        const char *name = names[i]->d_name;
        snprintf(path, sizeof(path), "/sys/block/%s/device", name);   /* only real ones have it, and "loop0" doesn't */
        if (access(path, F_OK) != 0 || strncmp(name, "sr", 2) == 0 || strstr(name, "boot") || strstr(name, "rpmb")) continue;
        if (!READ(text, "/sys/block/%s/size", name) || atoll(text) == 0) continue;
        Disk *disk = ONE_MORE(all->disks, all->disk_count);
        snprintf(disk->name, sizeof(disk->name), "%.31s", name);
        disk->size = atoll(text) * 512;
        if (!READ(disk->model, "/sys/block/%s/device/model", name)) READ(disk->model, "/sys/block/%s/device/name", name);
        disk->kind = READ(text, "/sys/block/%s/queue/rotational", name) && *text == '1' ? "spinning" : "solid state";
    }
    free_names(names, count);
}

static void join_names(char *buffer, size_t size, const char *maker, const char *name) {
    snprintf(buffer, size, "%s%s%s", maker, *maker && *name ? " " : "", name);
    clean(buffer);
}

static void read_devices(Hardware *all) {
    struct dirent **names;
    char text[60], maker[120], name[130], vendor[8], number[8];
    g_hex_names = true;
    size_t count = names_in("/sys/bus/pci/devices", &names);
    g_hex_names = false;
    char *ids = count ? read_whole(location_path(find_location("__pci_names__"))) : NULL;
    for (size_t i = 0; i < count; i++) {
        if (!READ(text, "/sys/bus/pci/devices/%s/vendor", names[i]->d_name)) continue;
        Device *device = ONE_MORE(all->pci, all->pci_count);
        snprintf(device->place, sizeof(device->place), "%.31s", names[i]->d_name);
        device->vendor = (unsigned)strtoul(text, NULL, 16) & 0xffff;
        READ(text, "/sys/bus/pci/devices/%s/device", names[i]->d_name);
        device->device = (unsigned)strtoul(text, NULL, 16) & 0xffff;
        READ(text, "/sys/bus/pci/devices/%s/class", names[i]->d_name);
        unsigned kind = (unsigned)strtoul(text, NULL, 16);   /* 0x030000: 03 is a display, and its 00 a VGA one */
        snprintf(vendor, sizeof(vendor), "C %02x", kind >> 16 & 0xff);
        snprintf(number, sizeof(number), "%02x", kind >> 8 & 0xff);
        find_names(ids, vendor, number, maker, sizeof(maker), name, sizeof(name));
        snprintf(device->kind, sizeof(device->kind), "%.127s", *name ? name : maker);
        clean(device->kind);
        snprintf(vendor, sizeof(vendor), "%04x", device->vendor);
        snprintf(number, sizeof(number), "%04x", device->device);
        find_names(ids, vendor, number, maker, sizeof(maker), name, sizeof(name));
        join_names(device->name, sizeof(device->name), maker, name);
    }
    free(ids);
    free_names(names, count);

    count = names_in("/sys/bus/usb/devices", &names);
    ids = count ? read_whole(location_path(find_location("__usb_names__"))) : NULL;
    for (size_t i = 0; i < count; i++) {
        if (!READ(text, "/sys/bus/usb/devices/%s/idVendor", names[i]->d_name)) continue;   /* a part of a device */
        Device *device = ONE_MORE(all->usb, all->usb_count);
        snprintf(device->place, sizeof(device->place), "%.31s", names[i]->d_name);
        device->vendor = (unsigned)strtoul(text, NULL, 16) & 0xffff;
        READ(text, "/sys/bus/usb/devices/%s/idProduct", names[i]->d_name);
        device->device = (unsigned)strtoul(text, NULL, 16) & 0xffff;
        snprintf(vendor, sizeof(vendor), "%04x", device->vendor);
        snprintf(number, sizeof(number), "%04x", device->device);
        find_names(ids, vendor, number, maker, sizeof(maker), name, sizeof(name));
        /* Its own name says more than the list. The maker it tells is left out: some put a serial number there. */
        char own[130];
        if (READ(own, "/sys/bus/usb/devices/%s/product", names[i]->d_name) && *own) snprintf(name, sizeof(name), "%s", own);
        join_names(device->name, sizeof(device->name), maker, name);
    }
    free(ids);
    free_names(names, count);
}

static void read_hardware(Hardware *all) {
    *all = (Hardware){ 0 };
    read_computer(all);
    read_processor(all);
    read_memory(all);
    read_temperatures(all);
    read_disks(all);
    read_devices(all);
}

static void free_hardware(Hardware *all) {
    free(all->temperatures);
    free(all->disks);
    free(all->pci);
    free(all->usb);
}

/* ---------- For programs ---------- */

static int64_t list_of_devices(Runtime *rt, const Device *devices, size_t count, bool with_kind) {
    int64_t list = rt_list_new();
    for (size_t i = 0; i < count; i++) {
        int64_t map = rt_map_new();
        rt_map_put(rt, map, "place", rt_new_text(devices[i].place));
        rt_map_put(rt, map, "vendor", devices[i].vendor);
        rt_map_put(rt, map, "device", devices[i].device);
        if (with_kind) rt_map_put(rt, map, "kind", rt_new_text(devices[i].kind));
        rt_map_put(rt, map, "name", rt_new_text(devices[i].name));
        rt_builtin_list_add(rt, list, map);
    }
    return list;
}

int64_t rt_builtin_hardware_info(Runtime *rt) {
    Hardware all;
    read_hardware(&all);
    int64_t map = rt_map_new(), caches = rt_list_new(), temperatures = rt_list_new(), disks = rt_list_new();
    rt_map_put(rt, map, "computer", rt_new_text(all.computer));
    rt_map_put(rt, map, "processor", rt_new_text(all.processor));
    rt_map_put(rt, map, "cores", all.cores);
    rt_map_put(rt, map, "threads", all.threads);
    rt_map_put(rt, map, "speed", all.speed);
    rt_map_put(rt, map, "speed_max", all.speed_max);
    for (size_t i = 0; i < all.cache_count; i++) {
        int64_t cache = rt_map_new();
        rt_map_put(rt, cache, "level", all.caches[i].level);
        rt_map_put(rt, cache, "kind", rt_new_text(all.caches[i].kind));
        rt_map_put(rt, cache, "size", all.caches[i].size);
        rt_map_put(rt, cache, "line", all.caches[i].line);
        rt_builtin_list_add(rt, caches, cache);
    }
    rt_map_put(rt, map, "caches", caches);
    rt_map_put(rt, map, "memory", all.memory);
    rt_map_put(rt, map, "memory_free", all.memory_free);
    for (size_t i = 0; i < all.temperature_count; i++) {
        int64_t temperature = rt_map_new();
        rt_map_put(rt, temperature, "name", rt_new_text(all.temperatures[i].name));
        rt_map_put(rt, temperature, "degrees", all.temperatures[i].degrees);
        rt_builtin_list_add(rt, temperatures, temperature);
    }
    rt_map_put(rt, map, "temperatures", temperatures);
    for (size_t i = 0; i < all.disk_count; i++) {
        int64_t disk = rt_map_new();
        rt_map_put(rt, disk, "name", rt_new_text(all.disks[i].name));
        rt_map_put(rt, disk, "model", rt_new_text(all.disks[i].model));
        rt_map_put(rt, disk, "kind", rt_literal(all.disks[i].kind));
        rt_map_put(rt, disk, "size", all.disks[i].size);
        rt_builtin_list_add(rt, disks, disk);
    }
    rt_map_put(rt, map, "disks", disks);
    rt_map_put(rt, map, "pci", list_of_devices(rt, all.pci, all.pci_count, true));
    rt_map_put(rt, map, "usb", list_of_devices(rt, all.usb, all.usb_count, false));
    free_hardware(&all);
    return map;
}

/* ---------- For the prompt ---------- */

static const char *size_text(long long bytes, char *buffer, size_t size) {
    static const char *const UNITS[] = { "bytes", "KB", "MB", "GB", "TB", "PB" };
    double value = (double)bytes;
    size_t unit = 0;
    while (value >= 1024 && unit < 5) { value /= 1024; unit++; }
    snprintf(buffer, size, value == (double)(long long)value ? "%.0f %s" : "%.1f %s", value, UNITS[unit]);
    return buffer;
}

static void show_devices(const char *title, const Device *devices, size_t count) {
    static const char *const HEADS[] = { "Place", "Number", "What it is" };
    if (!count) return;
    Table table = { 0 };
    for (size_t i = 0; i < count; i++) {
        const Device *device = &devices[i];
        add_cell(&table, "%s", device->place);
        add_cell(&table, "%04x:%04x", device->vendor, device->device);
        add_cell(&table, "%s%s%s", device->kind, *device->kind && *device->name ? ": " : "", *device->name || *device->kind ? device->name : "(no name)");
    }
    printf("\n%s\n", title);
    print_table(HEADS, 3, &table);
    free_table(&table);
}

/* :hardware */
void show_hardware(void) {
    static const char *const HEADS[] = { "What", "This computer" };
    Hardware all;
    Table table = { 0 };
    char size[40], other[40], line[600];
    read_hardware(&all);
#define ROW(what, ...) (add_cell(&table, "%s", what), add_cell(&table, __VA_ARGS__))
    if (*all.computer) ROW("Computer", "%s", all.computer);
    if (*all.processor) ROW("Processor", "%s", all.processor);
    ROW("Cores", "%lld core%s, %lld thread%s", all.cores, all.cores == 1 ? "" : "s", all.threads, all.threads == 1 ? "" : "s");
    if (all.speed && all.speed_max) ROW("Speed", "%lld MHz now, %lld MHz at most", all.speed, all.speed_max);
    else if (all.speed || all.speed_max) ROW("Speed", "%lld MHz", all.speed ? all.speed : all.speed_max);
    size_t used = 0;
    for (size_t i = 0; i < all.cache_count; i++) {
        const Cache *cache = &all.caches[i];
        bool both = strcmp(cache->kind, "both") == 0;
        used += (size_t)snprintf(line + used, sizeof(line) - used, "%sL%d%s%s %s", i ? ", " : "", cache->level, both ? "" : " ", both ? "" : cache->kind, size_text(cache->size, size, sizeof(size)));
    }
    if (used) ROW("Caches", "%s; %lld bytes per line", line, all.caches[0].line);
    if (all.memory) ROW("Memory", all.memory_free ? "%s, %s of it available" : "%s", size_text(all.memory, size, sizeof(size)), size_text(all.memory_free, other, sizeof(other)));
    for (size_t i = 0; i < all.temperature_count; i++) ROW("Temperature", "%lld °C  %s", all.temperatures[i].degrees, all.temperatures[i].name);
    for (size_t i = 0; i < all.disk_count; i++) {
        const Disk *disk = &all.disks[i];
        ROW("Disk", "%s: %s, %s%s%s", disk->name, size_text(disk->size, size, sizeof(size)), disk->kind, *disk->model ? ", " : "", disk->model);
    }
#undef ROW
    print_table(HEADS, 2, &table);
    free_table(&table);
    show_devices("PCI devices (built in)", all.pci, all.pci_count);
    show_devices("USB devices", all.usb, all.usb_count);
    printf("%s(hardware_info() gives this to a program; :locations shows where it comes from)%s\n", color(COLOR_INFO), color_end());
    fflush(stdout);
    free_hardware(&all);
}

/* :locations. What can be read depends on who you are and on the computer, so it's tried now. */
void show_locations(void) {
    static const char *const HEADS[] = { "Variable", "Where", "What it tells you" };
    static const char *const TITLES[] = { "You can read these now", "These need root or a group", "Not on this computer" };
    for (LocationState state = LOCATION_READABLE; state <= LOCATION_MISSING; state++) {
        Table table = { 0 };
        const Location *location;
        for (size_t i = 0; (location = location_at(i)); i++) {
            char who[100];
            if (location_state(location, who, sizeof(who)) != state) continue;
            add_cell(&table, "%s", location->name);
            add_cell(&table, "%s%s", location_path(location), location->flags & LOCATION_NUMBERED ? "0, 1, ..." : "");
            if (state == LOCATION_CLOSED) add_cell(&table, "%s (%s)", location->text, who);
            else add_cell(&table, "%s", location->text);
        }
        if (table.count) {
            printf("%s%s\n", state == LOCATION_READABLE ? "" : "\n", TITLES[state]);
            print_table(HEADS, 3, &table);
        }
        free_table(&table);
    }
    printf("%s", color(COLOR_INFO));
    printf("Careful as root: writing to physical memory, ports, msr or a disk can stop the computer or destroy data.\n");
    printf("(each is a text: read_file(__cpu_info__), list_folder(__pci__), \"#{__i2c__}1\"; :help __pci__ explains one)%s\n", color_end());
    fflush(stdout);
}
