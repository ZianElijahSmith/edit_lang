/* The programs that run on this computer: process_list and process_info for programs, :processes for the prompt.
 * Linux shows each of them as a folder of small files in /proc, and that's where all of this comes from.
 *
 * This file, processes.c, is used by builtins.c and prompt.c. What they use is declared in edit.h and prompt.h. */
#include "edit.h"
#include "colors.h"
#include "prompt.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define CALLER __builtin_return_address(0)
#define COMMAND_SHOWN 20   /* :processes without a name shows this many */

/* long long and not int64_t, because sscanf fills some of these in. It gets addresses and believes "%lld", which means exactly long long.
 * The numbers become words of edit in the end, so pid isn't a pid_t.
 *
 * user is a long because it has to hold -1 for "unknown" besides every user's number. Those are 32 bits without a sign (uid_t), so an int
 * is too small for them, and in a uid_t the -1 would be 4294967295. */
typedef struct {
    long long pid, parent, threads, memory, cpu_time, started;
    long      user;
    char      state;
    char      name[64];
    char     *command;   /* with its arguments; "" for a part of Linux itself */
} Process;

/* What's in /proc/PID/FILE, as new memory with a 0 behind it, or NULL */
/* size_t *length can be NULL, for files that are text. cmdline has a 0 behind each of its words, so there strlen would stop after the
 * first. */
static char *read_about(long long pid, const char *file, size_t *length) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%lld/%s", pid, file);
    FILE *from = fopen(path, "re");
    if (!from) return NULL;
    size_t size = 1024, used = 0;
    char *text = rt_take_memory(size);
    for (size_t got; (got = fread(text + used, 1, size - used - 1, from)) > 0;) {
        used += got;
        if (size - used > 1) continue;
        char *bigger = rt_take_memory(size * 2);
        memcpy(bigger, text, used);
        free(text);
        text = bigger;
        size *= 2;
    }
    bool failed = ferror(from) != 0;   /* it ended in the meantime */
    fclose(from);
    if (failed) { free(text); return NULL; }
    text[used] = '\0';
    if (length) *length = used;
    return text;
}

/* False: there's no such process, or it has just ended. The caller frees the command. */
static bool read_process(long long pid, Process *out) {
    *out = (Process){ .pid = pid, .user = -1 };
    char *about = read_about(pid, "stat", NULL);
    if (!about) return false;
    /* 1234 (its name) S 1 ...: the name can have spaces and ")" in it, so the last ")" is where it ends */
    char *name = strchr(about, '('), *end = strrchr(about, ')');
    unsigned long long user_time = 0, system_time = 0, start = 0;
    long long pages = 0;
    bool fine = name && end && end > name &&
        sscanf(end + 1, " %c %lld %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %lld %*d %llu %*u %lld",
               &out->state, &out->parent, &user_time, &system_time, &out->threads, &start, &pages) == 7;
    if (fine) snprintf(out->name, sizeof(out->name), "%.*s", (int)(end - name - 1), name + 1);
    free(about);
    if (!fine) return false;

    long long ticks = sysconf(_SC_CLK_TCK), page = sysconf(_SC_PAGESIZE);
    struct timespec now, since_boot;
    clock_gettime(CLOCK_REALTIME, &now);
    clock_gettime(CLOCK_BOOTTIME, &since_boot);
    out->memory = pages * page;
    out->cpu_time = (long long)(user_time + system_time) * 1000 / ticks;
    out->started = (long long)now.tv_sec - (long long)since_boot.tv_sec + (long long)start / ticks;

    char *status = read_about(pid, "status", NULL), *user = status ? strstr(status, "\nUid:") : NULL;
    if (user) out->user = strtol(user + 5, NULL, 10);
    free(status);

    size_t length = 0;
    out->command = read_about(pid, "cmdline", &length);   /* its words, each with a 0 behind it */
    if (!out->command) { out->command = rt_take_memory(1); out->command[0] = '\0'; }
    while (length > 0 && (out->command[length - 1] == '\0' || out->command[length - 1] == ' ')) length--;
    for (size_t i = 0; i < length; i++) if (out->command[i] == '\0') out->command[i] = ' ';
    out->command[length] = '\0';
    return true;
}

