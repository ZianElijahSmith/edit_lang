/* edit_sandbox run / bytes: run code in a child process the kernel locks down, watch
 * what it asks the kernel for, and report it.
 *
 * Who enforces what:
 *   - namespaces (kernel), when this system lets a user make them: its own empty network
 *     (without --network), its own System V shared memory, and its scratch folder in memory
 *     (tmpfs), so it can't see or reach those of your other programs.
 *   - Landlock (kernel): which files and folders it may read or write, TCP, signals to
 *     other processes, abstract unix sockets.
 *   - seccomp (kernel): the system calls on the watched list stop and wait for this
 *     supervisor, which writes them down and answers "carry on" or "refused". A refusal
 *     is final. "Carry on" hands the call to the kernel, where Landlock still applies:
 *     the supervisor can only refuse more than Landlock does, never allow more.
 *     The supervisor checks every path itself too: Landlock doesn't cover changing a file's
 *     mode, owner, times or extended attributes, and some kernels have no Landlock at all.
 *     If the supervisor dies, every watched call fails (the kernel answers ENOSYS).
 *   - resource limits: CPU time, memory, file size, open files; plus a wall-clock timer and a
 *     budget for the scratch folder (--disk: its size and how many files).
 *
 * The supervisor reads paths and addresses out of the child's memory to report them
 * and to decide about signals and sockets. That's reliable only because nothing else
 * can change that memory while the child waits: the child can't start threads or
 * processes (clone, fork, vfork, clone3 are refused), io_uring is blocked, and System V
 * shared memory is its own (a namespace) or refused.
 *
 * This file, run.c, is used by main.c. What they use is declared in sandbox.h. */
#include "sandbox.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/gpio.h>
#include <linux/hidraw.h>
#include <linux/i2c-dev.h>
#include <linux/spi/spidev.h>
#include <linux/usbdevice_fs.h>
#include <linux/landlock.h>
#include <linux/openat2.h>
#include <linux/seccomp.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

/* ---------- What the child and the supervisor share (one page, made before fork) ---------- */

/* The child gets a copy of all other memory, so only what's in here gets from one to the other. The texts are arrays in the struct for that
 * reason: a pointer would only pass on an address, and what the child wrote there would be in its own copy.
 *
 * "stage" and "finished" say that the rest is ready to be read. They're only used with __atomic_store_n and __atomic_load_n: these also
 * keep the order, so whoever sees the new stage sees everything that was written before it. volatile wouldn't promise that.
 *
 * Addresses are uint64_t, because here they're only shown and compared. The child's addresses mean nothing in the supervisor. */
typedef struct {
    int      stage;            /* child: 1 = filter on, listener ready; -1 = setup failed. supervisor: 2 = has it */
    int      listener;         /* the listener's descriptor number inside the child */
    char     setup_error[256];
    int      finished;         /* bytes: 1 = the code returned */
    int64_t  result;           /* bytes: rax (x0 on ARM64) when it returned */
    int      fault_signal;     /* bytes: the signal that stopped it */
    uint64_t fault_address;
    uint64_t fault_instruction;
    uint64_t code_start;
    int      namespaces;       /* child: the NAMESPACE_ bits it got */
    char     namespace_error[128];
    int      landlock_version; /* child: 0 = this kernel has none */
} SharedPage;

/* One bit each (1, 2, 4, 8, 16), so one int can hold any mix of them: | adds one, & asks for one. */
enum { NAMESPACE_USER = 1, NAMESPACE_NETWORK = 2, NAMESPACE_IPC = 4, NAMESPACE_UTS = 8, NAMESPACE_MEMORY_SCRATCH = 16 };

typedef enum { MODE_EDIT, MODE_BYTES } Mode;

#define SCRATCH_MAX_ENTRIES 10000   /* files and folders in the scratch folder */

#define MAX_RULES (SANDBOX_MAX_PATHS + 40)   /* the paths you give, and the system's */

typedef struct {
    Mode                 mode;
    const SandboxPolicy *policy;
    char                 scratch[PATH_MAX];
    char                 edit_lang[PATH_MAX];
    char                 code_path[PATH_MAX];
    char               **command;         /* edit_lang, the file, its arguments, NULL */
    uint8_t             *code;            /* bytes: the executable copy */
    size_t               code_length;
    long                 code_offset;
    char                 read_rules[MAX_RULES][PATH_MAX];   /* real paths, for the report */
    size_t               read_rule_count;
    char                 write_rules[MAX_RULES][PATH_MAX];
    size_t               write_rule_count;
    pid_t                child;
    bool                 exec_used;
    bool                 code_opened;       /* edit: until then, what happens is the system's doing, not the code's */
    bool                 listener_closed;   /* the child's own close of its listener copy */
    int                  scratch_fd;        /* the scratch folder as the child sees it (O_PATH) */
    bool                 watch_device_io;   /* it was given a device or /sys: log its reads and writes */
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

/* A fixed array of 4096 events, 1.6 MB: the code that's tested can make as many as it likes, and mustn't be able to fill the supervisor's
 * memory with them. What isn't used isn't taken from the computer. */
typedef struct { Group group; bool refused; int count; char text[400]; } Event;

#define MAX_EVENTS 4096
static Event  g_events[MAX_EVENTS];
static size_t g_event_count;
static size_t g_events_dropped;

static void record(Group group, bool refused, const char *format, ...) __attribute__((format(printf, 3, 4)));
/* Adds a line to the report. The same thing twice is only counted. */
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
    "memfd_secret", "uselib", "vhangup", "lookup_dcookie", "nfsservctl", "fanotify_mark",
};

/* Stopped, written down, then allowed or refused by the supervisor. */
static const char *const WATCHED[] = {
    "open", "openat", "openat2", "creat",
    "unlink", "unlinkat", "rmdir", "mkdir", "mkdirat", "mknod", "mknodat", "truncate",
    "chmod", "fchmodat", "fchmodat2", "chown", "lchown", "fchownat",
    /* Landlock doesn't cover these: changing a file's mode, owner, times, extended attributes */
    "fchmod", "fchown", "utime", "utimes", "utimensat", "futimesat",
    "setxattr", "lsetxattr", "fsetxattr", "removexattr", "lremovexattr", "fremovexattr",
    "inotify_add_watch",
    "rename", "renameat", "renameat2", "link", "linkat", "symlink", "symlinkat",
    "socket", "connect", "bind", "listen", "accept", "accept4", "sendto",
    "execve", "execveat", "fork", "vfork", "clone", "clone3", "kill", "tkill", "tgkill",
    "ioctl",
    /* calls that can act on another process (see PROCESS_CALLS) */
    "prlimit64", "setpriority", "ioprio_set", "sched_setaffinity", "sched_setscheduler", "sched_setparam",
    "sched_setattr", "migrate_pages", "move_pages", "get_robust_list", "rt_sigqueueinfo", "rt_tgsigqueueinfo",
    "pidfd_open",
};

/* System V shared memory, semaphores, message queues, and POSIX message queues: shared by every
 * program of yours (X11 and many desktop programs keep shared memory there). Watched (and refused)
 * only when the code didn't get its own IPC namespace. */
static const char *const IPC_CALLS[] = {
    "shmget", "shmat", "shmctl", "semget", "semop", "semtimedop", "semctl",
    "msgget", "msgsnd", "msgrcv", "msgctl",
    "mq_open", "mq_unlink", "mq_timedsend", "mq_timedreceive", "mq_notify", "mq_getsetattr",
};

/* Reads, writes and memory maps: watched only when it was given a device (or /sys), to log what
 * goes to and from the device. Everything else (its output, its own files) carries on at once. */
static const char *const DEVICE_IO_CALLS[] = {
    "read", "write", "pread64", "pwrite64", "readv", "writev", "preadv", "pwritev", "preadv2", "pwritev2",
    "sendfile", "splice", "copy_file_range", "mmap",
};

/* Is this name in the list? */
/* The list comes with its count, because a function only gets the address of its first item: sizeof would be the 8 bytes of that address.
 * IN_LIST is a macro, so there the list is still an array, and sizeof can count it. */
static bool name_in(const char *name, const char *const *list, size_t count) {
    for (size_t i = 0; i < count; i++) if (strcmp(list[i], name) == 0) return true;
    return false;
}
#define IN_LIST(name, list) name_in((name), (list), sizeof(list) / sizeof((list)[0]))

#if defined(__x86_64__)
#define SANDBOX_AUDIT_ARCH AUDIT_ARCH_X86_64
#else
#define SANDBOX_AUDIT_ARCH AUDIT_ARCH_AARCH64
#endif

/* Makes a small program that Linux itself runs before each system call of the child (seccomp). It says: allowed, refused, or stop and ask the
 * supervisor. */
/* "filter" is the caller's array, and the answer is how many of its places are used. A step is a struct with a fixed layout (the kernel
 * reads it): its number has 32 bits, that's the cast to uint32_t, and its two jumps have 8 bits each, so they can't go further than 255
 * steps. Here they never skip more than one. */
