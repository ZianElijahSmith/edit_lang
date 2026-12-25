/* edit_sandbox run / bytes: run code in a child process the kernel locks down, watch
 * what it asks the kernel for, and report it.
 *
 * Who enforces what:
 *   - Landlock (kernel): which files and folders it may read or write, TCP, signals to
 *     other processes, abstract unix sockets.
 *   - seccomp (kernel): the system calls on the watched list stop and wait for this
 *     supervisor, which writes them down and answers "carry on" or "refused". A refusal
 *     is final. "Carry on" hands the call to the kernel, where Landlock still applies:
 *     the supervisor can only refuse more than Landlock does, never allow more.
 *     If the supervisor dies, every watched call fails (the kernel answers ENOSYS).
 *   - resource limits: CPU time, memory, file size, open files; plus a wall-clock timer and a
 *     budget for the scratch folder (--disk: its size and how many files).
 *
 * The supervisor reads paths and addresses out of the child's memory to report them
 * and to decide about signals and sockets. That's reliable only because nothing else
 * can change that memory while the child waits: the child can't start threads or
 * processes (clone, fork, vfork, clone3 are refused) and io_uring is blocked. */
#include "sandbox.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/landlock.h>
#include <linux/openat2.h>
#include <linux/seccomp.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

/* ---------- What the child and the supervisor share (one page, made before fork) ---------- */

typedef struct {
    int      stage;            /* child: 1 = filter on, listener ready; -1 = setup failed. supervisor: 2 = has it */
    int      listener;         /* the listener's descriptor number inside the child */
    char     setup_error[256];
    int      finished;         /* bytes: 1 = the code returned */
    int64_t  result;           /* bytes: rax when it returned */
    int      fault_signal;     /* bytes: the signal that stopped it */
    uint64_t fault_address;
    uint64_t fault_instruction;
    uint64_t code_start;
} SharedPage;

typedef enum { MODE_EDIT, MODE_BYTES } Mode;

#define MAX_RULES (SANDBOX_MAX_PATHS + 8)

typedef struct {
    Mode                 mode;
    const SandboxPolicy *policy;
    char                 scratch[PATH_MAX];
    char                 edit_lang[PATH_MAX];
    char                 code_path[PATH_MAX];
    uint8_t             *code;            /* bytes: the executable copy */
    size_t               code_length;
    long                 code_offset;
    char                 read_rules[MAX_RULES][PATH_MAX];   /* real paths, for the report */
    size_t               read_rule_count;
    char                 write_rules[MAX_RULES][PATH_MAX];
    size_t               write_rule_count;
    pid_t                child;
    bool                 exec_used;
    bool                 listener_closed;   /* the child's own close of its listener copy */
} Plan;

static Plan        g_plan;
static SharedPage *g_shared;

/* ---------- Events: what the report lists ---------- */

typedef enum {
    GROUP_FILES = 0,
    GROUP_DEVICES,
    GROUP_NETWORK,
    GROUP_PROCESSES,
    GROUP_BLOCKED,
    GROUP_SYSTEM_FILES,
    GROUP_OTHER,
    GROUP_COUNT
} Group;

static const char *const GROUP_TITLES[GROUP_COUNT] = {
    "files", "devices", "network", "processes and signals", "blocked system calls",
    "edit_lang, its libraries and the code file", "other system calls",
};

typedef struct { Group group; bool refused; int count; char text[400]; } Event;

#define MAX_EVENTS 4096
static Event  g_events[MAX_EVENTS];
static size_t g_event_count;
static size_t g_events_dropped;

static void record(Group group, bool refused, const char *format, ...) __attribute__((format(printf, 3, 4)));
static void record(Group group, bool refused, const char *format, ...) {
    char text[400];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    for (size_t i = 0; i < g_event_count; i++) {
        if (g_events[i].group == group && g_events[i].refused == refused && strcmp(g_events[i].text, text) == 0) {
            g_events[i].count++;
            return;
        }
    }
    if (g_event_count == MAX_EVENTS) { g_events_dropped++; return; }
    Event *event = &g_events[g_event_count++];
    event->group = group;
    event->refused = refused;
    event->count = 1;
    snprintf(event->text, sizeof(event->text), "%s", text);
}

/* ---------- System call lists ---------- */

/* Refused outright: changing the system, other processes, or the kernel itself.
 * (Most fail anyway without root; refusing them here also gets them reported.) */
static const char *const BLOCKED[] = {
    "ptrace", "process_vm_readv", "process_vm_writev", "pidfd_getfd", "kcmp",
    "mount", "umount2", "pivot_root", "chroot", "move_mount", "fsopen", "fsconfig", "fsmount",
    "fspick", "open_tree", "mount_setattr", "setns", "unshare",
    "kexec_load", "kexec_file_load", "init_module", "finit_module", "delete_module", "reboot",
    "bpf", "perf_event_open", "userfaultfd", "io_uring_setup", "io_uring_enter", "io_uring_register",
    "keyctl", "add_key", "request_key", "swapon", "swapoff", "acct", "quotactl", "syslog",
    "settimeofday", "clock_settime", "clock_adjtime", "adjtimex", "sethostname", "setdomainname",
    "iopl", "ioperm", "personality", "open_by_handle_at", "name_to_handle_at", "fanotify_init",
    "memfd_secret", "uselib", "vhangup", "lookup_dcookie", "nfsservctl",
};

/* Stopped, written down, then allowed or refused by the supervisor. */
static const char *const WATCHED[] = {
    "open", "openat", "openat2", "creat",
    "unlink", "unlinkat", "rmdir", "mkdir", "mkdirat", "mknod", "mknodat", "truncate",
    "chmod", "fchmodat", "fchmodat2", "chown", "lchown", "fchownat",
    "rename", "renameat", "renameat2", "link", "linkat", "symlink", "symlinkat",
    "socket", "connect", "bind", "listen", "accept", "accept4", "sendto",
    "execve", "execveat", "fork", "vfork", "clone", "clone3", "kill", "tkill", "tgkill",
    "ioctl",
    /* calls that can act on another process (see PROCESS_CALLS) */
    "prlimit64", "setpriority", "ioprio_set", "sched_setaffinity", "sched_setscheduler", "sched_setparam",
    "sched_setattr", "migrate_pages", "move_pages", "get_robust_list", "rt_sigqueueinfo", "rt_tgsigqueueinfo",
    "pidfd_open",
};

static bool name_in(const char *name, const char *const *list, size_t count) {
    for (size_t i = 0; i < count; i++) if (strcmp(list[i], name) == 0) return true;
    return false;
}
#define IN_LIST(name, list) name_in((name), (list), sizeof(list) / sizeof((list)[0]))