/* For qsort: by number, or by memory with the biggest first. */
/* The answer is an int: below 0, 0 or above 0. x - y would be shorter, but the difference of two long longs doesn't always fit in an int,
 * and the memory of two programs can differ by many GB. (x > y) - (x < y) is always 1, 0 or -1. */
static int by_pid(const void *a, const void *b) { long long x = ((const Process *)a)->pid, y = ((const Process *)b)->pid; return (x > y) - (x < y); }
static int by_memory(const void *a, const void *b) { long long x = ((const Process *)a)->memory, y = ((const Process *)b)->memory; return x == y ? by_pid(a, b) : x < y ? 1 : -1; }

/* All of them, or those with this text in their name or command. NULL: /proc can't be read, and errno says why. */
static Process *read_all(const char *search, size_t *count) {
    DIR *folder = opendir("/proc");
    if (!folder) return NULL;
    size_t size = 256;
    Process *all = rt_take_memory(size * sizeof(*all));
    *count = 0;
    for (const struct dirent *entry; !rt_stop_wanted() && (entry = readdir(folder));) {
        Process now;
        if (!isdigit((unsigned char)entry->d_name[0]) || !read_process(atoll(entry->d_name), &now)) continue;
        if (search && !strcasestr(now.name, search) && !strcasestr(now.command, search)) { free(now.command); continue; }
        if (*count == size) {
            Process *bigger = rt_take_memory(size * 2 * sizeof(*all));
            memcpy(bigger, all, size * sizeof(*all));
            free(all);
            all = bigger;
            size *= 2;
        }
        all[(*count)++] = now;
    }
    closedir(folder);
    qsort(all, *count, sizeof(*all), by_pid);
    return all;
}

/* Linux gives the state as one letter. This is the word for it. */
static const char *state_name(char state) {
    switch (state) {
        case 'R': return "running";
        case 'S': return "sleeping";
        case 'D': return "waiting";   /* for a disk or the like, and it can't be interrupted */
        case 'T': case 't': return "stopped";
        case 'Z': return "zombie";    /* it has ended, and its parent hasn't asked how */
        case 'I': return "idle";
        case 'X': case 'x': return "dead";
        default:  return "unknown";
    }
}

/* The name for a user's number, or the number itself if it has none. */
static void user_name(long user, char *buffer, size_t size) {
    const struct passwd *about = user < 0 ? NULL : getpwuid((uid_t)user);
    if (about) snprintf(buffer, size, "%s", about->pw_name);
    else if (user < 0) snprintf(buffer, size, "?");
    else snprintf(buffer, size, "%ld", user);
}

/* Where a link in /proc/PID goes: "exe" to the program's file, "cwd" to the folder it's in. "" if it's not ours to know. */
static void read_link(long long pid, const char *link, char *buffer, size_t size) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%lld/%s", pid, link);
    ssize_t length = readlink(path, buffer, size - 1);
    buffer[length > 0 ? length : 0] = '\0';
}

/* ---------- For programs ---------- */

/* One process as a map, for a program. */
static int64_t as_map(Runtime *rt, const Process *process) {
    char user[64];
    user_name(process->user, user, sizeof(user));
    int64_t map = rt_map_new();
    rt_map_put(rt, map, "pid", process->pid);
    rt_map_put(rt, map, "name", rt_new_text(process->name));
    rt_map_put(rt, map, "command", rt_new_text(process->command));
    rt_map_put(rt, map, "user", rt_new_text(user));
    rt_map_put(rt, map, "state", rt_literal(state_name(process->state)));
    rt_map_put(rt, map, "parent", process->parent);
    rt_map_put(rt, map, "memory", process->memory);
    rt_map_put(rt, map, "threads", process->threads);
    rt_map_put(rt, map, "cpu_time", process->cpu_time);
    rt_map_put(rt, map, "started", process->started);
    return map;
}