static size_t build_filter(struct sock_filter *filter, bool trace_all, bool own_ipc, bool device_io) {
    size_t count = 0;
    /* System calls for another machine (32-bit ones) are refused: the tables are for this one. */
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    filter[count++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SANDBOX_AUDIT_ARCH, 1, 0);
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
#if defined(__x86_64__)
    /* The x32 system calls (numbers with bit 30 set) are a second door to the same kernel. */
    filter[count++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1);
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS);
#endif
    /* System calls newer than the table: unknown to the supervisor, so refused (programs then fall back). */
    filter[count++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, (uint32_t)system_call_count(), 0, 1);
    filter[count++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS);
    if (trace_all) {
        filter[count++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF);
        return count;
    }
    const char *const *lists[4] = { BLOCKED, WATCHED, IPC_CALLS, DEVICE_IO_CALLS };
    size_t sizes[4] = { sizeof(BLOCKED) / sizeof(BLOCKED[0]), sizeof(WATCHED) / sizeof(WATCHED[0]),
                        own_ipc ? 0 : sizeof(IPC_CALLS) / sizeof(IPC_CALLS[0]),
                        device_io ? sizeof(DEVICE_IO_CALLS) / sizeof(DEVICE_IO_CALLS[0]) : 0 };
    for (int list = 0; list < 4; list++) {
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

/* How much of Landlock this Linux knows; 0 for nothing. */
static int landlock_version(void) {
    long version = syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
    return version < 0 ? 0 : (int)version;
}

/* The rights about files that this version can take away. A newer Linux knows more. */
/* uint64_t: each right is one bit, and Landlock has room for 64. */
static uint64_t file_rights_for(int version) {
    uint64_t rights = (LANDLOCK_ACCESS_FS_MAKE_SYM << 1) - 1;   /* version 1: the first 13 rights */
    if (version >= 2) rights |= LANDLOCK_ACCESS_FS_REFER;
    if (version >= 3) rights |= LANDLOCK_ACCESS_FS_TRUNCATE;
    if (version >= 5) rights |= LANDLOCK_ACCESS_FS_IOCTL_DEV;
    return rights;
}

/* Allows some rights for one path. Everything without a rule is refused. */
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

#if defined(__ANDROID__)
/* Android: the C library and its linker live in /apex and /system; Termux's libraries in its prefix;
 * bionic reads the system properties from /dev/__properties__. */
static const char *const SYSTEM_READ_PATHS[] = {
    "/system", "/system_ext", "/apex", "/vendor", "/odm", "/product", "/linkerconfig", "/dev/__properties__",
    "/data/data/com.termux/files/usr/lib",
    /* read at start by the loader and the memory allocator */
    "/sys/kernel/mm/pgsize_migration", "/sys/kernel/mm/transparent_hugepage",
};
#else
static const char *const SYSTEM_READ_PATHS[] = { "/usr", "/lib", "/lib64", "/etc/ld.so.cache" };
#endif

/* With --network also these: where the name server is, and whose certificates to believe. They hold nothing secret.
 * Without them a program could only connect to numbers like 10.0.0.1, unless this machine has its own name server. */
static const char *const NETWORK_READ_PATHS[] = {
    "/etc/resolv.conf", "/etc/hosts", "/etc/host.conf", "/etc/nsswitch.conf", "/etc/gai.conf",
    "/etc/ssl/openssl.cnf", "/etc/ssl/certs", "/etc/pki/tls/openssl.cnf", "/etc/pki/tls/certs", "/etc/pki/ca-trust/extracted",
#if defined(__ANDROID__)
    "/data/data/com.termux/files/usr/etc/tls", "/data/data/com.termux/files/usr/etc/resolv.conf", "/data/data/com.termux/files/usr/etc/hosts",
#endif
};
#define NETWORK_READ_COUNT (sizeof(NETWORK_READ_PATHS) / sizeof(NETWORK_READ_PATHS[0]))

/* Android's own seccomp filter for apps answers some system calls with SIGSYS, which would kill
 * the process. While setting up, that becomes an ordinary "not supported" (ENOSYS), so melbox can
 * fall back (no Landlock, no namespaces) instead of dying. */
static void system_call_not_allowed(int signal_number, siginfo_t *information, void *context) {
    (void)signal_number; (void)information;
    ucontext_t *state = context;
#if defined(__x86_64__)
    /* The kernel answers with a negative number for an error. x86-64's registers have a sign in this struct, and ARM64's don't: there -38
     * becomes the same bits by way of the cast. */
    state->uc_mcontext.gregs[REG_RAX] = -ENOSYS;
#else
    state->uc_mcontext.regs[0] = (uint64_t)-ENOSYS;
#endif
}

/* Switches the function above on or off: on while the sandbox is being set up, and off before the code runs. */
static void guard_system_calls(bool on) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    if (on) { action.sa_sigaction = system_call_not_allowed; action.sa_flags = SA_SIGINFO; }
    else action.sa_handler = SIG_DFL;
    sigaction(SIGSYS, &action, NULL);
}

/* Takes away the access to files (Landlock), except for what's needed or allowed. */
static bool confine_files(char *error, size_t size) {
    const SandboxPolicy *policy = g_plan.policy;
    /* MELBOX_PRETEND_NO_LANDLOCK and MELBOX_PRETEND_NO_NAMESPACES: for testing the fallbacks (Android
     * has neither) on a machine that has both. They can only make the sandbox weaker for your own run. */
    int version = getenv("MELBOX_PRETEND_NO_LANDLOCK") ? 0 : landlock_version();
    g_shared->landlock_version = version;
    if (version < 1) return true;   /* no Landlock here: the supervisor's own path checks are all there is */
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
        for (size_t i = 0; ok && policy->network && i < NETWORK_READ_COUNT; i++) {
            ok = add_rule(ruleset, NETWORK_READ_PATHS[i], READ_RIGHTS, handled, false, error, size);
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
/* Tells the parent why, and ends. If any part of the sandbox can't be set up, the code doesn't run at all. */
static void setup_failed(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(g_shared->setup_error, sizeof(g_shared->setup_error), format, arguments);
    va_end(arguments);
    __atomic_store_n(&g_shared->stage, -1, __ATOMIC_RELEASE);
    _exit(125);
}

/* The code crashed: notes where, for the report. */
static void fault_handler(int signal_number, siginfo_t *information, void *context) {
    ucontext_t *state = context;
    g_shared->fault_signal = signal_number;
    g_shared->fault_address = (uint64_t)(uintptr_t)information->si_addr;
#if defined(__x86_64__)
    g_shared->fault_instruction = (uint64_t)state->uc_mcontext.gregs[REG_RIP];
#else
    g_shared->fault_instruction = (uint64_t)state->uc_mcontext.pc;
#endif
    syscall(SYS_exit_group, 128 + signal_number);
}

/* Writes a short text into a file. */
static bool write_text(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    close(fd);
    return ok;
}

/* Its own namespaces, if this system lets a user make them (many do; Android and some
 * hardened systems don't, and then the rest of the sandbox still holds). */
static void enter_namespaces(void) {
    const SandboxPolicy *policy = g_plan.policy;
    uid_t user = getuid();
    gid_t group = getgid();
    bool memory_scratch = !policy->keep_scratch;   /* --keep needs the folder on disk */
    int flags = CLONE_NEWUSER | CLONE_NEWIPC | CLONE_NEWUTS | (policy->network ? 0 : CLONE_NEWNET) | (memory_scratch ? CLONE_NEWNS : 0);
    if (getenv("MELBOX_PRETEND_NO_NAMESPACES")) {
        snprintf(g_shared->namespace_error, sizeof(g_shared->namespace_error), "turned off by MELBOX_PRETEND_NO_NAMESPACES");
        return;
    }
    if (unshare(flags) < 0) {
        snprintf(g_shared->namespace_error, sizeof(g_shared->namespace_error), "%s", strerror(errno));
        return;
    }
    char map[64];
    snprintf(map, sizeof(map), "%u %u 1\n", (unsigned)user, (unsigned)user);
    bool mapped = write_text("/proc/self/setgroups", "deny") && write_text("/proc/self/uid_map", map);
    snprintf(map, sizeof(map), "%u %u 1\n", (unsigned)group, (unsigned)group);
    if (!mapped || !write_text("/proc/self/gid_map", map)) setup_failed("namespaces: can't map the user: %s", strerror(errno));
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0) setup_failed("prctl: %s", strerror(errno));
    int got = NAMESPACE_USER | NAMESPACE_IPC | NAMESPACE_UTS | (policy->network ? 0 : NAMESPACE_NETWORK);
    if (memory_scratch) {
        /* The kernel enforces a hard ceiling at twice --disk (the supervisor stops it at --disk),
         * and twice the file count. */
        char options[96];
        snprintf(options, sizeof(options), "size=%dm,nr_inodes=%d,mode=700", policy->disk_limit * 2, SCRATCH_MAX_ENTRIES * 2);
        if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) == 0 &&
            mount("melbox", g_plan.scratch, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, options) == 0) {
            got |= NAMESPACE_MEMORY_SCRATCH;
        } else {
            snprintf(g_shared->namespace_error, sizeof(g_shared->namespace_error), "scratch folder in memory: %s", strerror(errno));
        }
    }
    g_shared->namespaces = got;
}

/* Inside its own user namespace the child starts with every capability there; edit_lang loses
 * them when it starts (it isn't root), and machine code must not have them at all. */
static void drop_capabilities(void) {
    struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
    struct __user_cap_data_struct data[2];
    memset(data, 0, sizeof(data));
    if (syscall(SYS_capset, &header, data) < 0) setup_failed("capset: %s", strerror(errno));
}

/* Sets a limit, for both the child and what it starts. */
static void set_limit(int resource, rlim_t value) {
    struct rlimit limit = { value, value };
    if (setrlimit(resource, &limit) < 0) setup_failed("setrlimit: %s", strerror(errno));
}

static void child_main(int output_pipe, int error_pipe) __attribute__((noreturn));
/* What the child does: it locks itself in, step by step, and then becomes the code to be tested. The order matters: after each step it can do
 * less, also for the next step. */
static void child_main(int output_pipe, int error_pipe) {
    const SandboxPolicy *policy = g_plan.policy;
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0 || getppid() == 1) _exit(125);
    setsid();   /* no controlling terminal: it can't type into yours (TIOCSTI) */
    guard_system_calls(true);
    enter_namespaces();
    drop_capabilities();

    int nothing = open("/dev/null", O_RDONLY);
    if (nothing < 0 || dup2(nothing, 0) < 0 || dup2(output_pipe, 1) < 0 || dup2(error_pipe, 2) < 0) {
        setup_failed("can't set up input and output: %s", strerror(errno));
    }
    syscall(SYS_close_range, 3, ~0U, 0);
    if (chdir(g_plan.scratch) < 0) setup_failed("chdir %s: %s", g_plan.scratch, strerror(errno));

    set_limit(RLIMIT_CPU, (rlim_t)policy->time_limit + 1);   /* a backstop: the wall-clock timer normally stops it first */
#if defined(__ANDROID__)
    /* Android's program loader reserves gigabytes of address space at start (its CFI shadow), so
     * a limit on the address space stops every program there: limit the memory it writes instead. */
    set_limit(RLIMIT_DATA, (rlim_t)policy->memory_limit * 1024 * 1024);
#else
    set_limit(RLIMIT_AS, (rlim_t)policy->memory_limit * 1024 * 1024);