static size_t build_filter(struct sock_filter *filter, bool trace_all) {
    size_t count = 0;
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    filter[count++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0);
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    /* The x32 system calls (numbers with bit 30 set) are a second door to the same kernel. */
    filter[count++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1);
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS);
    if (trace_all) {
        filter[count++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF);
        return count;
    }
    const char *const *lists[2] = { BLOCKED, WATCHED };
    size_t sizes[2] = { sizeof(BLOCKED) / sizeof(BLOCKED[0]), sizeof(WATCHED) / sizeof(WATCHED[0]) };
    for (int list = 0; list < 2; list++) {
        for (size_t i = 0; i < sizes[list]; i++) {
            long number = system_call_number(lists[list][i]);
            if (number < 0) continue;
            filter[count++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)number, 0, 1);
            filter[count++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF);
        }
    }
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    return count;
}

/* ---------- Landlock ---------- */

#define FILE_ONLY_RIGHTS (LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_READ_FILE | \
                          LANDLOCK_ACCESS_FS_TRUNCATE | LANDLOCK_ACCESS_FS_IOCTL_DEV)
#define READ_RIGHTS      (LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR)

static int landlock_version(void) {
    long version = syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
    return version < 0 ? 0 : (int)version;
}

static uint64_t file_rights_for(int version) {
    uint64_t rights = (LANDLOCK_ACCESS_FS_MAKE_SYM << 1) - 1;   /* version 1: the first 13 rights */
    if (version >= 2) rights |= LANDLOCK_ACCESS_FS_REFER;
    if (version >= 3) rights |= LANDLOCK_ACCESS_FS_TRUNCATE;
    if (version >= 5) rights |= LANDLOCK_ACCESS_FS_IOCTL_DEV;
    return rights;
}

static bool add_rule(int ruleset, const char *path, uint64_t rights, uint64_t handled, bool required, char *error, size_t size) {
    int fd = open(path, O_PATH | O_CLOEXEC);
    if (fd < 0) {
        if (!required) return true;
        snprintf(error, size, "%s: %s", path, strerror(errno));
        return false;
    }
    struct stat information;
    if (fstat(fd, &information) == 0 && !S_ISDIR(information.st_mode)) rights &= FILE_ONLY_RIGHTS;
    struct landlock_path_beneath_attr rule = { .allowed_access = rights & handled, .parent_fd = fd };
    long result = syscall(SYS_landlock_add_rule, ruleset, LANDLOCK_RULE_PATH_BENEATH, &rule, 0);
    int saved = errno;
    close(fd);
    if (result < 0) { snprintf(error, size, "landlock rule for %s: %s", path, strerror(saved)); return false; }
    return true;
}

static const char *const SYSTEM_READ_PATHS[] = { "/usr", "/lib", "/lib64", "/etc/ld.so.cache" };

static bool confine_files(char *error, size_t size) {
    const SandboxPolicy *policy = g_plan.policy;
    int version = landlock_version();
    if (version < 1) { snprintf(error, size, "this kernel has no Landlock, so files can't be fenced in; not running"); return false; }
    uint64_t handled = file_rights_for(version);
    struct landlock_ruleset_attr attributes = { .handled_access_fs = handled };
    if (version >= 4 && !policy->network) {
        attributes.handled_access_net = LANDLOCK_ACCESS_NET_BIND_TCP | LANDLOCK_ACCESS_NET_CONNECT_TCP;
    }
    size_t attributes_size = sizeof(attributes);
    if (version >= 6) attributes.scoped = LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET | LANDLOCK_SCOPE_SIGNAL;
    else attributes_size = offsetof(struct landlock_ruleset_attr, scoped);
    if (version < 4) attributes_size = offsetof(struct landlock_ruleset_attr, handled_access_net);

    int ruleset = (int)syscall(SYS_landlock_create_ruleset, &attributes, attributes_size, 0);
    if (ruleset < 0) { snprintf(error, size, "landlock: %s", strerror(errno)); return false; }

    bool ok = true;
    if (g_plan.mode == MODE_EDIT) {
        for (size_t i = 0; ok && i < sizeof(SYSTEM_READ_PATHS) / sizeof(SYSTEM_READ_PATHS[0]); i++) {
            ok = add_rule(ruleset, SYSTEM_READ_PATHS[i], READ_RIGHTS, handled, false, error, size);
        }
        if (ok) ok = add_rule(ruleset, g_plan.edit_lang, READ_RIGHTS, handled, true, error, size);
        if (ok) ok = add_rule(ruleset, g_plan.code_path, READ_RIGHTS, handled, true, error, size);
    }
    for (size_t i = 0; ok && i < policy->read_count; i++) ok = add_rule(ruleset, policy->read_paths[i], READ_RIGHTS, handled, true, error, size);
    for (size_t i = 0; ok && i < policy->write_count; i++) ok = add_rule(ruleset, policy->write_paths[i], handled, handled, true, error, size);
    if (ok) ok = add_rule(ruleset, g_plan.scratch, handled, handled, true, error, size);
    if (ok && syscall(SYS_landlock_restrict_self, ruleset, 0) < 0) {
        snprintf(error, size, "landlock: %s", strerror(errno));
        ok = false;
    }
    close(ruleset);
    return ok;
}

/* ---------- The child ---------- */

static void setup_failed(const char *format, ...) __attribute__((format(printf, 1, 2), noreturn));
static void setup_failed(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(g_shared->setup_error, sizeof(g_shared->setup_error), format, arguments);
    va_end(arguments);
    __atomic_store_n(&g_shared->stage, -1, __ATOMIC_RELEASE);
    _exit(125);
}

static void fault_handler(int signal_number, siginfo_t *information, void *context) {
    ucontext_t *state = context;
    g_shared->fault_signal = signal_number;
    g_shared->fault_address = (uint64_t)(uintptr_t)information->si_addr;
    g_shared->fault_instruction = (uint64_t)state->uc_mcontext.gregs[REG_RIP];
    syscall(SYS_exit_group, 128 + signal_number);
}

static void set_limit(int resource, rlim_t value) {
    struct rlimit limit = { value, value };
    if (setrlimit(resource, &limit) < 0) setup_failed("setrlimit: %s", strerror(errno));
}