/* Behind process_list(): all of them, or those whose name or command has the text in it. */
/* void *caller: the place in the machine code that called the builtin. rt_error finds the line of the program with it. The builtin has to
 * ask for it itself (CALLER), because in here the caller is the builtin. */
static int64_t process_list(Runtime *rt, void *caller, const char *search) {
    size_t count;
    Process *all = read_all(search, &count);
    if (!all) { rt_error(rt, caller, "process_list: can't read /proc: %s", strerror(errno)); return 0; }
    int64_t list = rt_list_new();
    for (size_t i = 0; i < count; i++) {
        rt_builtin_list_add(rt, list, as_map(rt, &all[i]));
        free(all[i].command);
    }
    free(all);
    return list;
}

int64_t rt_builtin_process_list(Runtime *rt) { return process_list(rt, CALLER, NULL); }
int64_t rt_builtin_process_list_with(Runtime *rt, int64_t text) {
    if (!rt_is_text(text)) { rt_error(rt, CALLER, "process_list takes a text to search for, like \"firefox\"; process_info(pid) takes a number"); return 0; }
    return process_list(rt, CALLER, (const char *)(uintptr_t)text);
}

/* Behind process_info(pid). */
static int64_t process_info(Runtime *rt, void *caller, int64_t pid) {
    Process process;
    if (rt_is_text(pid)) { rt_error(rt, caller, "process_info takes the number of a process; process_list(\"%.60s\") searches for a name", (const char *)(uintptr_t)pid); return 0; }
    if (pid < 1 || !read_process(pid, &process)) { rt_error(rt, caller, "process_info: there's no process %lld", (long long)pid); return 0; }
    int64_t map = as_map(rt, &process);
    char path[4096];
    read_link(pid, "exe", path, sizeof(path));
    rt_map_put(rt, map, "program", rt_new_text(path));
    read_link(pid, "cwd", path, sizeof(path));
    rt_map_put(rt, map, "folder", rt_new_text(path));
    free(process.command);
    return map;
}
int64_t rt_builtin_process_info(Runtime *rt, int64_t pid) { return process_info(rt, CALLER, pid); }
int64_t rt_builtin_process_info_own(Runtime *rt)          { return process_info(rt, CALLER, getpid()); }

/* ---------- For the prompt ---------- */

/* A program chooses its own name and command. At a terminal, codes in them could do things: they're shown as "?". And a line
 * that's too long is cut, but not in the middle of a letter. */
static void show_plainly(const char *text, size_t room) {
    size_t letters = 0;
    for (const char *c = text; *c; c++) {
        /* Without a sign, because these are comparisons with numbers from 0x80 up. char only goes to 127 where it has a sign. */
        unsigned char now = (unsigned char)*c;
        if ((now & 0xc0) != 0x80 && ++letters > room) break;
        bool code = now < 0x20 || now == 0x7f || (now == 0xc2 && (unsigned char)c[1] >= 0x80 && (unsigned char)c[1] < 0xa0);
        putchar(code ? '?' : now);
        if (code && now == 0xc2) c++;
    }
}

/* Bytes as MB or GB. */
static void show_size(long long bytes, char *buffer, size_t size) {
    if (bytes >= 1 << 30) snprintf(buffer, size, "%.1f GB", (double)bytes / (1 << 30));
    else snprintf(buffer, size, "%.1f MB", (double)bytes / (1 << 20));
}