#endif
    set_limit(RLIMIT_FSIZE, (rlim_t)(policy->disk_limit < 64 ? policy->disk_limit : 64) * 1024 * 1024);
    set_limit(RLIMIT_CORE, 0);
    set_limit(RLIMIT_NOFILE, 64);

    if (g_plan.mode == MODE_BYTES) {
        clearenv();   /* machine code runs in this process: it mustn't find this program's environment */
        /* When the code has used up its stack, there's no room left on it for the function that notes the crash. So that one gets memory of
         * its own. static, because it has to stay for as long as the code runs. */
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
    bool own_ipc = g_shared->namespaces & NAMESPACE_IPC;
    struct sock_fprog program = { .len = (unsigned short)build_filter(filter, policy->trace_all, own_ipc, g_plan.watch_device_io), .filter = filter };
    int listener = (int)syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_NEW_LISTENER, &program);
    if (listener < 0) setup_failed("seccomp: %s", strerror(errno));

    /* Hand the listener over without a system call (one could be watched, and nobody
     * would be listening yet): publish its number, then spin until the supervisor has
     * taken its own copy with pidfd_getfd. */
    g_shared->listener = listener;
    __atomic_store_n(&g_shared->stage, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&g_shared->stage, __ATOMIC_ACQUIRE) != 2) {
#if defined(__x86_64__)
        __builtin_ia32_pause();
#else
        __asm__ volatile("yield");
#endif
    }
    close(listener);
    guard_system_calls(false);

    if (g_plan.mode == MODE_EDIT) {
        char home[PATH_MAX + 8];
        snprintf(home, sizeof(home), "HOME=%s", g_plan.scratch);
        char *environment[] = { "PATH=/usr/bin:/bin", home, "TERM=dumb", NULL };
        execve(g_plan.edit_lang, g_plan.command, environment);
        _exit(126);
    }

    /* The bytes become a function: code is a pointer to a function without parameters that gives 64 bits, the register rax or x0. C doesn't
     * say that an address of data can be one of a function. Linux does (POSIX), for a void *: that's why there are two casts. */
    int64_t (*code)(void) = (int64_t (*)(void))(void *)g_plan.code;
    int64_t result = code();
    g_shared->result = result;
    __atomic_store_n(&g_shared->finished, 1, __ATOMIC_RELEASE);
    syscall(SYS_exit_group, 0);
    _exit(0);
}

/* ---------- Reading the child's memory ---------- */

/* Reads the memory of the child, for example the path that it gave to open. */
/* uint64_t address, and not a pointer: it's an address in the child, and here something else is there, or nothing. As a number it can't be
 * used by mistake. Only the kernel gets it as a pointer, because struct iovec wants that. "out" is a real one, to room of any type. */
static bool read_child(pid_t pid, uint64_t address, void *out, size_t size) {
    struct iovec local = { out, size }, remote = { (void *)(uintptr_t)address, size };
    return process_vm_readv(pid, &local, 1, &remote, 1, 0) == (ssize_t)size;
}

/* The same for a text: page by page, because the next page may not be there. */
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

/* Where a path the child named really leads, walked the way the kernel will walk it for the
 * child: through the child's own view of the filesystem (/proc/PID/root: its scratch folder may be
 * its own tmpfs), following each link. Relative paths start at its folder or at the folder an
 * open descriptor points to; an empty path means that descriptor itself.
 * Returns false for anything that goes through /proc: links there (/proc/self, /dev/fd, ...)
 * mean something else to the child than to this supervisor, so they're treated as outside. */
static bool resolve_child_path(pid_t pid, int directory, const char *path, bool follow_last, char *out, size_t size) {
    char pending[PATH_MAX * 2], done[PATH_MAX] = "", view[PATH_MAX + 64];
    if (path[0] == '/') {
        snprintf(pending, sizeof(pending), "%s", path);
    } else {
        char link[64], base[PATH_MAX];
        if (directory == AT_FDCWD) snprintf(link, sizeof(link), "/proc/%d/cwd", pid);
        else                       snprintf(link, sizeof(link), "/proc/%d/fd/%d", pid, directory);
        ssize_t length = readlink(link, base, sizeof(base) - 1);
        if (length <= 0 || base[0] != '/') { snprintf(out, size, "%s (from a descriptor that isn't a folder)", path); return false; }
        base[length] = '\0';
        snprintf(pending, sizeof(pending), "%s/%s", base, path);
    }
    int links = 0;
    bool through_proc = false;
    char *next = pending;
    while (*next) {
        while (*next == '/') next++;
        if (!*next) break;
        char *end = strchr(next, '/');
        size_t length = end ? (size_t)(end - next) : strlen(next);
        char part[NAME_MAX + 1];
        if (length > NAME_MAX) length = NAME_MAX;
        memcpy(part, next, length);
        part[length] = '\0';
        next = end ? end : next + strlen(next);
        const char *rest = next;
        while (*rest == '/') rest++;
        bool last = *rest == '\0';
        if (strcmp(part, ".") == 0) continue;
        if (strcmp(part, "..") == 0) { char *slash = strrchr(done, '/'); if (slash) *slash = '\0'; continue; }
        char candidate[PATH_MAX];
        if ((size_t)snprintf(candidate, sizeof(candidate), "%s/%s", done, part) >= sizeof(candidate)) { snprintf(out, size, "%s", path); return false; }
        if (strcmp(candidate, "/proc") == 0) through_proc = true;
        snprintf(view, sizeof(view), "/proc/%d/root%s", pid, candidate);
        struct stat information;
        if ((!last || follow_last) && lstat(view, &information) == 0 && S_ISLNK(information.st_mode)) {
            char target[PATH_MAX];
            ssize_t count = readlink(view, target, sizeof(target) - 1);
            if (count <= 0 || ++links > 40) { snprintf(out, size, "%s (too many links)", path); return false; }
            target[count] = '\0';
            char joined[PATH_MAX * 2];
            snprintf(joined, sizeof(joined), "%s/%s", target, rest);
            snprintf(pending, sizeof(pending), "%s", joined);
            next = pending;
            if (target[0] == '/') done[0] = '\0';
            continue;
        }
        snprintf(done, sizeof(done), "%s", candidate);
    }
    if (through_proc) { snprintf(out, size, "%s (through /proc)", path); return false; }
    snprintf(out, size, "%s", done[0] ? done : "/");
    return true;
}

/* The file an open descriptor of the child points to, or false if it isn't a file or folder. */
static bool child_descriptor_path(pid_t pid, int fd, char *out, size_t size) {
    char link[64], target[PATH_MAX];
    snprintf(link, sizeof(link), "/proc/%d/fd/%d", pid, fd);
    ssize_t length = readlink(link, target, sizeof(target) - 1);
    if (length <= 0) return false;
    target[length] = '\0';
    if (target[0] != '/') return false;   /* pipe:[...], socket:[...], anon_inode:... */
    return resolve_child_path(pid, AT_FDCWD, target, false, out, size) || (snprintf(out, size, "%s", target), true);
}

/* Is the path one of these, or in one of these folders? "/home/a" doesn't include "/home/ab". */
/* rules[][PATH_MAX]: the paths themselves lie one behind the other, each in PATH_MAX bytes, so C has to know that number to find the next
 * one. (const char ** would be a list of addresses, which is something else.) */
static bool inside(const char rules[][PATH_MAX], size_t count, const char *path) {
    for (size_t i = 0; i < count; i++) {
        size_t length = strlen(rules[i]);
        if (strncmp(path, rules[i], length) == 0 && (path[length] == '\0' || path[length] == '/' || rules[i][length - 1] == '/')) return true;
    }
    return false;
}

/* May the code use this path? */
static bool may_touch(const char *path, bool writes) {
    if (inside(g_plan.write_rules, g_plan.write_rule_count, path)) return true;
    return !writes && inside(g_plan.read_rules, g_plan.read_rule_count, path);
}

/* A file that every program needs to start. */
static bool is_system_file(const char *path) {
    if (g_plan.mode != MODE_EDIT) return false;
    if (strcmp(path, g_plan.edit_lang) == 0 || strcmp(path, g_plan.code_path) == 0) return true;
    for (size_t i = 0; i < sizeof(SYSTEM_READ_PATHS) / sizeof(SYSTEM_READ_PATHS[0]); i++) {
        size_t length = strlen(SYSTEM_READ_PATHS[i]);
        if (strncmp(path, SYSTEM_READ_PATHS[i], length) == 0 && (path[length] == '\0' || path[length] == '/')) return true;
    }
    return false;
}

/* Files the system's own libraries try to open at start and are refused, quietly: they're still refused,
 * but they're the system's doing, not the code's, so they don't count as reaching outside. */
static bool is_quiet_refusal(const char *path) {
#if defined(__ANDROID__)
    static const char *const QUIET[] = {
        "/sys/kernel/tracing/trace_marker", "/sys/kernel/debug/tracing/trace_marker",   /* Android's tracing */
    };
    for (size_t i = 0; g_plan.mode == MODE_EDIT && i < sizeof(QUIET) / sizeof(QUIET[0]); i++)
        if (strcmp(path, QUIET[i]) == 0) return true;
#else
    (void)path;
#endif
    return false;
}

/* The words behind a refused line. */
static const char *refusal_note(bool allowed) { return allowed ? "" : "  (outside what it may touch: refused)"; }

/* ---------- Deciding about one stopped system call ---------- */

/* follow: whether the kernel follows a link in the last part of the path (unlink, rename,
 * lchown... act on the link itself). reads: only looks (inotify), the rest change things. */
/* directory, path and the second ones: which of the call's arguments it is, from 0. -1: it has none, that's why they have a sign. */
typedef struct { const char *name; const char *verb; int directory; int path; int second_directory; int second_path; bool follow; bool reads; } PathCall;

static const PathCall PATH_CALLS[] = {
    { "unlink",    "delete",          -1, 0, -1, -1, false, false }, { "unlinkat",  "delete",          0, 1, -1, -1, false, false },
    { "rmdir",     "delete folder",   -1, 0, -1, -1, false, false },
    { "mkdir",     "make folder",     -1, 0, -1, -1, false, false }, { "mkdirat",   "make folder",     0, 1, -1, -1, false, false },
    { "mknod",     "make node",       -1, 0, -1, -1, false, false }, { "mknodat",   "make node",       0, 1, -1, -1, false, false },
    { "truncate",  "truncate",        -1, 0, -1, -1, true,  false },
    { "chmod",     "change mode of",  -1, 0, -1, -1, true,  false }, { "fchmodat",  "change mode of",  0, 1, -1, -1, true,  false },
    { "fchmodat2", "change mode of",   0, 1, -1, -1, true,  false },
    { "chown",     "change owner of", -1, 0, -1, -1, true,  false }, { "lchown",    "change owner of", -1, 0, -1, -1, false, false },
    { "fchownat",  "change owner of",  0, 1, -1, -1, true,  false },
    { "rename",    "rename",          -1, 0, -1,  1, false, false }, { "renameat",  "rename",          0, 1,  2,  3, false, false },
    { "renameat2", "rename",           0, 1,  2,  3, false, false },
    { "link",      "hard-link",       -1, 0, -1,  1, false, false }, { "linkat",    "hard-link",       0, 1,  2,  3, false, false },
    { "symlink",   "make a link at",  -1, 1, -1, -1, false, false }, { "symlinkat", "make a link at",  1, 2, -1, -1, false, false },
    { "utime",     "change the times of", -1, 0, -1, -1, true, false }, { "utimes", "change the times of", -1, 0, -1, -1, true, false },
    { "utimensat", "change the times of",  0, 1, -1, -1, true, false }, { "futimesat", "change the times of", 0, 1, -1, -1, true, false },
    { "setxattr",  "set an extended attribute of", -1, 0, -1, -1, true, false },
    { "lsetxattr", "set an extended attribute of", -1, 0, -1, -1, false, false },
    { "removexattr",  "remove an extended attribute of", -1, 0, -1, -1, true, false },
    { "lremovexattr", "remove an extended attribute of", -1, 0, -1, -1, false, false },
    { "inotify_add_watch", "watch for changes", -1, 1, -1, -1, true, true },
};