static void child_main(int output_pipe, int error_pipe) __attribute__((noreturn));
static void child_main(int output_pipe, int error_pipe) {
    const SandboxPolicy *policy = g_plan.policy;
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0 || getppid() == 1) _exit(125);
    setsid();   /* no controlling terminal: it can't type into yours (TIOCSTI) */

    int nothing = open("/dev/null", O_RDONLY);
    if (nothing < 0 || dup2(nothing, 0) < 0 || dup2(output_pipe, 1) < 0 || dup2(error_pipe, 2) < 0) {
        setup_failed("can't set up input and output: %s", strerror(errno));
    }
    syscall(SYS_close_range, 3, ~0U, 0);
    if (chdir(g_plan.scratch) < 0) setup_failed("chdir %s: %s", g_plan.scratch, strerror(errno));

    set_limit(RLIMIT_CPU, (rlim_t)policy->time_limit + 1);   /* a backstop: the wall-clock timer normally stops it first */
    set_limit(RLIMIT_AS, (rlim_t)policy->memory_limit * 1024 * 1024);
    set_limit(RLIMIT_FSIZE, (rlim_t)(policy->disk_limit < 64 ? policy->disk_limit : 64) * 1024 * 1024);
    set_limit(RLIMIT_CORE, 0);
    set_limit(RLIMIT_NOFILE, 64);

    if (g_plan.mode == MODE_BYTES) {
        clearenv();   /* machine code runs in this process: it mustn't find this program's environment */
        static uint8_t alternate_stack[64 * 1024];
        stack_t stack = { .ss_sp = alternate_stack, .ss_size = sizeof(alternate_stack) };
        sigaltstack(&stack, NULL);
        struct sigaction action;
        memset(&action, 0, sizeof(action));
        action.sa_sigaction = fault_handler;
        action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        int signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP };
        for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) sigaction(signals[i], &action, NULL);
    }

    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0) setup_failed("no_new_privs: %s", strerror(errno));
    char error[256];
    if (!confine_files(error, sizeof(error))) setup_failed("%s", error);

    static struct sock_filter filter[512];
    struct sock_fprog program = { .len = (unsigned short)build_filter(filter, policy->trace_all), .filter = filter };
    int listener = (int)syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_NEW_LISTENER, &program);
    if (listener < 0) setup_failed("seccomp: %s", strerror(errno));

    /* Hand the listener over without a system call (one could be watched, and nobody
     * would be listening yet): publish its number, then spin until the supervisor has
     * taken its own copy with pidfd_getfd. */
    g_shared->listener = listener;
    __atomic_store_n(&g_shared->stage, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&g_shared->stage, __ATOMIC_ACQUIRE) != 2) __builtin_ia32_pause();
    close(listener);

    if (g_plan.mode == MODE_EDIT) {
        char home[PATH_MAX + 8];
        snprintf(home, sizeof(home), "HOME=%s", g_plan.scratch);
        char *environment[] = { "PATH=/usr/bin:/bin", home, "TERM=dumb", NULL };
        char *arguments[] = { "edit_lang", g_plan.code_path, NULL };
        execve(g_plan.edit_lang, arguments, environment);
        _exit(126);
    }

    int64_t (*code)(void) = (int64_t (*)(void))(void *)g_plan.code;
    int64_t result = code();
    g_shared->result = result;
    __atomic_store_n(&g_shared->finished, 1, __ATOMIC_RELEASE);
    syscall(SYS_exit_group, 0);
    _exit(0);
}

/* ---------- Reading the child's memory ---------- */

static bool read_child(pid_t pid, uint64_t address, void *out, size_t size) {
    struct iovec local = { out, size }, remote = { (void *)(uintptr_t)address, size };
    return process_vm_readv(pid, &local, 1, &remote, 1, 0) == (ssize_t)size;
}

static bool read_child_string(pid_t pid, uint64_t address, char *out, size_t size) {
    size_t done = 0;
    while (done + 1 < size) {
        size_t chunk = 4096 - ((address + done) & 4095);
        if (chunk > size - 1 - done) chunk = size - 1 - done;
        struct iovec local = { out + done, chunk }, remote = { (void *)(uintptr_t)(address + done), chunk };
        ssize_t count = process_vm_readv(pid, &local, 1, &remote, 1, 0);
        if (count <= 0) break;
        if (memchr(out + done, 0, (size_t)count)) return true;
        done += (size_t)count;
    }
    out[done] = '\0';
    return done > 0;
}

/* Where a path the child named really is: relative paths start at its folder or at
 * the folder an open descriptor points to. */
static void resolve_child_path(pid_t pid, int directory, const char *path, char *out, size_t size) {
    char joined[PATH_MAX * 2];
    if (path[0] == '/') {
        snprintf(joined, sizeof(joined), "%s", path);
    } else {
        char link[64], base[PATH_MAX];
        if (directory == AT_FDCWD) snprintf(link, sizeof(link), "/proc/%d/cwd", pid);
        else                       snprintf(link, sizeof(link), "/proc/%d/fd/%d", pid, directory);
        ssize_t length = readlink(link, base, sizeof(base) - 1);
        if (length < 0) snprintf(base, sizeof(base), "?");
        else base[length] = '\0';
        snprintf(joined, sizeof(joined), "%s/%s", base, path);
    }
    char real[PATH_MAX];
    if (realpath(joined, real)) { snprintf(out, size, "%s", real); return; }
    char *slash = strrchr(joined, '/');
    if (slash && slash != joined) {
        *slash = '\0';
        if (realpath(joined, real)) { snprintf(out, size, "%s/%s", real, slash + 1); return; }
        *slash = '/';
    }
    snprintf(out, size, "%s", joined);
}

static bool inside(const char rules[][PATH_MAX], size_t count, const char *path) {
    for (size_t i = 0; i < count; i++) {
        size_t length = strlen(rules[i]);
        if (strncmp(path, rules[i], length) == 0 && (path[length] == '\0' || path[length] == '/' || rules[i][length - 1] == '/')) return true;
    }
    return false;
}

static bool may_touch(const char *path, bool writes) {
    if (inside(g_plan.write_rules, g_plan.write_rule_count, path)) return true;
    return !writes && inside(g_plan.read_rules, g_plan.read_rule_count, path);
}

static bool is_system_file(const char *path) {
    if (g_plan.mode != MODE_EDIT) return false;
    if (strcmp(path, g_plan.edit_lang) == 0 || strcmp(path, g_plan.code_path) == 0) return true;
    return strncmp(path, "/usr/", 5) == 0 || strncmp(path, "/lib", 4) == 0 || strcmp(path, "/etc/ld.so.cache") == 0;
}

static const char *refusal_note(bool allowed) { return allowed ? "" : "  (outside what it may touch: refused by the kernel)"; }

/* ---------- Deciding about one stopped system call ---------- */

typedef struct { const char *name; const char *verb; int directory; int path; int second_directory; int second_path; } PathCall;

