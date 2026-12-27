/* edit_sandbox: see sandbox.h.
 *
 * This file, main.c, is used by check.c and run.c. What they use is declared in sandbox.h. */
#include "sandbox.h"
#include "../../src/edit.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const char *program_name = "edit_sandbox";

/* An error with the reason that Linux gave. */
void system_error(const char *what) {
    fprintf(stderr, "%s: %s: %s\n", program_name, what, strerror(errno));
}

/* How to use it. */
static void usage(FILE *to) {
    fprintf(to,
        "%1$s: find out what code does before you trust it (melbox and edit_sandbox are the same program)\n"
        "\n"
        "  %1$s check FILE.edit            read it without running it; list every call that reaches outside\n"
        "  %1$s run [options] FILE.edit    run it in a locked-down child process and report what it tried\n"
        "      [-- ARGUMENT...]              what follows -- goes to the code: argument(0), argument(1), ...\n"
        "  %1$s bytes [options] FILE       run raw %2$s machine code from FILE the same way\n"
        "  %1$s --version                  which version this is (the same as edit_lang's)\n"
        "\n"
        "options:\n"
        "  --read PATH        let it read PATH (a file, a folder, or a device such as /dev/ttyUSB0)\n"
        "  --write PATH       let it read and write PATH\n"
        "  --network          allow the network (off by default)\n"
        "  --time SECONDS     stop it after this long (default 10)\n"
        "  --memory MB        memory limit (default 1024)\n"
        "  --disk MB          how much its scratch folder may use (default 256; at most 10000 files and folders)\n"
        "  --ask              ask you (y/n) before anything that reaches outside its scratch folder:\n"
        "                     opening your files or devices, writing to a device, an ioctl, a connection\n"
        "  --trace-all        report every system call, not only the ones that reach outside\n"
        "  --keep             keep its scratch folder afterwards\n"
        "  --edit-lang PATH   the edit_lang to run (default: the one this program ships with)\n"
        "  --offset N         bytes: where the code starts in FILE (default 0; 0x... works)\n"
        "  --length N         bytes: how many bytes to run (default: to the end of FILE)\n"
        "\n"
        "Exit status: 0 stayed inside and finished, 1 tried to reach outside, 2 crashed or failed,\n"
        "3 couldn't set up the sandbox, 64 wrong usage. For check: 0 nothing reaches outside, 1 something does.\n"
        "Machine code is called like a C function with no arguments; what it leaves in %3$s is reported.\n",
        program_name, SANDBOX_MACHINE, SANDBOX_RESULT_REGISTER);
}

/* Reads a whole number, and nothing else after it. */
/* long, because strtol gives that. The number is written to *out, and not given back, because every number could be a real one: there's
 * none left that could mean "this isn't a number". */
static bool parse_number(const char *text, long *out) {
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 0);
    if (errno || !end || *end != '\0') return false;
    *out = value;
    return true;
}

static bool is_program(const char *path) {   /* a folder can be "executable" too */
    struct stat info;
    return stat(path, &info) == 0 && S_ISREG(info.st_mode) && access(path, X_OK) == 0;
}

/* The edit_lang this program ships with: beside it when they're installed, or in the folder above it
 * where they're built (edit/sandbox/edit_sandbox -> edit/edit_lang). Then the one on the PATH. */
static bool find_edit_lang(char *out, size_t size) {
    char self[PATH_MAX];
    ssize_t length = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (length > 0) {
        self[length] = '\0';
        char *slash = strrchr(self, '/');
        if (slash) {
            *slash = '\0';
            /* snprintf gives how long the text would be with enough room, so "< size" means that all of it fits. As a size_t, its -1 for an
             * error is the biggest number there is, and doesn't pass either. */
            if ((size_t)snprintf(out, size, "%.*s/edit_lang", (int)(size - 16), self) < size && is_program(out)) return true;
            if ((size_t)snprintf(out, size, "%.*s/../edit_lang", (int)(size - 16), self) < size && is_program(out)) return true;
        }
    }
    const char *path = getenv("PATH");
    if (!path) return false;
    char *copy = strdup(path);
    char *place = NULL;
    for (char *folder = strtok_r(copy, ":", &place); folder; folder = strtok_r(NULL, ":", &place)) {
        snprintf(out, size, "%s/edit_lang", folder);
        if (is_program(out)) { free(copy); return true; }
    }
    free(copy);
    return false;
}

/* --read and --write paths, made absolute here: the code starts inside its scratch folder, where a
   relative path would mean something else. */