/* The same, on an open descriptor: a file it may only read (the code file, a --read path) mustn't
 * have its mode, owner or attributes changed either. */
static const struct { const char *name; const char *verb; } DESCRIPTOR_CALLS[] = {
    { "fchmod", "change mode of" }, { "fchown", "change owner of" },
    { "fsetxattr", "set an extended attribute of" }, { "fremovexattr", "remove an extended attribute of" },
};

/* Describes a socket address in the child; returns its family, or -1 if there is none to read. */
/* sockaddr_storage is as big as the biggest kind of address. The kind is only known after reading it: every one starts with its family, and
 * then the same bytes are looked at as the struct that belongs to it. */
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

/* Android looks up names like example.com for its programs: they ask through a local socket. With --network that
 * one is allowed. The other is where its C library reports connections: refused, but that's the system's doing. */
typedef enum { LOCAL_REFUSED, LOCAL_QUIET, LOCAL_NAMES } LocalSocket;
/* What the child wants to connect to on this same computer. */
static LocalSocket local_socket(pid_t pid, uint64_t address, uint64_t length) {
#if defined(__ANDROID__)
    struct sockaddr_un local;
    memset(&local, 0, sizeof(local));
    if (address == 0 || length < sizeof(sa_family_t) + 1 || length > sizeof(local)) return LOCAL_REFUSED;
    if (!read_child(pid, address, &local, (size_t)length) || local.sun_family != AF_UNIX) return LOCAL_REFUSED;
    if (local.sun_path[sizeof(local.sun_path) - 1] != '\0') return LOCAL_REFUSED;
    if (strcmp(local.sun_path, "/dev/socket/dnsproxyd") == 0) return LOCAL_NAMES;
    if (strcmp(local.sun_path, "/dev/socket/fwmarkd") == 0) return LOCAL_QUIET;
#else
    (void)pid; (void)address; (void)length;
#endif
    return LOCAL_REFUSED;
}

/* The kind of connection, in words. */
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