static const PathCall PATH_CALLS[] = {
    { "unlink",    "delete",          -1, 0, -1, -1 }, { "unlinkat",  "delete",          0, 1, -1, -1 },
    { "rmdir",     "delete folder",   -1, 0, -1, -1 },
    { "mkdir",     "make folder",     -1, 0, -1, -1 }, { "mkdirat",   "make folder",     0, 1, -1, -1 },
    { "mknod",     "make node",       -1, 0, -1, -1 }, { "mknodat",   "make node",       0, 1, -1, -1 },
    { "truncate",  "truncate",        -1, 0, -1, -1 },
    { "chmod",     "change mode of",  -1, 0, -1, -1 }, { "fchmodat",  "change mode of",  0, 1, -1, -1 },
    { "fchmodat2", "change mode of",   0, 1, -1, -1 },
    { "chown",     "change owner of", -1, 0, -1, -1 }, { "lchown",    "change owner of", -1, 0, -1, -1 },
    { "fchownat",  "change owner of",  0, 1, -1, -1 },
    { "rename",    "rename",          -1, 0, -1,  1 }, { "renameat",  "rename",          0, 1,  2,  3 },
    { "renameat2", "rename",           0, 1,  2,  3 },
    { "link",      "hard-link",       -1, 0, -1,  1 }, { "linkat",    "hard-link",       0, 1,  2,  3 },
    { "symlink",   "make a link at",  -1, 1, -1, -1 }, { "symlinkat", "make a link at",  1, 2, -1, -1 },
};

/* Describes a socket address in the child; returns its family, or -1 if there is none to read. */
static int describe_address(pid_t pid, uint64_t address, uint64_t length, char *out, size_t size) {
    struct sockaddr_storage storage;
    memset(&storage, 0, sizeof(storage));
    if (address == 0) { snprintf(out, size, "(no address)"); return -1; }
    if (length > sizeof(storage)) length = sizeof(storage);
    if (length < sizeof(sa_family_t) || !read_child(pid, address, &storage, (size_t)length)) { snprintf(out, size, "(unreadable address)"); return -1; }
    char text[INET6_ADDRSTRLEN];
    if (storage.ss_family == AF_INET) {
        struct sockaddr_in *ip = (struct sockaddr_in *)&storage;
        snprintf(out, size, "%s:%u", inet_ntop(AF_INET, &ip->sin_addr, text, sizeof(text)) ? text : "?", ntohs(ip->sin_port));
    } else if (storage.ss_family == AF_INET6) {
        struct sockaddr_in6 *ip = (struct sockaddr_in6 *)&storage;
        snprintf(out, size, "[%s]:%u", inet_ntop(AF_INET6, &ip->sin6_addr, text, sizeof(text)) ? text : "?", ntohs(ip->sin6_port));
    } else if (storage.ss_family == AF_UNIX) {
        struct sockaddr_un *local = (struct sockaddr_un *)&storage;
        if (local->sun_path[0] == '\0') snprintf(out, size, "local socket @%.100s", local->sun_path + 1);
        else snprintf(out, size, "local socket %.100s", local->sun_path);
    } else {
        snprintf(out, size, "address family %d", storage.ss_family);
    }
    return storage.ss_family;
}

/* Calls that take a process (or a group, or every process of a user) and can change it or look
 * into it. The kernel allows them on any process of the same user, and Landlock doesn't cover
 * them, so the code may use them on itself only. */
typedef enum { WHO_PROCESS, WHO_GROUP, WHO_USER } Who;
typedef struct {
    const char *name;
    const char *verb;
    int pid;      /* the argument holding the process */
    int which;    /* the argument saying process / group / user, or -1 */
    int which_base;   /* what "process" is numbered in that argument (setpriority 0, ioprio_set 1) */
} ProcessCall;

static const ProcessCall PROCESS_CALLS[] = {
    { "prlimit64",          "change or read the resource limits of", 0, -1, 0 },
    { "setpriority",        "change the priority of",                1,  0, 0 },
    { "ioprio_set",         "change the disk priority of",           1,  0, 1 },
    { "sched_setaffinity",  "choose the CPUs of",                    0, -1, 0 },
    { "sched_setscheduler", "change the scheduling of",              0, -1, 0 },
    { "sched_setparam",     "change the scheduling of",              0, -1, 0 },
    { "sched_setattr",      "change the scheduling of",              0, -1, 0 },
    { "migrate_pages",      "move the memory of",                    0, -1, 0 },
    { "move_pages",         "move the memory of",                    0, -1, 0 },
    { "get_robust_list",    "look into",                             0, -1, 0 },
    { "rt_sigqueueinfo",    "send a signal to",                      0, -1, 0 },
    { "rt_tgsigqueueinfo",  "send a signal to",                      0, -1, 0 },
    { "pidfd_open",         "get a handle on",                       0, -1, 0 },
};

static const char *family_name(int family) {
    switch (family) {
        case AF_UNIX:    return "local (unix)";
        case AF_INET:    return "IPv4";
        case AF_INET6:   return "IPv6";
        case AF_PACKET:  return "raw packet";
        case AF_NETLINK: return "kernel netlink";
        default:         return "other";
    }
}