/* One process with everything about it, for :processes NUMBER. */
static void show_one(const Process *process) {
    char user[64], memory[32], path[4096], started[64] = "";
    user_name(process->user, user, sizeof(user));
    show_size(process->memory, memory, sizeof(memory));
    time_t moment = (time_t)process->started;
    struct tm parts;
    if (localtime_r(&moment, &parts)) strftime(started, sizeof(started), "%Y-%m-%d %H:%M:%S", &parts);
#define LINE(what) printf("  %s%-9s%s ", color(COLOR_INFO), what, color_end())
#define TEXT(what, text) do { if (*(text)) { LINE(what); show_plainly(text, SIZE_MAX); putchar('\n'); } } while (0)
    LINE("pid");     printf("%lld\n", process->pid);
    TEXT("name", process->name);
    TEXT("command", process->command);
    read_link(process->pid, "exe", path, sizeof(path));
    TEXT("program", path);
    read_link(process->pid, "cwd", path, sizeof(path));
    TEXT("folder", path);
    TEXT("user", user);
    TEXT("state", state_name(process->state));
    LINE("parent");  printf("%lld\n", process->parent);
    LINE("memory");  printf("%s\n", memory);
    LINE("threads"); printf("%lld\n", process->threads);
    LINE("cpu time"); printf("%lld.%02lld seconds\n", process->cpu_time / 1000, process->cpu_time % 1000 / 10);
    TEXT("started", started);
#undef TEXT
#undef LINE
}

/* :processes, :processes firefox or :processes 1234. False: "error" has what went wrong. */
bool show_processes(const char *search, char *error, size_t error_size) {
    if (*search && search[strspn(search, "0123456789")] == '\0') {
        Process process;
        if (!read_process(atoll(search), &process)) { snprintf(error, error_size, "there's no process %.40s", search); return false; }
        show_one(&process);
        free(process.command);
        return true;
    }
    size_t count, wide = 4;
    Process *all = read_all(*search ? search : NULL, &count);
    if (!all) { snprintf(error, error_size, "can't read /proc: %s", strerror(errno)); return false; }
    size_t shown = *search || count < COMMAND_SHOWN ? count : COMMAND_SHOWN;
    if (!*search) qsort(all, count, sizeof(*all), by_memory);
    char user[64], memory[32];
    for (size_t i = 0; i < shown; i++) {
        user_name(all[i].user, user, sizeof(user));
        if (strlen(user) > wide) wide = strlen(user) < 16 ? strlen(user) : 16;
    }
    size_t before = 2 + 8 + 2 + wide + 2 + 9 + 2 + 16 + 2, columns = screen_columns();
    size_t room = !isatty(STDOUT_FILENO) ? SIZE_MAX : columns > before + 10 ? columns - before - 1 : 10;
    if (shown) printf("  %s%8s  %-*s  %9s  %-16s  %s%s\n", color(COLOR_INFO), "pid", (int)wide, "user", "memory", "name", "command", color_end());
    for (size_t i = 0; i < shown && !rt_stop_wanted(); i++) {
        user_name(all[i].user, user, sizeof(user));
        show_size(all[i].memory, memory, sizeof(memory));
        printf("  %8lld  %-*.*s  %9s  ", all[i].pid, (int)wide, (int)wide, user, memory);
        show_plainly(all[i].name, 16);
        size_t letters = 0;
        for (const char *c = all[i].name; *c; c++) letters += ((unsigned char)*c & 0xc0) != 0x80;
        printf("%*s  ", letters < 16 ? (int)(16 - letters) : 0, "");
        show_plainly(all[i].command, room);
        putchar('\n');
    }
    fflush(stdout);
    if (!count) snprintf(error, error_size, "no process has \"%.80s\" in its name or command", search);
    else if (shown < count) printf("  %sthe %zu that use the most memory, of %zu. :processes NAME searches, :processes PID shows one%s\n", color(COLOR_INFO), shown, count, color_end());
    for (size_t i = 0; i < count; i++) free(all[i].command);
    free(all);
    return count > 0;
}