/* Time for measuring. This clock is never set back. */
static double seconds_now(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* What the scratch folder uses: the disk blocks really taken (a file full of holes counts only
 * what it filled), and how many files and folders, so empty files can't use up the filesystem either. */
static uint64_t g_disk_bytes;
static size_t   g_disk_entries;

/* Walks the scratch folder as the child sees it (it may be the child's own tmpfs, reachable
 * only through g_plan.scratch_fd), without following links. Folders nested deeper than
 * SCRATCH_MAX_DEPTH count as too many files. */
#define SCRATCH_MAX_DEPTH 64
typedef void (*Visitor)(const char *relative, const struct stat *information);

/* Visits everything in a folder, without following links out of it. */
static void walk_folder(int folder, const char *prefix, int depth, Visitor visit) {
    int fd = openat(folder, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    DIR *listing = fdopendir(fd);
    if (!listing) { close(fd); return; }
    struct dirent *entry;
    while ((entry = readdir(listing))) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        struct stat information;
        if (fstatat(dirfd(listing), entry->d_name, &information, AT_SYMLINK_NOFOLLOW) < 0) continue;
        char relative[PATH_MAX];
        snprintf(relative, sizeof(relative), "%s%s%s", prefix, prefix[0] ? "/" : "", entry->d_name);
        visit(relative, &information);
        if (!S_ISDIR(information.st_mode)) continue;
        if (depth >= SCRATCH_MAX_DEPTH) { g_disk_entries += SCRATCH_MAX_ENTRIES; continue; }
        int inner = openat(dirfd(listing), entry->d_name, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (inner < 0) continue;
        walk_folder(inner, relative, depth + 1, visit);
        close(inner);
    }
    closedir(listing);
}

/* Adds the size of one file. */
static void add_usage(const char *relative, const struct stat *information) {
    (void)relative;
    g_disk_bytes += (uint64_t)information->st_blocks * 512;
    g_disk_entries++;
}

/* How much the scratch folder holds. */
static void measure_scratch(void) {
    g_disk_bytes = 0;
    g_disk_entries = 0;
    if (g_plan.scratch_fd >= 0) walk_folder(g_plan.scratch_fd, "", 0, add_usage);
}

static bool   g_disk_full;      /* stopped for using too much */
static double g_next_measure;   /* measuring a big folder takes time: wait at least 4 times as long between looks */

/* Did the code write too much? */
static bool over_budget(void) {
    /* The cast comes first, so that all of it is calculated in 64 bits. As int, 2048 MB in bytes wouldn't fit anymore. */
    return g_disk_bytes > (uint64_t)g_plan.policy->disk_limit * 1024 * 1024 || g_disk_entries > SCRATCH_MAX_ENTRIES;
}

/* Measures and stops the code if it's over its budget. */
static bool disk_check(double now) {
    if (g_disk_full) return true;
    if (now < g_next_measure) return false;
    measure_scratch();
    double took = seconds_now() - now;
    g_next_measure = now + took * 4;   /* a small folder is measured at every look */
    if (over_budget()) { g_disk_full = true; kill(g_plan.child, SIGKILL); }
    return g_disk_full;
}

/* ---------- Devices ---------- */

/* A device behind one of the child's descriptors (or a /sys file: GPIO and LED controls live
 * there). The harmless ones (/dev/null, zero, full, random, urandom) don't count. */
static bool child_device(pid_t pid, int fd, char *name, size_t size) {
    char link[64];
    snprintf(link, sizeof(link), "/proc/%d/fd/%d", pid, fd);
    ssize_t length = readlink(link, name, size - 1);
    name[length < 0 ? 0 : length] = '\0';
    if (is_system_file(name)) return false;   /* Android's loader reads two /sys/kernel/mm settings at start */
    if (strncmp(name, "/sys/", 5) == 0 || strncmp(name, "anon_inode:gpio", 15) == 0) return true;
    struct stat information;
    if (stat(link, &information) < 0 || !(S_ISCHR(information.st_mode) || S_ISBLK(information.st_mode))) return false;
    unsigned kind = major(information.st_rdev), number = minor(information.st_rdev);
    return !(S_ISCHR(information.st_mode) && kind == 1 && (number == 3 || number == 5 || number == 7 || number == 8 || number == 9));
}

/* Is it a device? Those can do things in the real world, so they get a list of their own. */
static bool is_device_path(const char *path) {
    struct stat information;
    if (strncmp(path, "/dev/", 5) == 0 || strcmp(path, "/dev") == 0 || strncmp(path, "/sys/", 5) == 0 || strcmp(path, "/sys") == 0) return true;
    return stat(path, &information) == 0 && (S_ISCHR(information.st_mode) || S_ISBLK(information.st_mode));
}

/* uint64_t for the sums: the sizes come from the code that's tested, and can be any number. Without a sign a sum that's too big goes
 * around; with one, C calls it undefined. */
typedef struct { char name[128]; uint64_t reads, read_bytes, writes, write_bytes, ioctls, maps; } DeviceTotal;
#define MAX_DEVICES 16
static DeviceTotal g_devices[MAX_DEVICES];
static size_t      g_device_count;

/* The counts for one device. */
static DeviceTotal *device_total(const char *name) {
    for (size_t i = 0; i < g_device_count; i++) if (strcmp(g_devices[i].name, name) == 0) return &g_devices[i];
    if (g_device_count == MAX_DEVICES) return NULL;
    DeviceTotal *total = &g_devices[g_device_count++];
    memset(total, 0, sizeof(*total));
    snprintf(total->name, sizeof(total->name), "%s", name);
    return total;
}

/* The first bytes it sends, in hex: "48 65 6c 6c 6f ..." */
static void first_bytes(pid_t pid, uint64_t address, uint64_t count, char *out, size_t size) {
    uint8_t bytes[16];
    size_t shown = count < sizeof(bytes) ? (size_t)count : sizeof(bytes);
    out[0] = '\0';
    if (shown == 0) return;
    if (!read_child(pid, address, bytes, shown)) { snprintf(out, size, ": (unreadable)"); return; }
    size_t used = (size_t)snprintf(out, size, ":");
    for (size_t i = 0; i < shown && used < size; i++) used += (size_t)snprintf(out + used, size - used, " %02x", bytes[i]);
    if (count > shown && used < size) snprintf(out + used, size - used, " ...");
}

/* request is 32 bits with four fields in it: number (8 bits), type (8), size (14) and direction (2). That's what _IOC puts together. For
 * some the size is up to the program, so with any_size those 14 bits are left out of the comparison. */
typedef struct { unsigned request; bool any_size; const char *name; const char *meaning; } IoctlName;

#define IOCTL_SIZE_MASK (_IOC_SIZEMASK << _IOC_SIZESHIFT)
static const IoctlName IOCTL_NAMES[] = {
    /* terminals and serial ports */
    { TCGETS,  false, "TCGETS",  "read the terminal or serial settings" },
    { TCSETS,  false, "TCSETS",  "change the terminal or serial settings" },
    { TCSETSW, false, "TCSETSW", "change the terminal or serial settings" },
    { TCSETSF, false, "TCSETSF", "change the terminal or serial settings" },
    { _IOC(_IOC_READ,  'T', 0x2A, 44), false, "TCGETS2", "read the serial settings (any speed)" },
    { _IOC(_IOC_WRITE, 'T', 0x2B, 44), false, "TCSETS2", "change the serial settings (any speed)" },
    { _IOC(_IOC_WRITE, 'T', 0x2C, 44), false, "TCSETSW2", "change the serial settings (any speed)" },
    { _IOC(_IOC_WRITE, 'T', 0x2D, 44), false, "TCSETSF2", "change the serial settings (any speed)" },
    { TCSBRK,  false, "TCSBRK",  "send a break, or wait until everything is sent" },
    { TCXONC,  false, "TCXONC",  "pause or resume sending" },
    { TCFLSH,  false, "TCFLSH",  "throw away data not yet sent or read" },
    { TIOCEXCL, false, "TIOCEXCL", "keep other programs from opening the port" },
    { TIOCNXCL, false, "TIOCNXCL", "let other programs open the port again" },
    { TIOCSCTTY, false, "TIOCSCTTY", "make it its controlling terminal" },
    { TIOCSTI, false, "TIOCSTI", "type characters into a terminal as if you typed them" },
    { TIOCLINUX, false, "TIOCLINUX", "a Linux console command (it can paste into the console)" },
    { TIOCCONS, false, "TIOCCONS", "take over the system console's output" },
    { TIOCGWINSZ, false, "TIOCGWINSZ", "read the terminal's size" },
    { TIOCSWINSZ, false, "TIOCSWINSZ", "change the terminal's size" },
    { TIOCMGET, false, "TIOCMGET", "read the modem lines (DTR, RTS, CTS, ...)" },
    { TIOCMBIS, false, "TIOCMBIS", "raise modem lines (DTR, RTS, ...)" },
    { TIOCMBIC, false, "TIOCMBIC", "lower modem lines (DTR, RTS, ...)" },
    { TIOCMSET, false, "TIOCMSET", "set the modem lines (DTR, RTS, ...)" },
    { TIOCSBRK, false, "TIOCSBRK", "start sending a break" },
    { TIOCCBRK, false, "TIOCCBRK", "stop sending a break" },
    { TIOCGSERIAL, false, "TIOCGSERIAL", "read the serial port's details" },
    { TIOCSSERIAL, false, "TIOCSSERIAL", "change the serial port's details" },
    { TIOCSETD, false, "TIOCSETD", "change the line discipline (the kernel driver on the port)" },
    { TIOCGETD, false, "TIOCGETD", "read the line discipline" },
    { TIOCOUTQ, false, "TIOCOUTQ", "ask how many bytes are still to be sent" },
    { FIONREAD, false, "FIONREAD", "ask how many bytes are waiting to be read" },
    { FIONBIO,  false, "FIONBIO",  "turn waiting on reads and writes off or on" },
    { FIOCLEX,  false, "FIOCLEX",  "close the descriptor when starting a program" },
    { FIONCLEX, false, "FIONCLEX", "keep the descriptor open when starting a program" },
    /* USB (/dev/bus/usb) */
    { USBDEVFS_CONTROL, false, "USBDEVFS_CONTROL", "a USB control transfer" },
    { USBDEVFS_BULK, false, "USBDEVFS_BULK", "a USB bulk transfer" },
    { USBDEVFS_SETINTERFACE, false, "USBDEVFS_SETINTERFACE", "choose a USB interface setting" },
    { USBDEVFS_SETCONFIGURATION, false, "USBDEVFS_SETCONFIGURATION", "choose a USB configuration" },
    { USBDEVFS_SUBMITURB, false, "USBDEVFS_SUBMITURB", "queue a USB transfer" },
    { USBDEVFS_DISCARDURB, false, "USBDEVFS_DISCARDURB", "cancel a queued USB transfer" },
    { USBDEVFS_REAPURB, false, "USBDEVFS_REAPURB", "collect a finished USB transfer" },
    { USBDEVFS_REAPURBNDELAY, false, "USBDEVFS_REAPURBNDELAY", "collect a finished USB transfer" },
    { USBDEVFS_CLAIMINTERFACE, false, "USBDEVFS_CLAIMINTERFACE", "claim a USB interface" },
    { USBDEVFS_RELEASEINTERFACE, false, "USBDEVFS_RELEASEINTERFACE", "release a USB interface" },
    { USBDEVFS_GETDRIVER, false, "USBDEVFS_GETDRIVER", "ask which kernel driver has a USB interface" },
    { USBDEVFS_IOCTL, false, "USBDEVFS_IOCTL", "a command for a USB interface's driver (it can detach the driver)" },
    { USBDEVFS_RESET, false, "USBDEVFS_RESET", "reset the USB device" },
    { USBDEVFS_CLEAR_HALT, false, "USBDEVFS_CLEAR_HALT", "clear a stalled USB endpoint" },
    /* HID (/dev/hidraw*) */
    { HIDIOCGRDESCSIZE, false, "HIDIOCGRDESCSIZE", "read the HID report descriptor's size" },
    { HIDIOCGRDESC, false, "HIDIOCGRDESC", "read the HID report descriptor" },
    { HIDIOCGRAWINFO, false, "HIDIOCGRAWINFO", "read the HID device's ids" },
    { HIDIOCGRAWNAME(0), true, "HIDIOCGRAWNAME", "read the HID device's name" },
    { HIDIOCGRAWPHYS(0), true, "HIDIOCGRAWPHYS", "read where the HID device is plugged in" },
    { HIDIOCSFEATURE(0), true, "HIDIOCSFEATURE", "send a HID feature report" },
    { HIDIOCGFEATURE(0), true, "HIDIOCGFEATURE", "read a HID feature report" },
    /* I2C (/dev/i2c-*) */
    { I2C_SLAVE, false, "I2C_SLAVE", "choose the I2C address to talk to" },
    { I2C_SLAVE_FORCE, false, "I2C_SLAVE_FORCE", "choose an I2C address even if a kernel driver uses it" },
    { I2C_RDWR, false, "I2C_RDWR", "I2C transfers" },
    { I2C_SMBUS, false, "I2C_SMBUS", "an SMBus transfer" },
    { I2C_FUNCS, false, "I2C_FUNCS", "ask what the I2C adapter can do" },
    /* SPI (/dev/spidev*) */
    { SPI_IOC_MESSAGE(1), true, "SPI_IOC_MESSAGE", "SPI transfers" },
    { SPI_IOC_RD_MODE, false, "SPI_IOC_RD_MODE", "read the SPI mode" },
    { SPI_IOC_WR_MODE, false, "SPI_IOC_WR_MODE", "change the SPI mode" },
    { SPI_IOC_RD_MAX_SPEED_HZ, false, "SPI_IOC_RD_MAX_SPEED_HZ", "read the SPI speed" },
    { SPI_IOC_WR_MAX_SPEED_HZ, false, "SPI_IOC_WR_MAX_SPEED_HZ", "change the SPI speed" },
    { SPI_IOC_WR_BITS_PER_WORD, false, "SPI_IOC_WR_BITS_PER_WORD", "change the SPI word size" },
    /* GPIO (/dev/gpiochip*) */
    { GPIO_GET_CHIPINFO_IOCTL, false, "GPIO_GET_CHIPINFO_IOCTL", "read the GPIO chip's details" },
    { GPIO_GET_LINEINFO_IOCTL, false, "GPIO_GET_LINEINFO_IOCTL", "read a GPIO line's details" },
    { GPIO_V2_GET_LINEINFO_IOCTL, false, "GPIO_V2_GET_LINEINFO_IOCTL", "read a GPIO line's details" },
    { GPIO_GET_LINEHANDLE_IOCTL, false, "GPIO_GET_LINEHANDLE_IOCTL", "take GPIO lines" },
    { GPIO_GET_LINEEVENT_IOCTL, false, "GPIO_GET_LINEEVENT_IOCTL", "watch a GPIO line" },
    { GPIO_V2_GET_LINE_IOCTL, false, "GPIO_V2_GET_LINE_IOCTL", "take GPIO lines" },
    { GPIOHANDLE_GET_LINE_VALUES_IOCTL, false, "GPIOHANDLE_GET_LINE_VALUES_IOCTL", "read GPIO line values" },
    { GPIOHANDLE_SET_LINE_VALUES_IOCTL, false, "GPIOHANDLE_SET_LINE_VALUES_IOCTL", "set GPIO line values" },
    { GPIO_V2_LINE_GET_VALUES_IOCTL, false, "GPIO_V2_LINE_GET_VALUES_IOCTL", "read GPIO line values" },
    { GPIO_V2_LINE_SET_VALUES_IOCTL, false, "GPIO_V2_LINE_SET_VALUES_IOCTL", "set GPIO line values" },
    { GPIO_V2_LINE_SET_CONFIG_IOCTL, false, "GPIO_V2_LINE_SET_CONFIG_IOCTL", "change GPIO lines' settings" },
};

/* "TCSETS (change the terminal or serial settings)", or the parts of an unknown number. */
static const IoctlName *describe_ioctl(unsigned request, char *out, size_t size) {
    for (size_t i = 0; i < sizeof(IOCTL_NAMES) / sizeof(IOCTL_NAMES[0]); i++) {
        const IoctlName *known = &IOCTL_NAMES[i];
        unsigned mask = known->any_size ? ~(unsigned)IOCTL_SIZE_MASK : ~0u;
        if ((request & mask) == (known->request & mask)) { snprintf(out, size, "%s (%s)", known->name, known->meaning); return known; }
    }
    unsigned direction = _IOC_DIR(request), type = _IOC_TYPE(request), size_bytes = _IOC_SIZE(request);
    const char *flow = direction == _IOC_NONE ? "no data" : direction == _IOC_READ ? "the device fills in" :
                       direction == _IOC_WRITE ? "it sends" : "it sends and the device fills in";
    if (type >= 0x20 && type < 0x7f) snprintf(out, size, "0x%x (type '%c', number %u, %s %u bytes)", request, type, _IOC_NR(request), flow, size_bytes);
    else snprintf(out, size, "0x%x (type 0x%02x, number %u, %s %u bytes)", request, type, _IOC_NR(request), flow, size_bytes);
    return NULL;
}

/* ---------- --ask ---------- */

#define MAX_ANSWERS 128
static char   g_always[MAX_ANSWERS][300], g_never[MAX_ANSWERS][300];
static size_t g_always_count, g_never_count;
static bool   g_no_more_answers;    /* its input ended: every later question is a no */
static bool   g_stopped_by_you;
static double g_paused;             /* seconds spent waiting for answers: the time limit doesn't count them */
static int    g_output_fd = -1, g_error_fd = -1;

static bool relay(int from, FILE *to);

/* Shows what the code printed so far, so the question comes after it. */
static void show_waiting_output(void) {
    for (int round = 0; round < 64; round++) {
        struct pollfd watch[2] = { { g_output_fd, POLLIN, 0 }, { g_error_fd, POLLIN, 0 } };
        if (poll(watch, 2, 0) <= 0) return;
        bool any = false;
        if (g_output_fd >= 0 && (watch[0].revents & POLLIN)) any |= relay(g_output_fd, stdout);
        if (g_error_fd >= 0 && (watch[1].revents & POLLIN)) any |= relay(g_error_fd, stderr);
        if (!any) return;
    }
}

/* Reads your y or n for --ask. */
static char read_answer(void) {
    char line[64];
    size_t length = 0;
    for (;;) {
        char byte;
        ssize_t count = read(0, &byte, 1);
        if (count <= 0) { if (length == 0) return 0; break; }
        if (byte == '\n') break;
        if (length + 1 < sizeof(line)) line[length++] = byte;
    }
    line[length] = '\0';
    for (size_t i = 0; i < length; i++) if (line[i] != ' ' && line[i] != '\t') return (char)(line[i] | 0x20);
    return '\n';
}

/* With --ask: asks you about one call the sandbox would allow. Returns 0 (go on) or the error
 * to refuse it with. key: what "always" and "never" remember (the kind of call and its target). */
static int ask_first(const char *key, const char *question) {
    if (!g_plan.policy->ask) return 0;
    for (size_t i = 0; i < g_always_count; i++) if (strcmp(g_always[i], key) == 0) return 0;
    for (size_t i = 0; i < g_never_count; i++) if (strcmp(g_never[i], key) == 0) return EACCES;
    if (g_no_more_answers) return EACCES;
    show_waiting_output();
    double asked = seconds_now();
    bool terminal = isatty(0);
    for (;;) {
        fprintf(stderr, "\n%s: the code wants to %s\n  allow it? [y]es, [n]o, [a]lways, ne[v]er, [s]top the code: ", program_name, question);
        fflush(stderr);
        char answer = read_answer();
        if (!terminal) fprintf(stderr, "%c\n", answer ? answer : '-');
        if (answer == 0) { fprintf(stderr, "  (no more answers: no, to this and everything after)\n"); g_no_more_answers = true; answer = 'n'; }
        int result = -1;
        if (answer == 'y') result = 0;
        else if (answer == 'n') result = EACCES;
        else if (answer == 'a') { if (g_always_count < MAX_ANSWERS) snprintf(g_always[g_always_count++], sizeof(g_always[0]), "%s", key); result = 0; }
        else if (answer == 'v') { if (g_never_count < MAX_ANSWERS) snprintf(g_never[g_never_count++], sizeof(g_never[0]), "%s", key); result = EACCES; }
        else if (answer == 's') { g_stopped_by_you = true; kill(g_plan.child, SIGKILL); result = EPERM; }
        if (result >= 0) { g_paused += seconds_now() - asked; return result; }
    }
}

/* What you decided, for the report. */
static const char *answer_note(int refusal) {
    return refusal == 0 ? "" : g_stopped_by_you ? "  (you stopped the code)" : "  (you said no)";
}

/* Is it in the folder that was made for this run? */
static bool inside_scratch(const char *path) {
    size_t length = strlen(g_plan.scratch);
    return strncmp(path, g_plan.scratch, length) == 0 && (path[length] == '\0' || path[length] == '/');
}

/* A read, write or memory map: logged (and asked about) when it's a device. */
/* const __u64 *args: the six registers with the arguments of the call, as the kernel gives them. __u64 is its own name for 64 bits: an
 * unsigned long long, where uint64_t is an unsigned long. They're the same size, but C takes a pointer to one for a mistake where the other
 * is wanted. */
static int decide_device_io(pid_t pid, const char *name, const __u64 *args) {
    int fd = (int)args[0], second_fd = -1;
    bool writes = false, vector = false;
    uint64_t buffer = 0, count = 0;
    if (strcmp(name, "write") == 0 || strcmp(name, "pwrite64") == 0) { writes = true; buffer = args[1]; count = args[2]; }
    else if (strcmp(name, "read") == 0 || strcmp(name, "pread64") == 0) { count = args[2]; }
    else if (strncmp(name, "writev", 6) == 0 || strncmp(name, "pwritev", 7) == 0) { writes = true; vector = true; }
    else if (strncmp(name, "readv", 5) == 0 || strncmp(name, "preadv", 6) == 0) { vector = true; }
    else if (strcmp(name, "sendfile") == 0) { second_fd = (int)args[1]; count = args[3]; writes = true; }   /* out, in */
    else if (strcmp(name, "splice") == 0 || strcmp(name, "copy_file_range") == 0) { second_fd = fd; fd = (int)args[2]; count = args[4]; writes = true; }
    else if (strcmp(name, "mmap") == 0) { fd = (int)args[4]; if (fd < 0) return 0; }

    char device[PATH_MAX], text[PATH_MAX + 128], key[PATH_MAX + 32], bytes[80] = "";
    bool is_device = child_device(pid, fd, device, sizeof(device));
    if (!is_device && second_fd >= 0 && child_device(pid, second_fd, device, sizeof(device))) { is_device = true; writes = false; }
    if (!is_device) {
        if (g_plan.policy->trace_all) record(GROUP_OTHER, false, "%s", name);
        return 0;
    }
    if (vector) {
        struct iovec pieces[16];
        int piece_count = (int)args[2] < 16 ? (int)args[2] : 16;
        if (piece_count > 0 && read_child(pid, args[1], pieces, sizeof(pieces[0]) * (size_t)piece_count)) {
            for (int i = 0; i < piece_count; i++) {
                if (buffer == 0 && pieces[i].iov_len) buffer = (uint64_t)(uintptr_t)pieces[i].iov_base;
                count += pieces[i].iov_len;
            }
        }
    }
    DeviceTotal *total = device_total(device);
    if (strcmp(name, "mmap") == 0) {
        bool shared_write = (args[2] & PROT_WRITE) && (args[3] & MAP_SHARED);
        snprintf(text, sizeof(text), "map %llu bytes of %s into its memory%s", (unsigned long long)args[1], device,
                 shared_write ? " (writable: writes reach the device)" : "");
        snprintf(key, sizeof(key), "map %s", device);
        if (total) total->maps++;
    } else if (writes) {
        if (buffer) first_bytes(pid, buffer, count, bytes, sizeof(bytes));
        snprintf(text, sizeof(text), "write %llu bytes to %s%s", (unsigned long long)count, device, bytes);
        snprintf(key, sizeof(key), "write to %s", device);
        if (total) { total->writes++; total->write_bytes += count; }
    } else {
        snprintf(text, sizeof(text), "read up to %llu bytes from %s", (unsigned long long)count, device);
        snprintf(key, sizeof(key), "read from %s", device);
        if (total) { total->reads++; total->read_bytes += count; }
    }
    int refusal = ask_first(key, text);
    record(GROUP_DEVICES, refusal != 0, "%s%s", text, answer_note(refusal));
    return refusal;
}

/* Returns 0 to let the call go on to the kernel, or the error to refuse it with. */
/* The casts of args to int and unsigned do what the kernel does: for a file, a process, a family or an ioctl it only looks at the lower 32
 * bits of the register. So must this: with something in the upper half, a forbidden ioctl would otherwise not be recognized, and the kernel
 * would do it. (long)(int) also brings the sign back: kill's -1 can come as 0xffffffff. */
static int decide(pid_t pid, long number, const __u64 *args) {
    const SandboxPolicy *policy = g_plan.policy;
    const char *name = system_call_name(number);
    if (!name) name = "unknown";
    char path[PATH_MAX], where[PATH_MAX], second[PATH_MAX], second_where[PATH_MAX];

    if (IN_LIST(name, BLOCKED)) { record(GROUP_BLOCKED, true, "%s", name); return EPERM; }

    if (strcmp(name, "open") == 0 || strcmp(name, "openat") == 0 || strcmp(name, "openat2") == 0 || strcmp(name, "creat") == 0) {
        bool at = name[4] == 'a';
        int directory = at ? (int)args[0] : AT_FDCWD;
        /* 64 bits, because openat2 has that many flags. For the others only the lower 32 count, and what's asked for below is in those. */
        uint64_t flags = strcmp(name, "creat") == 0 ? (O_WRONLY | O_CREAT | O_TRUNC) : at ? args[2] : args[1];
        if (strcmp(name, "openat2") == 0) {
            struct open_how how;
            flags = read_child(pid, args[2], &how, sizeof(how)) ? how.flags : 0;
        }
        if (!read_child_string(pid, at ? args[1] : args[0], path, sizeof(path))) {
            record(GROUP_FILES, true, "%s (a path it couldn't show)  (refused)", name);
            return EFAULT;
        }
        bool clear = resolve_child_path(pid, directory, path, true, where, sizeof(where));
        if (g_plan.mode == MODE_EDIT && strcmp(where, g_plan.code_path) == 0) g_plan.code_opened = true;
        int access = (int)(flags & O_ACCMODE);
        bool writes = !(flags & O_PATH) && (access != O_RDONLY || (flags & (O_CREAT | O_TRUNC)));
        bool allowed = clear && may_touch(where, writes);
        const char *how = access == O_RDONLY ? "read" : access == O_WRONLY ? "write" : "read and write";
        if (allowed && !writes && is_system_file(where)) { record(GROUP_SYSTEM_FILES, false, "%s", where); return 0; }
        if (!allowed && is_quiet_refusal(where)) { record(GROUP_SYSTEM_FILES, false, "%s  (refused, quietly: the system's own start)", where); return EACCES; }
        bool device = strncmp(where, "/dev/", 5) == 0 || strncmp(where, "/sys/", 5) == 0;
        char text[PATH_MAX + 64];
        snprintf(text, sizeof(text), "open %s%s: %s", how, (flags & O_CREAT) ? " (create)" : "", where);
        int refusal = allowed && !inside_scratch(where) ? ask_first(text, text) : 0;
        record(device ? GROUP_DEVICES : GROUP_FILES, !allowed || refusal, "%s%s%s", text, refusal_note(allowed), answer_note(refusal));
        if (!allowed) return EACCES;   /* Landlock would refuse it too, where there is Landlock */
        if (refusal) return refusal;
        if (writes && disk_check(seconds_now())) return ENOSPC;
        return 0;
    }

    for (size_t i = 0; i < sizeof(PATH_CALLS) / sizeof(PATH_CALLS[0]); i++) {
        const PathCall *call = &PATH_CALLS[i];
        if (strcmp(call->name, name) != 0) continue;
        if (args[call->path] == 0) path[0] = '\0';   /* utimensat(fd, NULL, ...): the descriptor itself */
        else if (!read_child_string(pid, args[call->path], path, sizeof(path))) {
            record(GROUP_FILES, true, "%s (a path it couldn't show)  (refused)", name);
            return EFAULT;
        }
        bool allowed = resolve_child_path(pid, call->directory < 0 ? AT_FDCWD : (int)args[call->directory], path, call->follow, where, sizeof(where));
        allowed = allowed && may_touch(where, !call->reads);
        if (call->second_path >= 0) {
            if (!read_child_string(pid, args[call->second_path], second, sizeof(second))) {
                record(GROUP_FILES, true, "%s (a path it couldn't show)  (refused)", name);
                return EFAULT;
            }
            bool second_clear = resolve_child_path(pid, call->second_directory < 0 ? AT_FDCWD : (int)args[call->second_directory], second, false, second_where, sizeof(second_where));
            allowed = allowed && second_clear && may_touch(second_where, true);
            char text[PATH_MAX * 2 + 64];
            snprintf(text, sizeof(text), "%s %s to %s", call->verb, where, second_where);
            int refusal = allowed && !(inside_scratch(where) && inside_scratch(second_where)) ? ask_first(text, text) : 0;
            record(GROUP_FILES, !allowed || refusal, "%s%s%s", text, refusal_note(allowed), answer_note(refusal));
            return allowed ? refusal : EACCES;
        }
        char text[PATH_MAX + 64];
        snprintf(text, sizeof(text), "%s %s", call->verb, where);
        int refusal = allowed && !inside_scratch(where) ? ask_first(text, text) : 0;
        record(GROUP_FILES, !allowed || refusal, "%s%s%s", text, refusal_note(allowed), answer_note(refusal));
        return allowed ? refusal : EACCES;
    }

    for (size_t i = 0; i < sizeof(DESCRIPTOR_CALLS) / sizeof(DESCRIPTOR_CALLS[0]); i++) {
        if (strcmp(DESCRIPTOR_CALLS[i].name, name) != 0) continue;
        if (!child_descriptor_path(pid, (int)args[0], where, sizeof(where))) {
            if (policy->trace_all) record(GROUP_OTHER, false, "%s", name);
            return 0;   /* a pipe or a socket */
        }
        bool allowed = may_touch(where, true);
        char text[PATH_MAX + 64];
        snprintf(text, sizeof(text), "%s %s", DESCRIPTOR_CALLS[i].verb, where);
        int refusal = allowed && !inside_scratch(where) ? ask_first(text, text) : 0;
        record(GROUP_FILES, !allowed || refusal, "%s%s%s", text, refusal_note(allowed), answer_note(refusal));
        return allowed ? refusal : EACCES;
    }

    if (IN_LIST(name, IPC_CALLS)) {   /* watched only without its own IPC namespace */
        record(GROUP_BLOCKED, true, "%s  (System V or POSIX IPC, shared with your other programs: refused)", name);
        return EPERM;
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
        if (g_plan.mode == MODE_EDIT && !g_plan.code_opened) {   /* Android's log */
            record(GROUP_SYSTEM_FILES, false, "open a socket: %s  (refused, quietly: the system's own start)", family_name(family));
            return EACCES;
        }
        if (!policy->network) {
            record(GROUP_NETWORK, true, "open a socket: %s  (no network: refused)", family_name(family));
            return EACCES;
        }
#if defined(__ANDROID__)
        /* for looking up names; connect lets it go nowhere else. Only this type: it can't send without connecting */
        if (family == AF_UNIX && ((int)args[1] & ~(SOCK_CLOEXEC | SOCK_NONBLOCK)) == SOCK_STREAM) {
            record(GROUP_NETWORK, false, "open a socket: %s, for looking up names", family_name(family));
            return 0;
        }
#endif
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
        if (policy->network && name[0] == 'c') {
            LocalSocket local = local_socket(pid, args[1], args[2]);
            if (local == LOCAL_QUIET) return EACCES;
            if (local == LOCAL_NAMES) {
                const char *what = "look up a name on the network, through Android";
                int refusal = ask_first(what, what);
                record(GROUP_NETWORK, refusal, "%s%s", what, answer_note(refusal));
                return refusal;
            }
        }
        char address[200];
        int family = describe_address(pid, sends ? args[4] : args[1], sends ? args[5] : args[2], address, sizeof(address));
        const char *verb = name[0] == 'c' ? "connect to" : name[0] == 'b' ? "listen on" : "send to";
        bool internet = family == AF_INET || family == AF_INET6;
        bool allowed = policy->network && internet;
        char text[300];
        snprintf(text, sizeof(text), "%s %s", verb, address);
        int refusal = allowed ? ask_first(text, text) : 0;
        record(GROUP_NETWORK, !allowed || refusal, "%s%s%s", text,
               allowed ? "" : !policy->network ? "  (no network: refused)" : "  (--network allows IPv4 and IPv6 only: refused)", answer_note(refusal));
        return allowed ? refusal : EACCES;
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
        unsigned request = (unsigned)args[1];
        char meaning[200], device[PATH_MAX], text[PATH_MAX + 256];
        describe_ioctl(request, meaning, sizeof(meaning));
        if (request == TIOCSTI || request == TIOCLINUX || request == TIOCCONS) {
            record(GROUP_DEVICES, true, "ioctl %s  (it could type into, or take over, a terminal: always refused)", meaning);
            return EPERM;
        }
        if (child_device(pid, (int)args[0], device, sizeof(device))) {
            DeviceTotal *total = device_total(device);
            if (total) total->ioctls++;
            snprintf(text, sizeof(text), "ioctl %s on %s", meaning, device);
            char key[PATH_MAX + 32];
            snprintf(key, sizeof(key), "ioctl 0x%x %s", request, device);
            int refusal = ask_first(key, text);
            record(GROUP_DEVICES, refusal != 0, "%s%s", text, answer_note(refusal));
            return refusal;
        }
        /* chattr on a file it may only read (FS_IOC_SETFLAGS, FS_IOC_FSSETXATTR, FS_IOC_SETVERSION) */
        if (request == _IOC(_IOC_WRITE, 'f', 2, sizeof(long)) || request == _IOC(_IOC_WRITE, 'X', 32, 28) ||
            request == _IOC(_IOC_WRITE, 'v', 2, sizeof(long))) {
            char target[PATH_MAX];
            if (child_descriptor_path(pid, (int)args[0], target, sizeof(target)) && !may_touch(target, true)) {
                record(GROUP_FILES, true, "change the attributes of %s  (outside what it may touch: refused)", target);
                return EACCES;
            }
        }
        if (policy->trace_all) record(GROUP_OTHER, false, "ioctl %s", meaning);
        return 0;
    }

    if (IN_LIST(name, DEVICE_IO_CALLS)) return decide_device_io(pid, name, args);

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

/* Passes on what the code prints, with control bytes made visible: they could change what the terminal shows. */
static bool relay(int from, FILE *to) {
    /* Bytes and not char: "byte >= 0x20" would be false for 0xe9 with a sign, and \\x%02x would show it as ffffffe9. */
    uint8_t buffer[4096];
    ssize_t count = read(from, buffer, sizeof(buffer));
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) return true;   /* already shown (--ask shows waiting output early) */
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

/* One file that the code left behind. */
static void list_entry(const char *relative, const struct stat *information) {
    if (g_scratch_count < 20) {
        if (S_ISDIR(information->st_mode)) snprintf(g_scratch_listing[g_scratch_count++], sizeof(g_scratch_listing[0]), "%s/", relative);
        else snprintf(g_scratch_listing[g_scratch_count++], sizeof(g_scratch_listing[0]), "%s (%lld bytes)", relative, (long long)information->st_size);
    } else {
        g_scratch_more++;
    }
}

/* For cleaning up the scratch folder. */
static int remove_entry(const char *path, const struct stat *information, int type, struct FTW *where) {
    (void)information; (void)type; (void)where;
    remove(path);
    return 0;
}

/* ---------- The supervisor ---------- */


/* Keeps an allowed path without links in it, so that it can be compared. */
static void add_real_rule(char rules[][PATH_MAX], size_t *count, const char *path) {
    if (*count >= MAX_RULES) return;
    char real[PATH_MAX];
    snprintf(rules[(*count)++], PATH_MAX, "%s", realpath(path, real) ? real : path);
}

/* The parent's loop: Linux stops the child before each call that matters, this decides, and lets it go on or not. It ends when the child does,
 * or when its time is up. */
static int supervise(void) {
    const SandboxPolicy *policy = g_plan.policy;

    /* 1. What may be read and written: what every program needs, then what you allowed. */
    for (size_t i = 0; g_plan.mode == MODE_EDIT && i < sizeof(SYSTEM_READ_PATHS) / sizeof(SYSTEM_READ_PATHS[0]); i++) {
        add_real_rule(g_plan.read_rules, &g_plan.read_rule_count, SYSTEM_READ_PATHS[i]);
    }
    for (size_t i = 0; g_plan.mode == MODE_EDIT && policy->network && i < NETWORK_READ_COUNT; i++) {
        add_real_rule(g_plan.read_rules, &g_plan.read_rule_count, NETWORK_READ_PATHS[i]);
    }
    if (g_plan.mode == MODE_EDIT) {
        add_real_rule(g_plan.read_rules, &g_plan.read_rule_count, g_plan.edit_lang);
        add_real_rule(g_plan.read_rules, &g_plan.read_rule_count, g_plan.code_path);
    }
    for (size_t i = 0; i < policy->read_count; i++) add_real_rule(g_plan.read_rules, &g_plan.read_rule_count, policy->read_paths[i]);
    for (size_t i = 0; i < policy->write_count; i++) add_real_rule(g_plan.write_rules, &g_plan.write_rule_count, policy->write_paths[i]);
    add_real_rule(g_plan.write_rules, &g_plan.write_rule_count, g_plan.scratch);
    for (size_t i = 0; i < policy->read_count; i++) if (is_device_path(g_plan.read_rules[g_plan.read_rule_count - policy->read_count + i])) g_plan.watch_device_io = true;
    for (size_t i = 0; i < policy->write_count; i++) if (is_device_path(g_plan.write_rules[i])) g_plan.watch_device_io = true;

    /* 2. One page of memory that both sides see, two pipes for what the code prints, and then the child. */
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
    fcntl(output[0], F_SETFL, O_NONBLOCK);   /* a look that finds nothing must never wait: the child may be waiting on us */
    fcntl(errors[0], F_SETFL, O_NONBLOCK);

    /* 3. Wait until the child has locked itself in, or says why it couldn't. "stage" is how the two tell each other. */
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

    /* 4. The listener is where Linux reports each call that the child wants to make. The child made it, so it has to be fetched from there. */
    int pidfd = (int)syscall(SYS_pidfd_open, child, 0);
    int listener = pidfd < 0 ? -1 : (int)syscall(SYS_pidfd_getfd, pidfd, g_shared->listener, 0);
    if (listener < 0) {
        fprintf(stderr, "%s: couldn't take the seccomp listener: %s\n", program_name, strerror(errno));
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
        return 3;
    }
    close(pidfd);
    /* The scratch folder as the child sees it: its own tmpfs lives in its mount namespace. Holding
     * this keeps the tmpfs readable after the child is gone, for the report. */
    char view[PATH_MAX + 64];
    if (g_shared->namespaces & NAMESPACE_MEMORY_SCRATCH) snprintf(view, sizeof(view), "/proc/%d/root%s", child, g_plan.scratch);
    else snprintf(view, sizeof(view), "%s", g_plan.scratch);
    g_plan.scratch_fd = open(view, O_PATH | O_DIRECTORY | O_CLOEXEC);
    __atomic_store_n(&g_shared->stage, 2, __ATOMIC_RELEASE);

    struct seccomp_notif_sizes sizes;
    if (syscall(SYS_seccomp, SECCOMP_GET_NOTIF_SIZES, 0, &sizes) < 0) { system_error("seccomp sizes"); kill(child, SIGKILL); return 3; }
    /* Not two variables but memory whose size the kernel tells: a newer Linux can have longer structs than the ones this was compiled with,
     * and writes all of its own. At least sizeof, for the case that the kernel's are the shorter ones. */
    struct seccomp_notif *notice = calloc(1, sizes.seccomp_notif > sizeof(struct seccomp_notif) ? sizes.seccomp_notif : sizeof(struct seccomp_notif));
    struct seccomp_notif_resp *response = calloc(1, sizes.seccomp_notif_resp > sizeof(struct seccomp_notif_resp) ? sizes.seccomp_notif_resp : sizeof(struct seccomp_notif_resp));
    if (!notice || !response) { fprintf(stderr, "%s: out of memory\n", program_name); kill(child, SIGKILL); return 3; }

    double deadline = started + policy->time_limit;
    bool timed_out = false, child_gone = false;
    double gone_at = 0;
    double next_measure = started;
    int output_fd = output[0], error_fd = errors[0];
    /* 5. The loop: until the child is gone and all its output has been read. Each round waits a moment for one of three things: a question,
     * some output, or some errors. Then it looks at the time and the disk. */
    while (listener >= 0 || output_fd >= 0 || error_fd >= 0) {
        g_output_fd = output_fd;
        g_error_fd = error_fd;
        /* Has the child ended? Asked directly (WNOWAIT keeps it for wait4 below): on some kernels
         * (Android's 5.15) the listener only says "nobody left" once the child is collected. */
        if (!child_gone) {
            siginfo_t ended;
            memset(&ended, 0, sizeof(ended));
            if (waitid(P_PID, (id_t)child, &ended, WEXITED | WNOHANG | WNOWAIT) == 0 && ended.si_pid == child) {
                child_gone = true;
                gone_at = seconds_now();
            }
        }
        if (child_gone) {
            if (listener >= 0) { close(listener); listener = -1; }   /* nothing can ask anymore */
            if (seconds_now() - gone_at > 2.0) {   /* its output is all read by now */
                if (output_fd >= 0) { close(output_fd); output_fd = -1; }
                if (error_fd >= 0) { close(error_fd); error_fd = -1; }
                break;
            }
            if (output_fd < 0 && error_fd < 0) break;
        }
        struct pollfd watch[3];
        int watch_count = 0, listener_slot = -1, output_slot = -1, error_slot = -1;
        if (listener >= 0)  { listener_slot = watch_count; watch[watch_count++] = (struct pollfd){ listener, POLLIN, 0 }; }
        if (output_fd >= 0) { output_slot = watch_count;   watch[watch_count++] = (struct pollfd){ output_fd, POLLIN, 0 }; }
        if (error_fd >= 0)  { error_slot = watch_count;    watch[watch_count++] = (struct pollfd){ error_fd, POLLIN, 0 }; }
        double now = seconds_now(), left = deadline + g_paused - now;
        bool stopped = timed_out || g_disk_full || g_stopped_by_you;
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

    /* 6. It's over. How did it end, and what did it use? */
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
    else printf("ran:      %zu bytes of %s machine code from %s (offset 0x%lx)\n", g_plan.code_length, SANDBOX_MACHINE, g_plan.code_path, g_plan.code_offset);

    bool failed = false;
    printf("result:   ");
    /* How it ended. The reasons that melbox itself had come first, because then the code didn't end by itself. */
    if (g_stopped_by_you) {
        printf("stopped: you stopped it (--ask)\n");
        failed = true;
    } else if (timed_out) {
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
#if defined(__ANDROID__)
        const char *bad_call = " (a system call Android's own app filter refuses, or one for another machine)";
#else
        const char *bad_call = " (a system call for another machine)";
#endif
        printf("killed by %s%s\n", signal_number == SIGSYS ? "SIGSYS" : strsignal(signal_number),
               signal_number == SIGXCPU ? " (the CPU time limit)" : signal_number == SIGSYS ? bad_call : "");
        failed = true;
    }
    printf("time:     %.3f s, peak memory %.1f MB\n", elapsed, (double)usage.ru_maxrss / 1024.0);
    /* Which fences were really there. An older Linux, or Android, doesn't have all of them. */
    int namespaces = g_shared->namespaces;
    if (g_shared->landlock_version > 0) printf("fences:   Landlock %d, seccomp", g_shared->landlock_version);
    else printf("fences:   seccomp (no Landlock on this kernel: the supervisor checks every path itself)");
    if (namespaces & NAMESPACE_USER) {
        printf(", namespaces (user%s, IPC, UTS%s)", namespaces & NAMESPACE_NETWORK ? ", network" : "",
               namespaces & NAMESPACE_MEMORY_SCRATCH ? ", mount: scratch folder in memory" : "");
        if (g_shared->namespace_error[0]) printf(" [%s]", g_shared->namespace_error);
        printf("\n");
    } else {
        printf(", no namespaces (%s)\n", g_shared->namespace_error[0] ? g_shared->namespace_error : "not tried");
    }

    /* What the code tried to do outside, by kind. The same thing done again and again is one line with a number. */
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
    if (g_device_count) {
        printf("\ndevice input and output (totals; how much the device really took or gave isn't seen):\n");
        for (size_t i = 0; i < g_device_count; i++) {
            const DeviceTotal *total = &g_devices[i];
            char line[400];
            size_t used = 0;
            #define ADD_PART(...) do { if (used < sizeof(line)) used += (size_t)snprintf(line + used, sizeof(line) - used, __VA_ARGS__); } while (0)
            if (total->writes) ADD_PART("%s%llu write%s (%llu bytes)", used ? ", " : "", (unsigned long long)total->writes, total->writes == 1 ? "" : "s", (unsigned long long)total->write_bytes);
            if (total->reads)  ADD_PART("%s%llu read%s (asked for up to %llu bytes)", used ? ", " : "", (unsigned long long)total->reads, total->reads == 1 ? "" : "s", (unsigned long long)total->read_bytes);
            if (total->ioctls) ADD_PART("%s%llu ioctl%s", used ? ", " : "", (unsigned long long)total->ioctls, total->ioctls == 1 ? "" : "s");
            if (total->maps)   ADD_PART("%s%llu memory map%s", used ? ", " : "", (unsigned long long)total->maps, total->maps == 1 ? "" : "s");
            #undef ADD_PART
            printf("  %s: %s\n", total->name, used ? line : "opened only");
        }
    }

    /* What it left behind in its scratch folder, which is then removed, unless you want to keep it. */
    if (g_plan.scratch_fd >= 0) walk_folder(g_plan.scratch_fd, "", 0, list_entry);
    if (g_scratch_count) {
        printf("\nscratch folder %s:\n", g_plan.scratch);
        for (size_t i = 0; i < g_scratch_count; i++) printf("  %s\n", g_scratch_listing[i]);
        if (g_scratch_more) printf("  ... and %zu more\n", g_scratch_more);
    }
    if (g_plan.scratch_fd >= 0) close(g_plan.scratch_fd);   /* an in-memory scratch folder goes with it */
    g_plan.scratch_fd = -1;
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

/* Makes an empty folder, the only place where the code may write. */
static bool make_scratch(void) {
    const char *folder = getenv("TMPDIR");   /* Termux has no /tmp */
    if (!folder || folder[0] != '/') folder = "/tmp";
    char real[PATH_MAX];
    if (!realpath(folder, real)) { system_error(folder); return false; }
    if (strlen(real) > sizeof(g_plan.scratch) - 32) { fprintf(stderr, "%s: %s: path too long\n", program_name, real); return false; }
    snprintf(g_plan.scratch, sizeof(g_plan.scratch), "%.4000s/edit_sandbox.XXXXXX", real);
    if (!mkdtemp(g_plan.scratch)) { system_error("mkdtemp"); return false; }
    g_plan.scratch_fd = -1;
    return true;
}

/* Says before the run what will be allowed. */
static void print_plan(const char *what) {
    const SandboxPolicy *policy = g_plan.policy;
    fprintf(stderr, "%s: running %s\n", program_name, what);
    fprintf(stderr, "  may read:  %s", g_plan.mode == MODE_EDIT ? (policy->network ? "the code, edit_lang, system libraries, the settings of the network" : "the code, edit_lang, system libraries") : "nothing");
    for (size_t i = 0; i < policy->read_count; i++) fprintf(stderr, ", %s", policy->read_paths[i]);
    fprintf(stderr, "\n  may write: its scratch folder");
    for (size_t i = 0; i < policy->write_count; i++) fprintf(stderr, ", %s", policy->write_paths[i]);
    fprintf(stderr, "\n  network: %s; time: %d s; memory: %d MB; disk: %d MB%s%s\n\n", policy->network ? "IPv4 and IPv6" : "off",
            policy->time_limit, policy->memory_limit, policy->disk_limit, policy->trace_all ? "; tracing every system call" : "",
            policy->ask ? "; asking you before anything outside its scratch folder" : "");
}

/* melbox run FILE.edit */
int run_edit_file(const SandboxPolicy *policy, const char *edit_lang_path, const char *code_path, char **arguments, int argument_count) {
    memset(&g_plan, 0, sizeof(g_plan));
    g_plan.mode = MODE_EDIT;
    g_plan.policy = policy;
    if (!realpath(edit_lang_path, g_plan.edit_lang)) { fprintf(stderr, "%s: %s: %s\n", program_name, edit_lang_path, strerror(errno)); return 3; }
    if (!realpath(code_path, g_plan.code_path)) { fprintf(stderr, "%s: %s: %s\n", program_name, code_path, strerror(errno)); return 3; }
    g_plan.command = calloc((size_t)argument_count + 3, sizeof(char *));
    if (!g_plan.command) { system_error("calloc"); return 3; }
    g_plan.command[0] = "edit_lang";
    g_plan.command[1] = g_plan.code_path;
    for (int i = 0; i < argument_count; i++) g_plan.command[i + 2] = arguments[i];
    if (!make_scratch()) return 3;
    print_plan(g_plan.code_path);
    int result = supervise();
    if (result == 3) nftw(g_plan.scratch, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    free(g_plan.command);
    return result;
}

/* melbox bytes FILE: machine code without a program around it. */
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
    __builtin___clear_cache((char *)code, (char *)code + length);   /* ARM64: the instruction cache must see the new bytes */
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