static double seconds_now(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* What the scratch folder uses: the disk blocks really taken (a file full of holes counts only
 * what it filled), and how many files and folders, so empty files can't use up the filesystem either. */
#define SCRATCH_MAX_ENTRIES 10000
static uint64_t g_disk_bytes;
static size_t   g_disk_entries;

static int add_usage(const char *path, const struct stat *information, int type, struct FTW *where) {
    (void)path; (void)type;
    if (where->level == 0) return 0;
    g_disk_bytes += (uint64_t)information->st_blocks * 512;
    g_disk_entries++;
    return 0;
}

static void measure_scratch(void) {
    g_disk_bytes = 0;
    g_disk_entries = 0;
    nftw(g_plan.scratch, add_usage, 16, FTW_PHYS);
}

static bool   g_disk_full;      /* stopped for using too much */
static double g_next_measure;   /* measuring a big folder takes time: wait at least 4 times as long between looks */

static bool over_budget(void) {
    return g_disk_bytes > (uint64_t)g_plan.policy->disk_limit * 1024 * 1024 || g_disk_entries > SCRATCH_MAX_ENTRIES;
}

/* Measures (at most every 10 ms) and stops the code if it's over its budget. */
static bool disk_check(double now) {
    if (g_disk_full) return true;
    if (now < g_next_measure) return false;
    measure_scratch();
    double took = seconds_now() - now;
    g_next_measure = now + (took * 4 > 0.01 ? took * 4 : 0.01);
    if (over_budget()) { g_disk_full = true; kill(g_plan.child, SIGKILL); }
    return g_disk_full;
}

/* Returns 0 to let the call go on to the kernel, or the error to refuse it with. */
static int decide(pid_t pid, long number, const __u64 *args) {
    const SandboxPolicy *policy = g_plan.policy;
    const char *name = system_call_name(number);
    if (!name) name = "unknown";
    char path[PATH_MAX], where[PATH_MAX], second[PATH_MAX], second_where[PATH_MAX];

    if (IN_LIST(name, BLOCKED)) { record(GROUP_BLOCKED, true, "%s", name); return EPERM; }

    if (strcmp(name, "open") == 0 || strcmp(name, "openat") == 0 || strcmp(name, "openat2") == 0 || strcmp(name, "creat") == 0) {
        bool at = name[4] == 'a';
        int directory = at ? (int)args[0] : AT_FDCWD;
        uint64_t flags = strcmp(name, "creat") == 0 ? (O_WRONLY | O_CREAT | O_TRUNC) : at ? args[2] : args[1];
        if (strcmp(name, "openat2") == 0) {
            struct open_how how;
            flags = read_child(pid, args[2], &how, sizeof(how)) ? how.flags : 0;
        }
        if (!read_child_string(pid, at ? args[1] : args[0], path, sizeof(path))) {
            record(GROUP_FILES, false, "%s (a path it couldn't show)", name);
            return 0;
        }
        resolve_child_path(pid, directory, path, where, sizeof(where));
        int access = (int)(flags & O_ACCMODE);
        bool writes = access != O_RDONLY || (flags & (O_CREAT | O_TRUNC));
        bool allowed = may_touch(where, writes);
        const char *how = access == O_RDONLY ? "read" : access == O_WRONLY ? "write" : "read and write";
        if (allowed && !writes && is_system_file(where)) { record(GROUP_SYSTEM_FILES, false, "%s", where); return 0; }
        bool device = strncmp(where, "/dev/", 5) == 0;
        record(device ? GROUP_DEVICES : GROUP_FILES, !allowed, "open %s%s: %s%s", how,
               (flags & O_CREAT) ? " (create)" : "", where, refusal_note(allowed));
        /* about to write: check the scratch folder's size first (writes themselves aren't stopped) */
        if (allowed && writes && disk_check(seconds_now())) return ENOSPC;
        return 0;   /* Landlock decides */
    }

    for (size_t i = 0; i < sizeof(PATH_CALLS) / sizeof(PATH_CALLS[0]); i++) {
        const PathCall *call = &PATH_CALLS[i];
        if (strcmp(call->name, name) != 0) continue;
        if (!read_child_string(pid, args[call->path], path, sizeof(path))) { record(GROUP_FILES, false, "%s (a path it couldn't show)", name); return 0; }
        resolve_child_path(pid, call->directory < 0 ? AT_FDCWD : (int)args[call->directory], path, where, sizeof(where));
        bool allowed = may_touch(where, true);
        if (call->second_path >= 0 && read_child_string(pid, args[call->second_path], second, sizeof(second))) {
            resolve_child_path(pid, call->second_directory < 0 ? AT_FDCWD : (int)args[call->second_directory], second, second_where, sizeof(second_where));
            allowed = allowed && may_touch(second_where, true);
            record(GROUP_FILES, !allowed, "%s %s to %s%s", call->verb, where, second_where, refusal_note(allowed));
        } else {
            record(GROUP_FILES, !allowed, "%s %s%s", call->verb, where, refusal_note(allowed));
        }
        return 0;
    }

    for (size_t i = 0; i < sizeof(PROCESS_CALLS) / sizeof(PROCESS_CALLS[0]); i++) {
        const ProcessCall *call = &PROCESS_CALLS[i];
        if (strcmp(call->name, name) != 0) continue;
        Who who = WHO_PROCESS;
        if (call->which >= 0) {
            long which = (long)(int)args[call->which] - call->which_base;
            who = which == 0 ? WHO_PROCESS : which == 1 ? WHO_GROUP : WHO_USER;
        }
        long target = (long)(int)args[call->pid];
        /* 0 means "myself"; the child is its own process group too (setsid) */
        if (who != WHO_USER && (target == 0 || target == g_plan.child)) {
            if (policy->trace_all) record(GROUP_OTHER, false, "%s", name);
            return 0;
        }
        if (who == WHO_USER) record(GROUP_PROCESSES, true, "%s every process of user %ld  (refused)", call->verb, target);
        else record(GROUP_PROCESSES, true, "%s %s %ld  (refused)", call->verb, who == WHO_GROUP ? "process group" : "process", target);
        return EPERM;
    }

    if (strcmp(name, "socket") == 0) {
        int family = (int)args[0];
        if (!policy->network) {
            record(GROUP_NETWORK, true, "open a socket: %s  (no network: refused)", family_name(family));
            return EACCES;
        }
        /* --network means the internet: a local socket could reach D-Bus, systemd or ssh-agent
         * (programs that act for you outside the sandbox), and the other families reach the kernel. */
        if (family != AF_INET && family != AF_INET6) {
            record(GROUP_NETWORK, true, "open a socket: %s  (--network allows IPv4 and IPv6 only: refused)", family_name(family));
            return EACCES;
        }
        record(GROUP_NETWORK, false, "open a socket: %s", family_name(family));
        return 0;
    }
    if (strcmp(name, "connect") == 0 || strcmp(name, "bind") == 0 || strcmp(name, "sendto") == 0) {
        bool sends = strcmp(name, "sendto") == 0;
        if (sends && args[4] == 0) return 0;   /* sendto on a connected socket: nothing new */
        char address[200];
        int family = describe_address(pid, sends ? args[4] : args[1], sends ? args[5] : args[2], address, sizeof(address));
        const char *verb = name[0] == 'c' ? "connect to" : name[0] == 'b' ? "listen on" : "send to";
        bool internet = family == AF_INET || family == AF_INET6;
        bool allowed = policy->network && internet;
        record(GROUP_NETWORK, !allowed, "%s %s%s", verb, address,
               allowed ? "" : !policy->network ? "  (no network: refused)" : "  (--network allows IPv4 and IPv6 only: refused)");
        return allowed ? 0 : EACCES;
    }
    if (strcmp(name, "listen") == 0 || strcmp(name, "accept") == 0 || strcmp(name, "accept4") == 0) {
        record(GROUP_NETWORK, false, "%s", name[0] == 'l' ? "wait for connections" : "accept a connection");
        return 0;
    }

    if (strcmp(name, "execve") == 0 || strcmp(name, "execveat") == 0) {
        bool at = name[6] == 'a';
        if (!read_child_string(pid, at ? args[1] : args[0], path, sizeof(path))) snprintf(path, sizeof(path), "(a path it couldn't show)");
        if (g_plan.mode == MODE_EDIT && !g_plan.exec_used) { g_plan.exec_used = true; return 0; }   /* starting edit_lang itself */
        record(GROUP_PROCESSES, true, "run the program %s  (refused)", path);
        return EPERM;
    }
    if (strcmp(name, "fork") == 0 || strcmp(name, "vfork") == 0 || strcmp(name, "clone") == 0 || strcmp(name, "clone3") == 0) {
        record(GROUP_PROCESSES, true, "start a new process or thread (%s)  (refused)", name);
        return EPERM;
    }
    if (strcmp(name, "kill") == 0 || strcmp(name, "tkill") == 0 || strcmp(name, "tgkill") == 0) {
        long target = (long)(int)args[0];
        int signal_number = (int)(strcmp(name, "tgkill") == 0 ? args[2] : args[1]);
        bool self = target == g_plan.child || (strcmp(name, "kill") == 0 && (target == 0 || target == -(long)g_plan.child));
        if (self) return 0;
        record(GROUP_PROCESSES, true, "send signal %d (%s) to process %ld  (refused)", signal_number,
               signal_number == 0 ? "only checks that it exists" : strsignal(signal_number), target);
        return EPERM;
    }
    if (strcmp(name, "ioctl") == 0) {
        char link[64], target[PATH_MAX];
        snprintf(link, sizeof(link), "/proc/%d/fd/%d", pid, (int)args[0]);
        ssize_t length = readlink(link, target, sizeof(target) - 1);
        target[length < 0 ? 0 : length] = '\0';
        if (target[0] == '/' && strcmp(target, "/dev/null") != 0) {
            record(GROUP_DEVICES, false, "ioctl 0x%llx on %s", (unsigned long long)args[1], target);
        } else if (policy->trace_all) {
            record(GROUP_OTHER, false, "ioctl");
        }
        return 0;
    }

    if (!g_plan.listener_closed && strcmp(name, "close") == 0 && (int)args[0] == g_shared->listener) {
        g_plan.listener_closed = true;   /* the sandbox's own step, not the code's */
        return 0;
    }
    record(GROUP_OTHER, false, "%s", name);
    return 0;
}

/* ---------- Output: passed through, with control bytes made visible ---------- */

static size_t g_output_budget = 1024 * 1024;
static size_t g_control_bytes;
static bool   g_output_cut;

static bool relay(int from, FILE *to) {
    uint8_t buffer[4096];
    ssize_t count = read(from, buffer, sizeof(buffer));
    if (count <= 0) return false;
    for (ssize_t i = 0; i < count; i++) {
        if (g_output_budget == 0) { g_output_cut = true; break; }
        uint8_t byte = buffer[i];
        if (byte == '\n' || byte == '\t' || (byte >= 0x20 && byte < 0x7f)) { fputc(byte, to); g_output_budget--; }
        else { fprintf(to, "\\x%02x", byte); g_control_bytes++; g_output_budget -= g_output_budget >= 4 ? 4 : g_output_budget; }
    }
    fflush(to);
    return true;
}

/* ---------- The scratch folder ---------- */

static char   g_scratch_listing[20][PATH_MAX + 64];
static size_t g_scratch_count;
static size_t g_scratch_more;

static int list_entry(const char *path, const struct stat *information, int type, struct FTW *where) {
    (void)type;
    if (where->level == 0) return 0;
    if (g_scratch_count < 20) {
        const char *relative = path + strlen(g_plan.scratch) + 1;
        if (S_ISDIR(information->st_mode)) snprintf(g_scratch_listing[g_scratch_count++], sizeof(g_scratch_listing[0]), "%s/", relative);
        else snprintf(g_scratch_listing[g_scratch_count++], sizeof(g_scratch_listing[0]), "%s (%lld bytes)", relative, (long long)information->st_size);
    } else {
        g_scratch_more++;
    }
    return 0;
}

static int remove_entry(const char *path, const struct stat *information, int type, struct FTW *where) {
    (void)information; (void)type; (void)where;
    remove(path);
    return 0;
}

/* ---------- The supervisor ---------- */


static void add_real_rule(char rules[][PATH_MAX], size_t *count, const char *path) {
    if (*count >= MAX_RULES) return;
    char real[PATH_MAX];
    snprintf(rules[(*count)++], PATH_MAX, "%s", realpath(path, real) ? real : path);
}

static int supervise(void) {
    const SandboxPolicy *policy = g_plan.policy;

    for (size_t i = 0; g_plan.mode == MODE_EDIT && i < sizeof(SYSTEM_READ_PATHS) / sizeof(SYSTEM_READ_PATHS[0]); i++) {
        add_real_rule(g_plan.read_rules, &g_plan.read_rule_count, SYSTEM_READ_PATHS[i]);
    }
    if (g_plan.mode == MODE_EDIT) {
        add_real_rule(g_plan.read_rules, &g_plan.read_rule_count, g_plan.edit_lang);
        add_real_rule(g_plan.read_rules, &g_plan.read_rule_count, g_plan.code_path);
    }
    for (size_t i = 0; i < policy->read_count; i++) add_real_rule(g_plan.read_rules, &g_plan.read_rule_count, policy->read_paths[i]);
    for (size_t i = 0; i < policy->write_count; i++) add_real_rule(g_plan.write_rules, &g_plan.write_rule_count, policy->write_paths[i]);
    add_real_rule(g_plan.write_rules, &g_plan.write_rule_count, g_plan.scratch);

    g_shared = mmap(NULL, sizeof(SharedPage), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (g_shared == MAP_FAILED) { system_error("mmap"); return 3; }
    memset(g_shared, 0, sizeof(SharedPage));
    g_shared->code_start = (uint64_t)(uintptr_t)g_plan.code;

    int output[2], errors[2];
    if (pipe2(output, O_CLOEXEC) < 0 || pipe2(errors, O_CLOEXEC) < 0) { system_error("pipe"); return 3; }

    fflush(NULL);
    double started = seconds_now();
    pid_t child = fork();
    if (child < 0) { system_error("fork"); return 3; }
    if (child == 0) {
        close(output[0]); close(errors[0]);
        child_main(output[1], errors[1]);
    }
    g_plan.child = child;
    close(output[1]); close(errors[1]);

    int status = 0;
    bool reaped = false;
    for (;;) {
        int stage = __atomic_load_n(&g_shared->stage, __ATOMIC_ACQUIRE);
        if (stage != 0) break;
        if (waitpid(child, &status, WNOHANG) == child) { reaped = true; break; }
        usleep(200);
    }
    if (reaped || __atomic_load_n(&g_shared->stage, __ATOMIC_ACQUIRE) < 0) {
        if (!reaped) waitpid(child, &status, 0);
        fprintf(stderr, "%s: couldn't set up the sandbox: %s\n", program_name,
                g_shared->setup_error[0] ? g_shared->setup_error : "the child stopped early");
        return 3;
    }

    int pidfd = (int)syscall(SYS_pidfd_open, child, 0);
    int listener = pidfd < 0 ? -1 : (int)syscall(SYS_pidfd_getfd, pidfd, g_shared->listener, 0);
    if (listener < 0) {
        fprintf(stderr, "%s: couldn't take the seccomp listener: %s\n", program_name, strerror(errno));
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
        return 3;
    }
    close(pidfd);
    __atomic_store_n(&g_shared->stage, 2, __ATOMIC_RELEASE);

    struct seccomp_notif_sizes sizes;
    if (syscall(SYS_seccomp, SECCOMP_GET_NOTIF_SIZES, 0, &sizes) < 0) { system_error("seccomp sizes"); kill(child, SIGKILL); return 3; }
    struct seccomp_notif *notice = calloc(1, sizes.seccomp_notif > sizeof(struct seccomp_notif) ? sizes.seccomp_notif : sizeof(struct seccomp_notif));
    struct seccomp_notif_resp *response = calloc(1, sizes.seccomp_notif_resp > sizeof(struct seccomp_notif_resp) ? sizes.seccomp_notif_resp : sizeof(struct seccomp_notif_resp));
    if (!notice || !response) { fprintf(stderr, "%s: out of memory\n", program_name); kill(child, SIGKILL); return 3; }

    double deadline = started + policy->time_limit;
    bool timed_out = false;
    double next_measure = started;
    int output_fd = output[0], error_fd = errors[0];
    while (listener >= 0 || output_fd >= 0 || error_fd >= 0) {
        struct pollfd watch[3];
        int watch_count = 0, listener_slot = -1, output_slot = -1, error_slot = -1;
        if (listener >= 0)  { listener_slot = watch_count; watch[watch_count++] = (struct pollfd){ listener, POLLIN, 0 }; }
        if (output_fd >= 0) { output_slot = watch_count;   watch[watch_count++] = (struct pollfd){ output_fd, POLLIN, 0 }; }
        if (error_fd >= 0)  { error_slot = watch_count;    watch[watch_count++] = (struct pollfd){ error_fd, POLLIN, 0 }; }
        double now = seconds_now(), left = deadline - now;
        bool stopped = timed_out || g_disk_full;
        if (left <= 0 && !stopped) { timed_out = true; stopped = true; kill(child, SIGKILL); }
        if (!stopped && now >= next_measure) {   /* a few times a second: the scratch folder's size */
            stopped = disk_check(now);
            next_measure = now + 0.2;
        }
        int wait_ms = stopped ? 200 : (int)((left < 0.2 ? left : 0.2) * 1000) + 1;
        int ready = poll(watch, (nfds_t)watch_count, wait_ms);
        if (ready < 0 && errno != EINTR) break;
        if (ready <= 0) continue;

        if (listener_slot >= 0 && (watch[listener_slot].revents & POLLIN)) {
            memset(notice, 0, sizes.seccomp_notif);
            if (ioctl(listener, SECCOMP_IOCTL_NOTIF_RECV, notice) == 0) {
                int refusal = decide((pid_t)notice->pid, (long)notice->data.nr, notice->data.args);
                /* The child may have died while we read its memory: then the id is stale. */
                if (ioctl(listener, SECCOMP_IOCTL_NOTIF_ID_VALID, &notice->id) == 0) {
                    memset(response, 0, sizes.seccomp_notif_resp);
                    response->id = notice->id;
                    if (refusal) response->error = -refusal;
                    else response->flags = SECCOMP_USER_NOTIF_FLAG_CONTINUE;
                    ioctl(listener, SECCOMP_IOCTL_NOTIF_SEND, response);
                }
            }
        } else if (listener_slot >= 0 && (watch[listener_slot].revents & (POLLHUP | POLLERR))) {
            close(listener);
            listener = -1;
        }
        if (output_slot >= 0 && (watch[output_slot].revents & (POLLIN | POLLHUP)) && !relay(output_fd, stdout)) { close(output_fd); output_fd = -1; }
        if (error_slot >= 0 && (watch[error_slot].revents & (POLLIN | POLLHUP)) && !relay(error_fd, stderr)) { close(error_fd); error_fd = -1; }
    }

    struct rusage usage;
    memset(&usage, 0, sizeof(usage));
    wait4(child, &status, 0, &usage);
    double elapsed = seconds_now() - started;
    bool over_at_end = false;
    if (!g_disk_full) { measure_scratch(); over_at_end = over_budget(); }   /* it may have finished between two looks */
    free(notice);
    free(response);

    /* ---------- The report ---------- */
    printf("\n--- %s report ---\n", program_name);
    if (g_plan.mode == MODE_EDIT) printf("ran:      edit_lang %s\n", g_plan.code_path);
    else printf("ran:      %zu bytes of x86-64 machine code from %s (offset 0x%lx)\n", g_plan.code_length, g_plan.code_path, g_plan.code_offset);

    bool failed = false;
    printf("result:   ");
    if (timed_out) {
        printf("stopped: still running after the time limit (%d s)\n", policy->time_limit);
        failed = true;
    } else if (g_disk_full) {
        if (g_disk_entries > SCRATCH_MAX_ENTRIES) printf("stopped: made more than %d files and folders in its scratch folder\n", SCRATCH_MAX_ENTRIES);
        else printf("stopped: its scratch folder used more than %d MB of disk (--disk)\n", policy->disk_limit);
        failed = true;
    } else if (g_plan.mode == MODE_BYTES && __atomic_load_n(&g_shared->finished, __ATOMIC_ACQUIRE)) {
        printf("the code returned %lld (0x%llx)\n", (long long)g_shared->result, (unsigned long long)g_shared->result);
    } else if (g_plan.mode == MODE_BYTES && g_shared->fault_signal) {
        uint64_t start = g_shared->code_start, at = g_shared->fault_instruction;
        printf("crashed: %s", strsignal(g_shared->fault_signal));
        if (at >= start && at < start + g_plan.code_length) printf(" at byte +0x%llx of the code", (unsigned long long)(at - start));
        else printf(" at 0x%llx (outside the code)", (unsigned long long)at);
        if (g_shared->fault_signal == SIGSEGV || g_shared->fault_signal == SIGBUS) printf(", touching address 0x%llx", (unsigned long long)g_shared->fault_address);
        printf("\n");
        failed = true;
    } else if (WIFEXITED(status)) {
        printf("finished, exit code %d\n", WEXITSTATUS(status));
        failed = WEXITSTATUS(status) != 0;
        if (over_at_end) {
            printf("          but its scratch folder used %.1f MB in %zu files and folders: more than --disk %d MB (or %d entries)\n",
                   (double)g_disk_bytes / (1024.0 * 1024.0), g_disk_entries, policy->disk_limit, SCRATCH_MAX_ENTRIES);
            failed = true;
        }
    } else if (WIFSIGNALED(status)) {
        int signal_number = WTERMSIG(status);
        printf("killed by %s%s\n", strsignal(signal_number), signal_number == SIGXCPU ? " (the CPU time limit)" :
               signal_number == SIGSYS ? " (a system call for another architecture)" : "");
        failed = true;
    }
    printf("time:     %.3f s, peak memory %.1f MB\n", elapsed, (double)usage.ru_maxrss / 1024.0);

    int refused = 0;
    for (Group group = 0; group < GROUP_COUNT; group++) {
        int shown = 0;
        for (size_t i = 0; i < g_event_count; i++) {
            const Event *event = &g_events[i];
            if (event->group != group) continue;
            if (event->refused) refused += event->count;
            if (shown == 0) printf("\n%s:\n", GROUP_TITLES[group]);
            if (group == GROUP_SYSTEM_FILES && !policy->trace_all && shown >= 3) { shown++; continue; }
            if (event->count > 1) printf("  %s  (x%d)\n", event->text, event->count);
            else printf("  %s\n", event->text);
            shown++;
        }
        if (group == GROUP_SYSTEM_FILES && !policy->trace_all && shown > 3) printf("  ... and %d more (--trace-all lists them)\n", shown - 3);
    }
    if (g_events_dropped) printf("  (%zu more events not kept)\n", g_events_dropped);

    nftw(g_plan.scratch, list_entry, 16, FTW_PHYS);
    if (g_scratch_count) {
        printf("\nscratch folder %s:\n", g_plan.scratch);
        for (size_t i = 0; i < g_scratch_count; i++) printf("  %s\n", g_scratch_listing[i]);
        if (g_scratch_more) printf("  ... and %zu more\n", g_scratch_more);
    }
    if (policy->keep_scratch) printf("\nkept the scratch folder: %s\n", g_plan.scratch);
    else nftw(g_plan.scratch, remove_entry, 16, FTW_DEPTH | FTW_PHYS);

    if (g_control_bytes) printf("\noutput: %zu control or non-ASCII bytes, shown as \\xNN\n", g_control_bytes);
    if (g_output_cut) printf("output: cut off after 1 MB\n");

    printf("\nverdict:  ");
    if (refused) printf("tried to reach outside the sandbox (%d refused or blocked)%s\n", refused, failed ? ", and it failed" : "");
    else if (failed) printf("stayed inside the sandbox, but it failed\n");
    else printf("stayed inside the sandbox\n");
    return refused ? 1 : failed ? 2 : 0;
}

static bool make_scratch(void) {
    snprintf(g_plan.scratch, sizeof(g_plan.scratch), "/tmp/edit_sandbox.XXXXXX");
    if (!mkdtemp(g_plan.scratch)) { system_error("mkdtemp"); return false; }
    return true;
}

static void print_plan(const char *what) {
    const SandboxPolicy *policy = g_plan.policy;
    fprintf(stderr, "%s: running %s\n", program_name, what);
    fprintf(stderr, "  may read:  %s", g_plan.mode == MODE_EDIT ? "the code, edit_lang, system libraries" : "nothing");
    for (size_t i = 0; i < policy->read_count; i++) fprintf(stderr, ", %s", policy->read_paths[i]);
    fprintf(stderr, "\n  may write: its scratch folder");
    for (size_t i = 0; i < policy->write_count; i++) fprintf(stderr, ", %s", policy->write_paths[i]);
    fprintf(stderr, "\n  network: %s; time: %d s; memory: %d MB%s\n\n", policy->network ? "on" : "off",
            policy->time_limit, policy->memory_limit, policy->trace_all ? "; tracing every system call" : "");
}

int run_edit_file(const SandboxPolicy *policy, const char *edit_lang_path, const char *code_path) {
    memset(&g_plan, 0, sizeof(g_plan));
    g_plan.mode = MODE_EDIT;
    g_plan.policy = policy;
    if (!realpath(edit_lang_path, g_plan.edit_lang)) { fprintf(stderr, "%s: %s: %s\n", program_name, edit_lang_path, strerror(errno)); return 3; }
    if (!realpath(code_path, g_plan.code_path)) { fprintf(stderr, "%s: %s: %s\n", program_name, code_path, strerror(errno)); return 3; }
    if (!make_scratch()) return 3;
    print_plan(g_plan.code_path);
    int result = supervise();
    if (result == 3) nftw(g_plan.scratch, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    return result;
}

int run_machine_code(const SandboxPolicy *policy, const char *code_path, long offset, long length) {
    memset(&g_plan, 0, sizeof(g_plan));
    g_plan.mode = MODE_BYTES;
    g_plan.policy = policy;
    g_plan.code_offset = offset;
    if (!realpath(code_path, g_plan.code_path)) { fprintf(stderr, "%s: %s: %s\n", program_name, code_path, strerror(errno)); return 3; }

    int fd = open(g_plan.code_path, O_RDONLY | O_CLOEXEC);
    struct stat information;
    if (fd < 0 || fstat(fd, &information) < 0) { fprintf(stderr, "%s: %s: %s\n", program_name, code_path, strerror(errno)); return 3; }
    if (offset < 0 || offset > information.st_size) { fprintf(stderr, "%s: offset 0x%lx is past the end of the file\n", program_name, offset); close(fd); return 3; }
    if (length <= 0 || length > information.st_size - offset) length = information.st_size - offset;
    if (length == 0) { fprintf(stderr, "%s: no bytes to run\n", program_name); close(fd); return 3; }

    size_t mapped = ((size_t)length + 4095) & ~(size_t)4095;
    uint8_t *code = mmap(NULL, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED || pread(fd, code, (size_t)length, offset) != length) {
        fprintf(stderr, "%s: can't read %ld bytes from %s\n", program_name, length, code_path);
        close(fd);
        return 3;
    }
    close(fd);
    if (mprotect(code, mapped, PROT_READ | PROT_EXEC) < 0) { system_error("mprotect"); return 3; }
    g_plan.code = code;
    g_plan.code_length = (size_t)length;

    if (!make_scratch()) return 3;
    char what[PATH_MAX + 64];
    snprintf(what, sizeof(what), "%ld bytes of machine code from %s", length, g_plan.code_path);
    print_plan(what);
    int result = supervise();
    if (result == 3) nftw(g_plan.scratch, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    munmap(code, mapped);
    return result;
}
