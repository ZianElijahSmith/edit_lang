/* Where Linux tells about the hardware. Each place has a special name, like __pci__, whose value is its path.
 * melbox check uses this list too, to know which of them a program opens.
 *
 * This file, locations.c, is used by ast.c, colors.c, hardware.c, help.c, runtime.c and sandbox/src/check.c. What they use is
 * declared in edit.h. */
#include "edit.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <grp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const Location LOCATIONS[] = {
    { "__computer__",     "/sys/class/dmi/id", NULL, "maker and model of the computer", 0 },
    { "__cpu__",          "/sys/devices/system/cpu", NULL, "each core: its speed, caches, known flaws", 0 },
    { "__cpu_info__",     "/proc/cpuinfo", NULL, "the processor's name and features", 0 },
    { "__interrupts__",   "/proc/interrupts", NULL, "which device interrupts which core", 0 },
    { "__memory_map__",   "/proc/self/maps", NULL, "where edit's own code and memory are", 0 },
    { "__thermal__",      "/sys/class/thermal", NULL, "temperatures, in thousandths of a degree", 0 },
    { "__sensors__",      "/sys/class/hwmon", NULL, "temperatures, fans, voltages", 0 },
    { "__disks__",        "/sys/block", NULL, "disks: their size, and whether they spin", 0 },
    { "__pci__",          "/sys/bus/pci/devices", NULL, "the devices built in: graphics, network, sound", 0 },
    { "__pci_names__",    "/usr/share/misc/pci.ids", NULL, "what their numbers mean: 8086 is Intel", 0 },
    { "__usb__",          "/sys/bus/usb/devices", NULL, "the devices plugged in", 0 },
    { "__usb_names__",    "/usr/share/misc/usb.ids", NULL, "what their numbers mean", 0 },
    { "__device_tree__",  "/proc/device-tree", NULL, "the whole board of a Raspberry Pi or a phone", 0 },
    { "__serial__",       "/dev/ttyS", NULL, "serial ports of the computer itself", LOCATION_NUMBERED },
    { "__serial_usb__",   "/dev/ttyUSB", NULL, "serial ports on USB: Arduino, routers, a Pi", LOCATION_NUMBERED },
    { "__i2c__",          "/dev/i2c-", NULL, "sensors and small chips on an I2C bus", LOCATION_NUMBERED },
    { "__gpio__",         "/dev/gpiochip", NULL, "the pins of a Raspberry Pi", LOCATION_NUMBERED },
    { "__input_event__",  "/dev/input/event", NULL, "raw keys and movements: keyboard, mouse", LOCATION_NUMBERED },
    { "__hidraw__",       "/dev/hidraw", NULL, "raw data of USB keyboards, mice and pads", LOCATION_NUMBERED },
    { "__msr__",          "/dev/cpu/0/msr", NULL, "the processor's inner registers (of core 0)", LOCATION_ROOT },
    { "__acpi__",         "/sys/firmware/acpi/tables", "/sys/firmware/acpi/tables/DSDT", "the BIOS's tables, as binaries", 0 },
    { "__dmi__",          "/sys/firmware/dmi/tables", "/sys/firmware/dmi/tables/DMI", "what the BIOS knows of the parts, as a binary", 0 },
    { "__physical_map__", "/proc/iomem", NULL, "which device is at which physical address", LOCATION_ROOT },
    { "__physical_memory__", "/dev/mem", NULL, "the physical memory itself", LOCATION_ROOT },
    { "__ports__",        "/dev/port", NULL, "the I/O ports of x86", LOCATION_ROOT },
};
#define LOCATION_COUNT (sizeof(LOCATIONS) / sizeof(LOCATIONS[0]))

/* Location number "index", or NULL past the end: for going through all of them. */
const Location *location_at(size_t index) { return index < LOCATION_COUNT ? &LOCATIONS[index] : NULL; }

/* Finds one by its name, like __pci__. */
const Location *find_location(const char *name) {
    for (size_t i = 0; i < LOCATION_COUNT; i++) if (strcmp(LOCATIONS[i].name, name) == 0) return &LOCATIONS[i];
    return NULL;
}

/* Some kinds of Linux keep the lists of names in another folder */
const char *location_path(const Location *location) {
    static const struct { const char *usual, *other; } MOVED[] = {
        { "/usr/share/misc/pci.ids", "/usr/share/hwdata/pci.ids" },
        { "/usr/share/misc/usb.ids", "/usr/share/hwdata/usb.ids" },
    };
    for (size_t i = 0; i < sizeof(MOVED) / sizeof(MOVED[0]); i++)
        if (strcmp(MOVED[i].usual, location->path) == 0 && access(MOVED[i].usual, F_OK) != 0 && access(MOVED[i].other, F_OK) == 0) return MOVED[i].other;
    return location->path;
}

/* The first of "/dev/ttyUSB0", "/dev/ttyUSB1", ... that's there */
static bool first_numbered(const char *path, char *found, size_t size) {
    char folder[128];
    const char *start = strrchr(path, '/') + 1;
    /* printf wants the length for .* as an int, and the difference between two addresses has 64 bits */
    snprintf(folder, sizeof(folder), "%.*s", (int)(start - path - 1), path);
    DIR *names = opendir(folder);
    if (!names) { snprintf(found, size, "%s0", path); return errno == EACCES; }   /* Android doesn't list /dev */
    long first = -1;   /* long is what atol gives. With a sign, because 0 is a real number here (ttyUSB0), so "none yet" has to be -1 */
    for (const struct dirent *entry; (entry = readdir(names));) {
        const char *number = entry->d_name + strlen(start);
        /* (unsigned char): isdigit wants 0 to 255. A char can be negative, for letters outside ASCII, and C doesn't allow that */
        if (strncmp(entry->d_name, start, strlen(start)) != 0 || !isdigit((unsigned char)*number)) continue;
        if (first < 0 || atol(number) < first) first = atol(number);
    }
    closedir(names);
    snprintf(found, size, "%s%ld", path, first);
    return first >= 0;
}

/* Can it be read now? "who" gets who can, if not: "root", or "root, group dialout". */
LocationState location_state(const Location *location, char *who, size_t size) {
    char path[300];
    snprintf(path, sizeof(path), "%s", location->probe ? location->probe : location_path(location));
    snprintf(who, size, "root");
    if ((location->flags & LOCATION_NUMBERED) && !first_numbered(location->path, path, sizeof(path))) return LOCATION_MISSING;
    struct stat about;
    if (stat(path, &about) != 0) return errno == EACCES || errno == EPERM ? LOCATION_CLOSED : LOCATION_MISSING;
    if (location->flags & LOCATION_ROOT) return geteuid() == 0 ? LOCATION_READABLE : LOCATION_CLOSED;
    if (access(path, S_ISDIR(about.st_mode) ? R_OK | X_OK : R_OK) == 0) return LOCATION_READABLE;
    /* The struct belongs to the C library, and its next getgrgid overwrites it. So it's read right here, and not freed. */
    const struct group *group = (about.st_mode & S_IRGRP) && about.st_gid != 0 ? getgrgid(about.st_gid) : NULL;
    if (group) snprintf(who, size, "root, group %s", group->gr_name);
    return LOCATION_CLOSED;
}