static const char *absolute_path(const char *path) {
    /* static inside a function: only this function sees it, but it stays when the function is left. The policy keeps the addresses of these
     * paths until the end. */
    static char joined[2 * SANDBOX_MAX_PATHS][PATH_MAX];   /* one for each --read and --write */
    static size_t used = 0;
    char folder[PATH_MAX];
    if (path[0] == '/' || used == 2 * SANDBOX_MAX_PATHS || !getcwd(folder, sizeof(folder))) return path;
    size_t folder_length = strlen(folder), path_length = strlen(path);
    if (folder_length + path_length + 2 > PATH_MAX) return path;
    memcpy(joined[used], folder, folder_length);
    joined[used][folder_length] = '/';
    memcpy(joined[used] + folder_length + 1, path, path_length + 1);
    return joined[used++];
}

/* Reads the options into a SandboxPolicy, then goes to check.c or run.c. */
int main(int argc, char **argv) {
    if (argc > 0 && argv[0]) {
        const char *started_as = strrchr(argv[0], '/');
        if (strcmp(started_as ? started_as + 1 : argv[0], "melbox") == 0) program_name = "melbox";
    }
    if (argc < 2 || strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "help") == 0) {
        usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 64 : 0;
    }
    if (strcmp(argv[1], "--version") == 0) {   /* it ships with edit_lang, so it has its version */
        printf("%s " EDIT_VERSION " (" SANDBOX_MACHINE ")\n", program_name);
        return 0;
    }
    const char *command = argv[1];
    if (strcmp(command, "check") == 0) {
        if (argc != 3) { usage(stderr); return 64; }
        return check_file(argv[2]);
    }
    if (strcmp(command, "run") != 0 && strcmp(command, "bytes") != 0) {
        fprintf(stderr, "%s: unknown command '%s'\n\n", program_name, command);
        usage(stderr);
        return 64;
    }

    SandboxPolicy policy = { .time_limit = 10, .memory_limit = 1024, .disk_limit = 256 };
    const char *edit_lang = NULL, *file = NULL;
    long offset = 0, length = 0, number = 0;
    char **arguments = NULL;
    int argument_count = 0;
    for (int i = 2; i < argc; i++) {
        const char *option = argv[i];
        bool has_value = i + 1 < argc;
        if (strcmp(option, "--") == 0 && strcmp(command, "run") == 0) {
            arguments = argv + i + 1;
            argument_count = argc - i - 1;
            break;
        }
        if (strcmp(option, "--read") == 0 && has_value) {
            if (policy.read_count == SANDBOX_MAX_PATHS) { fprintf(stderr, "%s: too many --read paths\n", program_name); return 64; }
            policy.read_paths[policy.read_count++] = absolute_path(argv[++i]);
        } else if (strcmp(option, "--write") == 0 && has_value) {
            if (policy.write_count == SANDBOX_MAX_PATHS) { fprintf(stderr, "%s: too many --write paths\n", program_name); return 64; }
            policy.write_paths[policy.write_count++] = absolute_path(argv[++i]);
        } else if (strcmp(option, "--network") == 0) {
            policy.network = true;
        } else if (strcmp(option, "--trace-all") == 0) {
            policy.trace_all = true;
        } else if (strcmp(option, "--ask") == 0) {
            policy.ask = true;
        } else if (strcmp(option, "--keep") == 0) {
            policy.keep_scratch = true;
        } else if (strcmp(option, "--time") == 0 && has_value && parse_number(argv[i + 1], &number) && number > 0 && number <= 86400) {
            policy.time_limit = (int)number; i++;
        } else if (strcmp(option, "--memory") == 0 && has_value && parse_number(argv[i + 1], &number) && number >= 16 && number <= 1048576) {
            policy.memory_limit = (int)number; i++;
        } else if (strcmp(option, "--disk") == 0 && has_value && parse_number(argv[i + 1], &number) && number >= 1 && number <= 1048576) {
            policy.disk_limit = (int)number; i++;
        } else if (strcmp(option, "--edit-lang") == 0 && has_value) {
            edit_lang = argv[++i];
        } else if (strcmp(option, "--offset") == 0 && has_value && parse_number(argv[i + 1], &offset) && offset >= 0) {
            i++;
        } else if (strcmp(option, "--length") == 0 && has_value && parse_number(argv[i + 1], &length) && length > 0) {
            i++;
        } else if (option[0] == '-' && option[1] == '-') {
            fprintf(stderr, "%s: bad option '%s'%s\n", program_name, option, has_value ? "" : " (missing its value?)");
            return 64;
        } else if (!file) {
            file = option;
        } else {
            fprintf(stderr, "%s: one file at a time ('%s' and '%s')\n", program_name, file, option);
            return 64;
        }
    }
    if (!file) { usage(stderr); return 64; }

    if (strcmp(command, "bytes") == 0) return run_machine_code(&policy, file, offset, length);

    char found[PATH_MAX];
    if (!edit_lang) {
        if (!find_edit_lang(found, sizeof(found))) { fprintf(stderr, "%s: can't find edit_lang (use --edit-lang PATH)\n", program_name); return 3; }
        edit_lang = found;
    }
    return run_edit_file(&policy, edit_lang, file, arguments, argument_count);
}
