/* The engine: what's there while a program runs. It's the biggest file. Its parts, from top to bottom:
 *
 *   Errors and crashes       a crash in the program becomes a message with a line number, and Ctrl+C stops it
 *   Memory for the program   edit remembers every address it gives out, so it knows a text from a number, and free is safe
 *   Memory for machine code  "arenas": pieces of memory that can run, and are written through a second address
 *   Names                    functions ("cells"), top-level variables, @attributes, texts, and old versions
 *   Running                  rt_define_and_compile, rt_eval_expr, rt_run_program, rt_run_file
 *   Builtins                 rt_builtin_...: the functions of the language that need the engine. Others are in library.c,
 *                            decimals.c, forensics.c and so on
 *
 * How a function can be changed while it runs: a call never goes to a function's code. It goes to its "trampoline", 16 bytes that
 * only jump to the newest code. A new version is new code somewhere else, and one changed jump.
 *
 * Two rules for C code that a program calls:
 *   - rt_error doesn't come back (it jumps out, with longjmp). Free memory and close files first.
 *   - Memory that the program gets goes through rt_hand_out, or edit doesn't know what it is.
 *
 * edit never frees anything behind the program's back. That's on purpose: a program decides about its own memory.
 *
 * This file, runtime.c, is used by arm64.c, backend.c, build.c, builtins.c, codegen.c, complete.c, decimals.c, disassemble.c,
 * elf.c, forensics.c, functions.c, help.c, image.c, json.c, library.c, line_editor.c, main.c, outside.c, own_code.c, packages.c,
 * patterns.c, processes.c, prompt.c, table.c, trace.c and web.c. What they use is declared in edit.h. */
#include "own_code.h"
#include "backend.h"
#include "image.h"
#include "packages.h"
#include "edit.h"
#include "web.h"
#include "colors.h"
#include "builtins.h"

#include <ctype.h>
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <malloc.h>
#include <netdb.h>
#include <netinet/in.h>
#include <setjmp.h>
#include <signal.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#if defined(__ANDROID__)
/* Android's C library (bionic) only declares memfd_create from Android 11 (API 30), but
 * the kernel has had it since Android 8: ask the kernel directly. (Termux builds for API 24.) */
#include <linux/memfd.h>
#include <sys/syscall.h>
static int android_memfd_create(const char *name, unsigned int flags) { return (int)syscall(__NR_memfd_create, name, flags); }
#define memfd_create android_memfd_create
#endif

/* Android marks the memory it hands out: the highest byte of an address is 0xb4, which the processor ignores.
 * In edit a word is just its 64 bits, so such an address would be a huge number below 0. This asks Android
 * to stop that, for this program. (dlsym: Termux builds for an Android older than this function.) */
void rt_plain_addresses(void) {
#if defined(__ANDROID__) && defined(__aarch64__)
    enum { SET_HEAP_TAGGING_LEVEL = -204, NO_TAGGING = 0 };   /* bionic's malloc.h */
    int (*set_option)(int, int) = (int (*)(int, int))dlsym(RTLD_DEFAULT, "mallopt");
    if (!set_option) return;
    /* Android notes this in its log, or on the error output where a program can't reach the log, as in melbox:
     * that isn't for the user, so there's no error output for a moment */
    int errors = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
    if (errors >= 0) close(STDERR_FILENO);
    set_option(SET_HEAP_TAGGING_LEVEL, NO_TAGGING);
    if (errors >= 0) { dup2(errors, STDERR_FILENO); close(errors); }
#endif
}

/* No program has memory below 4096 or above 48 bits. An Android that refused still marks its addresses. */
bool rt_could_be_address(int64_t word) {
    uint64_t address = (uint64_t)word;
#if defined(__aarch64__)
    if (address >> 56 == 0xb4) address &= 0x00ffffffffffffffULL;
#endif
    return address >= 4096 && address >> 48 == 0;
}

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* ---------- Crash safety net ----------
 *
 * Why most of these are "volatile": the signal handler changes them, at any moment, and the compiler can't see that. Without the word it
 * may keep a value in a register, or leave out a write that nobody seems to read. sig_atomic_t is the type for which C promises that a
 * handler never finds it half written. For the addresses that promise is missing in C, but x86-64 and ARM64 write 64 bits in one go.
 *
 * Why so much here has a fixed size: a handler can't call malloc, because the crash may have come from the middle of malloc.
 *
 * The addresses are uintptr_t and not pointers: a crashed program can have any number there, and here they're compared and subtracted. */

static sigjmp_buf              g_edit_jump;
static volatile sig_atomic_t   g_in_native = 0;
static volatile int            g_crash_signal = 0;
static volatile uintptr_t      g_crash_rip = 0;
static volatile uintptr_t      g_crash_rsp = 0;
static volatile uintptr_t      g_crash_rbp = 0;
static volatile uintptr_t      g_crash_link = 0;   /* ARM64: x30, where the last call goes back to; 0 on x86-64 */
static volatile uintptr_t      g_crash_address = 0;   /* the address it was about */
#if defined(__aarch64__)
static volatile uintptr_t      g_crash_return = 0;    /* x30: where the last call would go back to */
#endif
static uintptr_t               g_entry_rsp = 0;
static char                    g_runtime_error[1024];   /* the message of an error, while longjmp takes it to whoever reports it */
static Runtime                *g_runtime = NULL;   /* where complain keeps its message for __debug__ */
static bool                    g_signals_installed = false;

/* The try blocks that are running, the innermost first. An error goes to the first one, or to g_edit_jump if there's none. */
typedef struct TryFrame {
    jmp_buf          jump;       /* for _setjmp. sigsetjmp, as used with g_edit_jump, asks Linux each time which signals are blocked */
    TopCode         *top;        /* what was running, to go back to: an error may jump out of load_file */
    SourceFile      *source;
    struct TryFrame *outer;
    size_t           trace_depth;
} TryFrame;
static TryFrame *g_try = NULL;
static char     *g_raised = NULL;   /* the text given to raise, while that error is on its way */

/* Forgets every try that's still open, for when an error left all of them behind. */
static void forget_tries(void) {
    while (g_try) {
        TryFrame *frame = g_try;
        g_try = frame->outer;
        free(frame);
    }
    free(g_raised);
    g_raised = NULL;
    trace_set_depth(0);
}
static uint8_t                 g_altstack_buffer[65536];   /* the stack of the signal handler, there before anything goes wrong */

/* A copy of the crashed stack, taken inside the signal handler. After siglongjmp the
 * error-reporting code reuses that stack memory, so the return addresses that say
 * "called from show/0" must be read from this copy, not from the live stack. */
static uint8_t                 g_crash_stack[65536];
static volatile uintptr_t      g_crash_stack_base = 0;     /* the address g_crash_stack[0] came from */
static volatile size_t         g_crash_stack_length = 0;

/* Ctrl+C. Machine code made by edit can be stopped at any instruction. C code (a builtin, the compiler)
 * can't: jumping out of the middle of malloc leaves its lists broken, and the next malloc ends the whole
 * program. So when Ctrl+C comes while C code runs, the C code goes on, but edit's code memory stops being
 * executable. The first edit instruction after that faults, and that's where the program is stopped.
 * If the C code hasn't come back a second later, another Ctrl+C jumps out of it anyway. */
#define CODE_RANGES 1024
/* The array has a fixed size, because the handler reads it. Its entries are volatile like the count: the compiler has to write an entry
 * before the count that includes it, or Ctrl+C could find an empty one. */
static volatile struct { uintptr_t start; size_t size; } g_code_ranges[CODE_RANGES];
static volatile sig_atomic_t   g_code_range_count = 0;
static volatile sig_atomic_t   g_stop_wanted = 0;
static struct timespec         g_stop_since;

static volatile sig_atomic_t   g_at_prompt = 0;
static volatile sig_atomic_t   g_prompt_interrupted = 0;
static void                  (*g_prompt_dying)(int signal_number) = NULL;   /* of prompt.c. signal() wants this type too */

/* Is this address in the machine code that edit made? If the processor stopped there, the error is in the edit program and not in edit itself. */
static bool in_code_memory(uintptr_t address) {
    for (int i = 0; i < g_code_range_count; i++) {
        if (address >= g_code_ranges[i].start && address - g_code_ranges[i].start < g_code_ranges[i].size) return true;
    }
    return false;
}

/* Switches running on or off for all the machine code that edit made. Ctrl+C uses it: the next instruction of a program that's in a loop then
 * fails, and that failure stops it wherever it is. */
static void set_code_runs(bool runs) {
    for (int i = 0; i < g_code_range_count; i++) {
        mprotect((void *)g_code_ranges[i].start, g_code_ranges[i].size, runs ? PROT_READ | PROT_EXEC : PROT_READ);
    }
}

/* Remembers a new piece of code memory. (Past CODE_RANGES pieces, 4 GB of code, Ctrl+C needs its second press.) */
static void add_code_range(const void *start, size_t size) {
    if (g_code_range_count == CODE_RANGES) return;
    g_code_ranges[g_code_range_count].start = (uintptr_t)start;
    g_code_ranges[g_code_range_count].size = size;
    g_code_range_count++;
    if (g_stop_wanted) set_code_runs(false);
}

/* No edit code is running any more: if Ctrl+C took away the right to run it, give it back. */
static void finish_stop(void) {
    if (!g_stop_wanted) return;
    g_stop_wanted = 0;
    set_code_runs(true);
    clearerr(stdout);   /* a write that Ctrl+C cut short isn't a broken stdout */
}

/* The prompt is open: Ctrl+C outside of edit code doesn't end edit_lang, and dying(signal) is called before
 * a crash of edit_lang itself does. */
void rt_open_prompt(void (*dying)(int signal_number)) {
    g_prompt_dying = dying;
    g_at_prompt = 1;
    signal(SIGABRT, dying);   /* the C library stops the program when its memory lists were overwritten */
}

/* Was Ctrl+C pressed while nothing ran? Asking forgets it. */
bool rt_take_interrupt(void) {
    bool interrupted = g_prompt_interrupted != 0;
    g_prompt_interrupted = 0;
    return interrupted;
}

/* "edit: ..." on stderr, for what goes wrong without stopping the program */
__attribute__((format(printf, 1, 2)))
/* Prints a problem that doesn't stop the program. */
static void complain(const char *format, ...) {
    char message[2048];
    va_list values;
    va_start(values, format);
    vsnprintf(message, sizeof(message), format, values);
    va_end(values);
    fprintf(stderr, "%sedit: %s%s\n", error_color(), message, error_color_end());
    if (g_runtime && strncmp(message, "warning", 7) != 0) rt_set_debug(g_runtime, message);
}

/* What a signal means, in words. Linux sends one when the processor can't go on, for example SIGSEGV for an address that isn't there. */
static const char *signal_reason(int signal_number) {
    switch (signal_number) {
        case SIGINT:  return "interrupted (Ctrl+C)";
        case SIGILL:  return "illegal instruction (the CPU hit bytes that are not an instruction)";
#if defined(__aarch64__)
        case SIGTRAP: return "breakpoint trap (brk)";
#else
        case SIGTRAP: return "breakpoint trap (int3 / 0xcc)";
#endif
        case SIGBUS:  return "bus error";
        case SIGFPE:  return "arithmetic fault (division by zero, or the smallest integer divided by -1)";
        case SIGSEGV: return "segmentation fault (a word was used as an address that is not readable or writable)";
        default:      return "fatal signal";
    }
}

/* Linux calls this in the middle of whatever was running. If edit code was, the crash becomes an ordinary error with a line number: it finds out
 * where it was, then jumps back to call_native_guarded or to a try. If it wasn't, the crash is one in edit itself, and the program ends as
 * usual. Little is allowed in here, because anything could have been going on (see man 7 signal-safety). */
static void edit_signal_handler(int signal_number, siginfo_t *info, void *context) {
    if (!g_in_native) {
        if (g_at_prompt && signal_number == SIGINT) { g_prompt_interrupted = 1; return; }
        if (g_at_prompt) g_prompt_dying(signal_number);
        signal(signal_number, SIG_DFL);
        raise(signal_number);
        return;
    }
    ucontext_t *user_context = (ucontext_t *)context;
#if defined(__aarch64__)
    uintptr_t running = (uintptr_t)user_context->uc_mcontext.pc;
#else
    uintptr_t running = (uintptr_t)user_context->uc_mcontext.gregs[REG_RIP];
#endif
    if (signal_number == SIGINT && !in_code_memory(running)) {
        int saved_errno = errno;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        errno = saved_errno;
        if (!g_stop_wanted) {
            g_stop_wanted = 1;
            g_stop_since = now;
            set_code_runs(false);
            errno = saved_errno;
            return;
        }
        long waited = (long)(now.tv_sec - g_stop_since.tv_sec) * 1000 + (now.tv_nsec - g_stop_since.tv_nsec) / 1000000;
        if (waited < 1000) return;
    } else if (g_stop_wanted && signal_number != SIGINT && (uintptr_t)info->si_addr == running && in_code_memory(running)) {
        signal_number = SIGINT;   /* the first edit instruction after the C code */
    }
    g_crash_signal = signal_number;
    g_crash_address = (uintptr_t)info->si_addr;
#if defined(__aarch64__)
    g_crash_rip = (uintptr_t)user_context->uc_mcontext.pc;        /* ARM64: pc, sp, and the frame pointer x29 */
    g_crash_rsp = (uintptr_t)user_context->uc_mcontext.sp;
    g_crash_rbp = (uintptr_t)user_context->uc_mcontext.regs[29];
    g_crash_link = (uintptr_t)user_context->uc_mcontext.regs[30];
    g_crash_return = (uintptr_t)user_context->uc_mcontext.regs[30];
#else
    g_crash_rip = (uintptr_t)user_context->uc_mcontext.gregs[REG_RIP];
    g_crash_rsp = (uintptr_t)user_context->uc_mcontext.gregs[REG_RSP];
    g_crash_rbp = (uintptr_t)user_context->uc_mcontext.gregs[REG_RBP];
#endif
    /* This handler runs on the alternate stack, so the crashed stack is still intact: copy it.
     * Not for a stack overflow (over 1 MB deep): rsp may point into the guard page there. */
    /* Down to a multiple of 8. The cast makes the 7 as wide as the address before ~ turns its bits around: ~7u would have only 32 bits, and
     * the & would then clear the upper half of the address. It's the same with ~(size_t)15u and the others below. */
    g_crash_stack_base = g_crash_rsp & ~(uintptr_t)7;
    g_crash_stack_length = 0;
    if (g_entry_rsp > g_crash_stack_base && g_entry_rsp - g_crash_stack_base <= 1024u * 1024u) {
        size_t length = g_entry_rsp - g_crash_stack_base;
        if (length > sizeof(g_crash_stack)) length = sizeof(g_crash_stack);
        memcpy(g_crash_stack, (const void *)g_crash_stack_base, length);
        g_crash_stack_length = length;
    }
    if (g_try && signal_number != SIGINT) _longjmp(g_try->jump, 1);   /* the program goes on: g_in_native stays 1 */
    g_in_native = 0;
    siglongjmp(g_edit_jump, 1);
}

/* Asks Linux to call edit_signal_handler. It gets a stack of its own, because one reason for a crash is that the usual stack is full. */
static void install_signal_handlers(void) {
    if (g_signals_installed) return;
    stack_t alternate;
    alternate.ss_sp = g_altstack_buffer;
    alternate.ss_size = sizeof(g_altstack_buffer);
    alternate.ss_flags = 0;
    sigaltstack(&alternate, NULL);

    int signals[] = { SIGINT, SIGILL, SIGTRAP, SIGBUS, SIGFPE, SIGSEGV };
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = edit_signal_handler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&action.sa_mask);
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
        sigaction(signals[i], &action, NULL);
    }
    g_signals_installed = true;
}

/* Stops machine code and reports g_runtime_error (set by the caller). */
static void raise_runtime_error(void) {
    if (g_in_native) {
        if (g_try) _longjmp(g_try->jump, 2);
        g_in_native = 0;
        siglongjmp(g_edit_jump, 2);
    }
}

static const InsnInfo *g_last_place = NULL;   /* the instruction line_in_insns found last */

/* Which line of the program made the instruction at this offset? */
static bool line_in_insns(const InsnInfo *insns, size_t count, size_t offset, int *line_out) {
    for (size_t i = 0; i < count; i++) {
        if (offset >= insns[i].offset && offset < insns[i].offset + insns[i].length) {
            *line_out = insns[i].line;
            g_last_place = &insns[i];
            return true;
        }
    }
    return false;
}

/* "who, line 5", or only "who" if the line isn't known. */
static void format_place(char *buffer, size_t size, const char *who, bool has_line, int line, const char *extra) {
    if (has_line && line > 0) snprintf(buffer, size, "%s, line %d%s", who, line, extra);
    else                      snprintf(buffer, size, "%s%s", who, extra);
}

/* Names the function (and source line) that owns a machine-code address. */
static CodeCell *any_cell(Runtime *rt, size_t i) {   /* the named ones, then the funcs; NULL after the last */
    if (i < rt->cell_count) return rt->cells[i];
    i -= rt->cell_count;
    return i < rt->func_count ? rt->funcs[i] : NULL;
}

/* Turns an address in machine code into words for an error message: which function, which line, which file. false if no function is there. */
static bool describe_code_address(Runtime *rt, uintptr_t address, char *buffer, size_t size) {
    char who[EDIT_MAX_NAME + 80];
    int line = 0;
    CodeCell *cell;
    for (size_t i = 0; (cell = any_cell(rt, i)); i++) {
        if (cell->ast) fndef_describe(cell->ast, who, sizeof(who));
        else snprintf(who, sizeof(who), "%s/%d", cell->name, cell->arity);
        uintptr_t start = (uintptr_t)cell->code;
        if (cell->code && address >= start && address < start + cell->code_length) {
            bool found = line_in_insns(cell->insns, cell->insn_count, address - start, &line);
            format_place(buffer, size, who, found, line, cell->raw_patched ? " (raw-patched code)" : "");
            return true;
        }
        for (size_t h = 0; h < cell->history_count; h++) {
            uintptr_t old_start = (uintptr_t)cell->history[h].code;
            if (address >= old_start && address < old_start + cell->history[h].code_length) {
                char extra[48];
                fndef_describe(cell->history[h].ast, who, sizeof(who));
                snprintf(extra, sizeof(extra), " (old version v%llu)", (unsigned long long)cell->history[h].version);
                bool found = line_in_insns(cell->history[h].insns, cell->history[h].insn_count, address - old_start, &line);
                format_place(buffer, size, who, found, line, extra);
                return true;
            }
        }
        uintptr_t trampoline = (uintptr_t)cell->trampoline;
        if (cell->trampoline && address >= trampoline && address < trampoline + EDIT_TRAMPOLINE_SIZE) {
            snprintf(buffer, size, "the trampoline of %s", who);
            return true;
        }
    }
    for (const TopCode *top = rt->top; top; top = top->outer) {
        uintptr_t start = (uintptr_t)top->code;
        if (address < start || address >= start + top->length) continue;
        bool found = line_in_insns(top->insns, top->insn_count, address - start, &line);
        const char *slash = top->file ? strrchr(top->file, '/') : NULL;
        if (top->file) snprintf(who, sizeof(who), "the top level of %.60s", slash ? slash + 1 : top->file);
        else snprintf(who, sizeof(who), "top level");
        format_place(buffer, size, who, found, line, "");
        return true;
    }
    return false;
}

/* The same, but it always gives something: the address itself if nothing is known about it. */
void rt_describe_address(Runtime *rt, uintptr_t address, char *buffer, size_t size) {
    if (!describe_code_address(rt, address, buffer, size)) {
        snprintf(buffer, size, "0x%llx", (unsigned long long)address);
    }
}

/* Reads one word of the crashed stack from the copy the signal handler made. The copy is an array of uint8_t, and C doesn't allow reading a
 * uintptr_t through a cast of its address. memcpy is always allowed, and the compiler makes one instruction of it. */
static bool read_crash_stack(uintptr_t address, uintptr_t *value_out) {
    if (address < g_crash_stack_base || (address & 7) != 0) return false;
    size_t offset = address - g_crash_stack_base;
    if (offset + 8 > g_crash_stack_length) return false;
    memcpy(value_out, g_crash_stack + offset, 8);
    return true;
}

/* ARM64 keeps the way back in a register, and a function that calls nothing never writes it to the stack: strlen, which a
 * builtin can also jump to as its last step. Then this is the only place that says which edit code it came from. */
static bool describe_from_link(Runtime *rt, char *buffer, size_t size) {
    uint32_t call;   /* one ARM64 instruction. The one before the return address is the call */
    if (g_crash_link < 4 || !describe_code_address(rt, g_crash_link - 1, buffer, size)) return false;
    memcpy(&call, (const void *)(g_crash_link - 4), sizeof(call));
    return call == 0xd63f0200u;   /* blr x16 */
}

/* A crash inside a builtin or libc: walk the frame-pointer chain back to edit code. */
static bool describe_from_frames(Runtime *rt, uintptr_t frame, char *buffer, size_t size) {
    for (int depth = 0; depth < 64; depth++) {
        uintptr_t saved_frame = 0, return_address = 0;
        if (!read_crash_stack(frame, &saved_frame) || !read_crash_stack(frame + 8, &return_address)) return false;
        if (describe_code_address(rt, return_address - 1, buffer, size)) return true;
        if (saved_frame <= frame) return false;
        frame = saved_frame;
    }
    return false;
}

/* libc code may reuse rbp, breaking the frame chain. Fallback: scan the stack
 * for a return address just after one of edit's `call r10` (41 ff d2). */
static bool describe_from_stack_scan(Runtime *rt, char *buffer, size_t size) {
    for (size_t offset = 0; offset + 8 <= g_crash_stack_length; offset += 8) {
        uintptr_t value = 0;
        memcpy(&value, g_crash_stack + offset, 8);
        if (value < 3 || !describe_code_address(rt, value - 1, buffer, size)) continue;
#if defined(__aarch64__)
        uint32_t call;   /* ARM64: edit calls with blr x16 (d63f0200) */
        memcpy(&call, (const void *)(value - 4), sizeof(call));
        if (call == 0xd63f0200u) return true;
#else
        const uint8_t *call = (const uint8_t *)(value - 3);
        if (call[0] == 0x41 && call[1] == 0xff && call[2] == 0xd2) return true;
#endif
    }
    return false;
}

/* The builtin that the call in g_last_place goes to: "print_string", or "a builtin". The backends write
 * the name of the C function after the call: "call r10  ; rt_builtin_print_string". */
static void describe_builtin(char *buffer, size_t size, int *arity) {
    static const char prefix[] = "; rt_builtin_";
    *arity = 0;
    const char *label = g_last_place ? strstr(g_last_place->nasm, prefix) : NULL;
    bool address = g_last_place && !label && strstr(g_last_place->nasm, "  ; an address");
    if (address && rt_describe_c_address(g_crash_rip, buffer, size)) return;   /* a function of a C library */
    snprintf(buffer, size, "%s", label ? label + sizeof(prefix) - 1 : "a builtin");
    if (label && strstr(label, "  ; <>")) { snprintf(buffer, size, "<>"); *arity = 2; return; }
    const Builtin *builtin = label ? find_builtin_label(label + 2) : NULL;   /* in C, format_time(seconds, format) is rt_builtin_format_time_as */
    if (builtin) { snprintf(buffer, size, "%s", builtin->name); *arity = builtin->arity; }
    if (strcmp(buffer, "alter_apply") == 0) snprintf(buffer, size, "alter");
}

static int count_defined(Runtime *rt, const char *name);

static void builtin_error(Runtime *rt, void *return_address, const char *format, ...) __attribute__((format(printf, 3, 4)));

/* Which function does this address belong to? Either its trampoline (what &f gives) or its code. */
CodeCell *rt_cell_at(Runtime *rt, uintptr_t address) {
    CodeCell *cell;
    for (size_t i = 0; (cell = any_cell(rt, i)); i++) {
        if (address == (uintptr_t)cell->trampoline && cell->ast) return cell;
        uintptr_t start = (uintptr_t)cell->code;
        if (cell->code && address >= start && address < start + cell->code_length) return cell;
        for (size_t h = 0; h < cell->history_count; h++) {
            uintptr_t old_start = (uintptr_t)cell->history[h].code;
            if (address >= old_start && address < old_start + cell->history[h].code_length) return cell;
        }
    }
    return NULL;
}

/* Notes which top-level code (outside any def) runs now, so errors in it get a line. pop_top_code goes back. */
static void push_top_code(Runtime *rt, TopCode code) {
    TopCode *top = malloc(sizeof(TopCode));
    if (!top) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    *top = code;
    top->outer = rt->top;
    rt->top = top;
}

static void pop_top_code(Runtime *rt, TopCode *until) {
    while (rt->top != until) {
        TopCode *top = rt->top;
        rt->top = top->outer;
        free(top->insns);
        free(top);
    }
}

/* print_string(5): the function read at address 5, where nothing is. Someone who's learning should hear what that means. */
static bool describe_not_a_text(const char *builtin, int arity, const char *caller, char *error, size_t error_size) {
    if ((g_crash_signal != SIGSEGV && g_crash_signal != SIGBUS) || !help_takes_text(builtin, arity)) return false;
    bool prints = strcmp(builtin, "print_string") == 0 || strcmp(builtin, "write_string") == 0;
    const char *shows = prints ? "print(x) shows a number, and \"#{x}\" makes a text of it" : "\"#{x}\" makes a text of a number";
    /* Programs never have memory at the first 64 KB, and x86-64 says 0 for what can't be an address at all */
    if (g_crash_address < 65536 || !rt_could_be_address((int64_t)g_crash_address))
        snprintf(error, error_size, "%s: %s a number, not a text (%s), called from %s", builtin, arity == 1 ? "this is" : "one of these is", shows, caller);
    else
        snprintf(error, error_size, "%s: there's no text at %s. It's a number (%s), or a text that was freed, called from %s",
                 builtin, arity == 1 ? "this address" : "one of these addresses", shows, caller);
    return true;
}

/* What went wrong, in words. jumped is what setjmp gave: 2 for an error of a builtin, 1 for a signal. */
static void describe_error(Runtime *rt, int jumped, char *error, size_t error_size) {
    if (jumped == 2 && g_runtime_error[0] != '\0') { snprintf(error, error_size, "%s", g_runtime_error); return; }
    char where[256];
    CodeCell *fault_cell = rt_cell_at(rt, g_crash_rip);
    g_last_place = NULL;
    if (!describe_code_address(rt, g_crash_rip, where, sizeof(where))) {
        char caller[160];
        g_last_place = NULL;
        if (describe_from_link(rt, caller, sizeof(caller)) || describe_from_frames(rt, g_crash_rbp, caller, sizeof(caller)) ||
            describe_from_stack_scan(rt, caller, sizeof(caller))) {
            char builtin[96];
            int arity;
            describe_builtin(builtin, sizeof(builtin), &arity);
            if (describe_not_a_text(builtin, arity, caller, error, error_size)) return;
            snprintf(where, sizeof(where), "%.60s, called from %s", builtin, caller);
        } else {
            snprintf(where, sizeof(where), "0x%llx", (unsigned long long)g_crash_rip);
        }
    } else if (g_crash_signal == SIGINT && g_last_place && g_last_place->line == 0) {
        describe_code_address(rt, g_crash_rip - 1, where, sizeof(where));   /* stopped after a call that came last: name its line */
    }
    char reason[160];
    snprintf(reason, sizeof(reason), "%s", signal_reason(g_crash_signal));
    if ((g_crash_signal == SIGSEGV || g_crash_signal == SIGBUS) && g_crash_address == g_crash_rip && !fault_cell) {
        /* address.(...) went to a place without code: the return address says who called it */
        uintptr_t return_address = 0;
#if defined(__aarch64__)
        return_address = g_crash_return;
#else
        read_crash_stack(g_crash_rsp, &return_address);
#endif
        describe_code_address(rt, return_address - 1, where, sizeof(where));
        snprintf(reason, sizeof(reason), "segmentation fault (0x%llx was called, but there is no code there)", (unsigned long long)g_crash_rip);
    }
    char hint[320] = "";
    if (fault_cell && fault_cell->history_count > 0) {
        char who[EDIT_MAX_NAME + 16];
        if (count_defined(rt, fault_cell->name) > 1) snprintf(who, sizeof(who), "%s/%d", fault_cell->name, fault_cell->arity);
        else snprintf(who, sizeof(who), "%s", fault_cell->name);
        snprintf(hint, sizeof(hint), " (hint: revert(:%s) or :revert %s goes back to the previous version)", who, who);
    }

    if ((g_crash_signal == SIGSEGV || g_crash_signal == SIGBUS) &&
        g_entry_rsp > g_crash_rsp && (g_entry_rsp - g_crash_rsp) > (1024u * 1024u)) {
        snprintf(error, error_size, "stack overflow (about %zu MB deep) in %s%s",
                 (size_t)((g_entry_rsp - g_crash_rsp) >> 20), where, hint);
    } else {
        snprintf(error, error_size, "%s in %s%s", reason, where, hint);
    }
}

#define JUMPED_EXIT 3   /* 1 is a signal, 2 an error of a builtin */

/* The one door from C into edit code: everything a program runs is called from here. setjmp remembers this place; an error, a crash or exit()
 * jumps back to it with longjmp, across all calls in between. That's why C code must free what it holds before rt_error: nothing after that call
 * runs. */
static bool call_native_guarded(Runtime *rt, int64_t (*function)(void), int64_t *result_out, char *error, size_t error_size) {
    g_runtime_error[0] = '\0';
    g_crash_signal = 0;
    rt->exited = false;
    /* an error jumps straight out of any load_file in progress: forget those files. The two are "*const", so they can't get another value:
     * C promises that a local variable is still right after longjmp only if it didn't change since setjmp (or is volatile) */
    TopCode *const top = rt->top;
    SourceFile *const source = rt->source;

    int jumped = sigsetjmp(g_edit_jump, 1);
    if (jumped == 0) {
        /* The real stack, not a local's address: with -fsanitize=address a local
         * can live on a separate "fake stack" in the heap. */
        g_entry_rsp = (uintptr_t)__builtin_frame_address(0);
        g_in_native = 1;
        if (g_prompt_interrupted) {   /* Ctrl+C came while this was being compiled: don't start it */
            g_in_native = 0;
            g_prompt_interrupted = 0;
            snprintf(error, error_size, "interrupted (Ctrl+C) before it started");
            return false;
        }
        int64_t value = function();
        g_in_native = 0;
        finish_stop();
        if (result_out) *result_out = value;
        return true;
    }

    g_in_native = 0;
    finish_stop();
    rt->source = source;
    rt->exited = jumped == JUMPED_EXIT;
    if (rt->exited) snprintf(error, error_size, "exit(%d) ended the program", rt->exit_code);
    else describe_error(rt, jumped, error, error_size);
    pop_top_code(rt, top);
    forget_tries();
    return false;
}

/* ---------- Memory handed to the program ---------- */

/* Every address handed to the program (allocate, string builtins, read_file, ...) is written down here
 * until it's freed. So freeing something twice, or something that was never handed out, is an error
 * with a line number, where the C library would stop the whole program, prompt and all.
 * A hash table: open addressing, linear probing, at most half full. 0 marks an empty place.
 * The texts in the program itself are in it too, so that edit knows them; free refuses those.
 *
 * "address" is a number, because the table only calculates with it and compares it. For a func, "length" isn't a length: it's the address
 * of its FuncValue. size_t is as wide as an address, so that fits. */
typedef struct { uintptr_t address; size_t length; HandedKind kind; bool owned; } HandedOut;   /* length: of a <<...>>; owned: the key of a map */
static HandedOut *g_handed_out = NULL;
static size_t     g_handed_out_capacity = 0;   /* a power of two */
static size_t     g_handed_out_count = 0;
static size_t     g_collection_count = 0;      /* and how many a list, a map or a function */
static size_t     g_bytes_count = 0;           /* how many of them are a <<...>>: with none, texts need no look-up */

/* Finds the entry of an address in the table of what the program was given, or the empty place where it would go. It's a hash table: the address
 * decides where to look, and if that's taken, the next one. The multiplication gets far too big for 64 bits, on purpose: that mixes the
 * bits. It's done in uint64_t, where C says that the top falls off; in int64_t it would be undefined. */
static size_t handed_out_place(uintptr_t address) {
    size_t place = (size_t)(((uint64_t)address * 0x9e3779b97f4a7c15u) >> 20) & (g_handed_out_capacity - 1);
    while (g_handed_out[place].address != 0 && g_handed_out[place].address != address) place = (place + 1) & (g_handed_out_capacity - 1);
    return place;
}

/* What edit knows about this word, or NULL. A plain number isn't in the table. */
static const HandedOut *find_handed_out(int64_t word) {
    if (word == 0 || g_handed_out_count == 0) return NULL;
    const HandedOut *entry = &g_handed_out[handed_out_place((uintptr_t)word)];
    return entry->address ? entry : NULL;
}

/* Writes an address down and gives it back as the word the program gets. */
int64_t rt_hand_out(void *memory, HandedKind kind, size_t length) {
    if (!memory) return 0;
    if ((g_handed_out_count + 1) * 2 > g_handed_out_capacity) {
        HandedOut *old = g_handed_out;
        size_t old_capacity = g_handed_out_capacity;
        size_t capacity = old_capacity ? old_capacity * 2 : 1024;
        HandedOut *next = calloc(capacity, sizeof(HandedOut));
        if (!next) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        g_handed_out = next;
        g_handed_out_capacity = capacity;
        for (size_t i = 0; i < old_capacity; i++) if (old[i].address) g_handed_out[handed_out_place(old[i].address)] = old[i];
        free(old);
    }
    HandedOut *entry = &g_handed_out[handed_out_place((uintptr_t)memory)];
    if (entry->address == 0) g_handed_out_count++;
    else if (entry->kind == HANDED_BYTES) g_bytes_count--;
    *entry = (HandedOut){ .address = (uintptr_t)memory, .kind = kind, .length = length };
    if (kind == HANDED_BYTES) g_bytes_count++;
    if (kind == HANDED_LIST || kind == HANDED_MAP || kind == HANDED_FUNCTION) g_collection_count++;
    return (int64_t)(uintptr_t)memory;
}

/* For the key of a map: "owned" makes free(x) refuse it, because the map still needs it. */
int64_t rt_hand_out_key(char *text, HandedKind kind, size_t length) {
    int64_t address = rt_hand_out(text, kind, length);
    g_handed_out[handed_out_place((uintptr_t)text)].owned = true;
    return address;
}

/* Shorter names for the most common kinds. */
static int64_t hand_out(void *memory) { return rt_hand_out(memory, HANDED_MEMORY, 0); }
static int64_t hand_out_text(char *text) { return rt_hand_out(text, HANDED_TEXT, 0); }
static int64_t hand_out_bytes(char *bytes, size_t length) { return rt_hand_out(bytes, HANDED_BYTES, length); }   /* may have a 0 inside */

/* What came from outside: a text, or with 0 bytes in it a binary, so that edit knows how long it is. */
static int64_t hand_out_read(char *bytes, size_t length) {
    return memchr(bytes, 0, length) ? hand_out_bytes(bytes, length) : hand_out_text(bytes);
}
int64_t rt_hand_out_read(char *bytes, size_t length) { return hand_out_read(bytes, length); }

/* What is this word? edit's values have no types: 5, a decimal and an address are all 64 bits. But edit remembers every address it gave the
 * program, and what it put there. Anything else is HANDED_NONE. */
HandedKind rt_kind_of(int64_t word) {
    const HandedOut *entry = find_handed_out(word);
    return entry ? entry->kind : HANDED_NONE;
}

/* The function behind a word, or NULL if it isn't a func. */
FuncValue *rt_func_value(int64_t word) {
    const HandedOut *entry = find_handed_out(word);
    return entry && entry->kind == HANDED_FUNCTION ? (FuncValue *)(uintptr_t)entry->length : NULL;
}

/* A text that a program made, one that's written in it, or a binary? */
bool rt_is_text(int64_t word) {
    HandedKind kind = rt_kind_of(word);
    return kind == HANDED_TEXT || kind == HANDED_LITERAL || kind == HANDED_BYTES;
}

/* Is it a binary, and how long? Without any binaries in the program (the count is 0) the answer costs nothing. */
bool rt_known_bytes(int64_t word, size_t *length) {
    if (g_bytes_count == 0) return false;
    const HandedOut *entry = find_handed_out(word);
    if (!entry || entry->kind != HANDED_BYTES) return false;
    if (length) *length = entry->length;
    return true;
}

/* How long a text is: up to its 0 byte. A <<...>> can have 0 bytes inside, so edit knows its length. */
static size_t text_or_bytes_length(const char *text) {
    size_t length;
    return rt_known_bytes((int64_t)(uintptr_t)text, &length) ? length : strlen(text);
}

/* Most programs have no <<...>>, and then a text costs no more than strlen. */
__attribute__((always_inline))
/* A text ends at its first 0 byte, so its length has to be counted. A binary can have zeros inside, so its length is in the table. */
static inline size_t text_length(const char *text) { return g_bytes_count == 0 ? strlen(text) : text_or_bytes_length(text); }
size_t rt_text_length(const char *text) { return text_length(text); }

/* The text at this address, or NULL if edit doesn't know of one there. It never guesses from the bytes: only
 * the texts in the program itself, its arguments, and what the string builtins made count. */
const char *rt_known_text(int64_t word) {
    const char *text = (const char *)(uintptr_t)word;
    HandedKind kind = rt_kind_of(word);
    if (kind == HANDED_LITERAL) return text;
    /* the program may have stored over its end */
    if (kind == HANDED_TEXT) return memchr(text, 0, malloc_usable_size((void *)(uintptr_t)text)) ? text : NULL;
    return NULL;
}

/* Crosses an address off; false if it isn't there, or isn't the program's to free. */
bool rt_take_back(int64_t address) {
    if (address == 0 || g_handed_out_count == 0) return false;
    size_t place = handed_out_place((uintptr_t)address);
    if (g_handed_out[place].address == 0) return false;
    if (g_handed_out[place].kind == HANDED_BYTES) g_bytes_count--;
    if (g_handed_out[place].kind == HANDED_LIST || g_handed_out[place].kind == HANDED_MAP || g_handed_out[place].kind == HANDED_FUNCTION) g_collection_count--;
    g_handed_out[place] = (HandedOut){ 0 };
    g_handed_out_count--;
    /* put back what came after it, so nothing is hidden behind the new empty place */
    size_t next = (place + 1) & (g_handed_out_capacity - 1);
    while (g_handed_out[next].address != 0) {
        HandedOut moved = g_handed_out[next];
        g_handed_out[next] = (HandedOut){ 0 };
        g_handed_out[handed_out_place(moved.address)] = moved;
        next = (next + 1) & (g_handed_out_capacity - 1);
    }
    return true;
}

/* An error that a try can catch, if edit code runs. Else the end. */
static void out_of_memory(size_t size) {
    snprintf(g_runtime_error, sizeof(g_runtime_error), "out of memory (asked for %zu bytes)", size);
    raise_runtime_error();
    fprintf(stderr, "edit: %s\n", g_runtime_error);   /* only reached when no edit code is running */
    exit(1);
}

/* malloc that never gives NULL. */
static char *take_memory(size_t size) {
    char *memory = malloc(size);
    if (!memory) out_of_memory(size);
    return memory;
}

/* ---------- Executable memory: growable, dual-mapped chunks ---------- */

/* Memory comes in pages (4096 bytes, on some ARM computers more). This rounds a size up to whole ones. */
static size_t page_round(size_t size) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);   /* a long, so that it can say -1 for what it doesn't know. It knows this one */
    return (size + page - 1) & ~(page - 1);
}

/* Gets a piece of memory for machine code. For safety, memory shouldn't be writable and runnable at the same time. So the same memory appears at
 * two addresses: one to write to, one to run from. Where the system doesn't allow that, there's one address, and mprotect switches it back and
 * forth. */
static bool map_chunk(Runtime *rt, const char *name, size_t size, ArenaChunk *out) {
    memset(out, 0, sizeof(*out));
    out->fd = -1;
    out->capacity = size;
    if (rt->dual_mapped) {
        int fd = memfd_create(name, MFD_CLOEXEC);
        if (fd < 0) return false;
        /* off_t: places in a file. It has a sign, because lseek can go back, and its answer can be -1 */
        if (ftruncate(fd, (off_t)size) != 0) { close(fd); return false; }
        void *executable = mmap(NULL, size, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
        if (executable == MAP_FAILED) { close(fd); return false; }
        void *writable = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (writable == MAP_FAILED) { munmap(executable, size); close(fd); return false; }
        out->fd = fd;
        out->executable = executable;
        out->writable = writable;
        add_code_range(executable, size);
        return true;
    }
    void *memory = mmap(NULL, size, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) return false;
    out->executable = out->writable = memory;
    add_code_range(memory, size);
    return true;
}

/* Gives a piece back to Linux. */
static void unmap_chunk(Runtime *rt, ArenaChunk *chunk) {
    if (chunk->executable) munmap(chunk->executable, chunk->capacity);
    if (rt->dual_mapped && chunk->writable) munmap(chunk->writable, chunk->capacity);
    if (chunk->fd >= 0) close(chunk->fd);
}

/* Room for a new piece of machine code. An arena only grows: old code stays where it is, because a call may still be running in it, or the
 * program may have its address. Starting at a multiple of 16 is faster for the processor. */
bool arena_take(Runtime *rt, Arena *arena, size_t size, const uint8_t **executable_out, uint8_t **writable_out) {
    ArenaChunk *chunk = arena->chunk_count ? &arena->chunks[arena->chunk_count - 1] : NULL;
    size_t start = chunk ? ((chunk->used + 15u) & ~(size_t)15u) : 0;
    if (!chunk || start + size > chunk->capacity) {
        if (arena->chunk_count == arena->chunk_capacity) {
            size_t next = arena->chunk_capacity ? arena->chunk_capacity * 2 : 4;
            arena->chunks = realloc(arena->chunks, next * sizeof(ArenaChunk));
            if (!arena->chunks) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
            arena->chunk_capacity = next;
        }
        size_t capacity = page_round(size > arena->chunk_size ? size : arena->chunk_size);
        if (!map_chunk(rt, arena->name, capacity, &arena->chunks[arena->chunk_count])) return false;
        chunk = &arena->chunks[arena->chunk_count++];
        start = 0;
    }
    chunk->used = start + size;
    *executable_out = chunk->executable + start;
    if (writable_out) *writable_out = chunk->writable + start;
    return true;
}

/* The address for writing to the machine code that runs at "executable". */
uint8_t *arena_writable(Arena *arena, const uint8_t *executable) {
    for (size_t i = 0; i < arena->chunk_count; i++) {
        ArenaChunk *chunk = &arena->chunks[i];
        if (executable >= chunk->executable && executable < chunk->executable + chunk->capacity) {
            return chunk->writable + (executable - chunk->executable);
        }
    }
    return NULL;
}

/* Changes what's allowed with some memory. That only works for whole pages, so it takes the pages around it. */
static void protect_range(const uint8_t *executable, size_t size, int protection) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    uintptr_t start = (uintptr_t)executable & ~(uintptr_t)(page - 1);
    uintptr_t end = ((uintptr_t)executable + size + page - 1) & ~(uintptr_t)(page - 1);
    if (mprotect((void *)start, end - start, protection) != 0) {
        perror("edit: mprotect");
        exit(1);
    }
}

/* Call this before writing to machine code, and arena_write_end after it. With two addresses there's nothing to do. */
void arena_write_begin(Runtime *rt, Arena *arena, const uint8_t *executable, size_t size) {
    (void)arena;
    if (!rt->dual_mapped) protect_range(executable, size, PROT_READ | PROT_WRITE);
}

/* Clearing the cache matters on ARM: there the processor may still have the old instructions in it. On x86-64 it costs nothing. */
void arena_write_end(Runtime *rt, Arena *arena, const uint8_t *executable, size_t size) {
    (void)arena;
    __builtin___clear_cache((char *)executable, (char *)executable + size);
    if (!rt->dual_mapped) protect_range(executable, size, g_stop_wanted ? PROT_READ : PROT_READ | PROT_EXEC);
}

/* One byte as eight zeros and ones, the highest first. */
static void print_byte_bits(FILE *out, uint8_t byte) {
    for (int bit = 7; bit >= 0; bit--) fputc(((byte >> bit) & 1) ? '1' : '0', out);
}

/* Gets everything ready before the first line runs. false, with a reason, if the system doesn't allow machine code that's made while running. */
bool rt_init(Runtime *rt, char *error, size_t error_size) {
    memset(rt, 0, sizeof(*rt));
    rt->syntax = &SYNTAX_ELIXIR;
    rt->backend = backend_here();
    rt->debug_length = 16;
    g_runtime = rt;
    rt->code.name = "edit-code";
    rt->code.chunk_size = EDIT_CODE_CHUNK_SIZE;
    rt->trampolines.name = "edit-trampolines";
    rt->trampolines.chunk_size = EDIT_TRAMPOLINE_CHUNK_SIZE;

    install_signal_handlers();

    /* Prefer two mappings of the same memory (one executable, one writable);
     * fall back to mprotect switching where memfd is not available. */
    rt->dual_mapped = true;
    const uint8_t *probe = NULL;
    if (!arena_take(rt, &rt->code, 16, &probe, NULL)) {
        rt->dual_mapped = false;
        free(rt->code.chunks);
        memset(&rt->code, 0, sizeof(rt->code));
        rt->code.name = "edit-code";
        rt->code.chunk_size = EDIT_CODE_CHUNK_SIZE;
        if (!arena_take(rt, &rt->code, 16, &probe, NULL)) {
            snprintf(error, error_size, "cannot map executable memory");
            return false;
        }
    }
    return true;
}

/* ---------- Top-level variables ---------- */

/* The top-level variable with this name, or NULL. */
TopVariable *rt_find_variable(Runtime *rt, const char *name) {
    for (size_t i = 0; i < rt->variable_count; i++) {
        if (strcmp(rt->variables[i]->name, name) == 0) return rt->variables[i];
    }
    return NULL;
}

/* The same, but makes it if it isn't there. Machine code has the address of its value in it, so each one has memory of its own that never moves;
 * only the list of pointers grows. */
TopVariable *rt_get_or_create_variable(Runtime *rt, const char *name) {
    TopVariable *variable = rt_find_variable(rt, name);
    if (variable) return variable;
    if (rt->variable_count == rt->variable_capacity) {
        size_t next = rt->variable_capacity ? rt->variable_capacity * 2 : 16;
        TopVariable **grown = realloc(rt->variables, next * sizeof(TopVariable *));
        if (!grown) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        rt->variables = grown;
        rt->variable_capacity = next;
    }
    variable = calloc(1, sizeof(TopVariable));   /* its own allocation, so its address never changes */
    if (!variable) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    snprintf(variable->name, sizeof(variable->name), "%s", name);
    rt->variables[rt->variable_count++] = variable;
    return variable;
}

/* Takes away the variables that code made that then failed to compile. */
void rt_drop_variables_after(Runtime *rt, size_t count) {
    while (rt->variable_count > count) free(rt->variables[--rt->variable_count]);
}

/* Frees everything at the end. This isn't automatic cleaning while a program runs: edit never does that, a program decides itself what it frees. */
void rt_destroy(Runtime *rt) {
    free(rt->loaded_files);
    for (size_t i = 0; i < g_handed_out_capacity; i++) {
        if (g_handed_out[i].address && g_handed_out[i].kind == HANDED_FUNCTION) rt_func_forget((FuncValue *)(uintptr_t)g_handed_out[i].length);
    }
    CodeCell *cell;
    for (size_t i = 0; (cell = any_cell(rt, i)); i++) {
        fndef_free(cell->ast);
        free(cell->insns);
        free(cell->patches);
        for (size_t h = 0; h < cell->history_count; h++) {
            fndef_free(cell->history[h].ast);
            free(cell->history[h].insns);
        }
        free(cell->history);
        free(cell);
    }
    free(rt->cells);
    free(rt->funcs);
    free(rt->resting);
    for (size_t i = 0; i < rt->pattern_count; i++) free(rt->patterns[i]);
    free(rt->patterns);
    rt_free_list_patterns(rt);
    for (size_t i = 0; i < rt->attr_count; i++) {
        free(rt->attrs[i]->table);
        free(rt->attrs[i]);
    }
    free(rt->attrs);
    for (size_t i = 0; i < rt->template_count; i++) fndef_free(rt->templates[i]);
    free(rt->templates);
    for (size_t i = 0; i < rt->literal_count; i++) free(rt->literals[i]);
    free(rt->literals);
    rt_drop_variables_after(rt, 0);
    free(rt->variables);
    pop_top_code(rt, NULL);

    Arena *arenas[2] = { &rt->code, &rt->trampolines };
    for (int a = 0; a < 2; a++) {
        for (size_t i = 0; i < arenas[a]->chunk_count; i++) unmap_chunk(rt, &arenas[a]->chunks[i]);
        free(arenas[a]->chunks);
    }
    memset(rt, 0, sizeof(*rt));
    free(g_handed_out);
    g_handed_out = NULL;
    g_handed_out_capacity = g_handed_out_count = 0;
}

/* ---------- Functions: keyed by name and arity ---------- */

/* The function with this name and this number of parameters, or NULL. f/1 and f/2 are two different functions. */
CodeCell *rt_find_cell(Runtime *rt, const char *name, int arity) {
    for (size_t i = 0; i < rt->cell_count; i++) {
        if (rt->cells[i]->arity == arity && strcmp(rt->cells[i]->name, name) == 0) return rt->cells[i];
    }
    return NULL;
}

/* Whether any function has this name, whatever its arity (the first defined one, if several do). */
CodeCell *rt_find_cell_by_name(Runtime *rt, const char *name) {
    CodeCell *fallback = NULL;
    for (size_t i = 0; i < rt->cell_count; i++) {
        if (strcmp(rt->cells[i]->name, name) != 0) continue;
        if (rt->cells[i]->ast) return rt->cells[i];
        if (!fallback) fallback = rt->cells[i];
    }
    return fallback;
}

/* How many functions have this name, with any number of parameters? */
static int count_defined(Runtime *rt, const char *name) {
    int count = 0;
    for (size_t i = 0; i < rt->cell_count; i++) {
        if (rt->cells[i]->ast && strcmp(rt->cells[i]->name, name) == 0) count++;
    }
    return count;
}

/* The function a builtin's :name means (ambiguous_out: the caller has to show the error, even if it answers 0). :f/2 is exactly f/2. A plain :f works while only one f is
 * defined; with f/1 and f/2 both there it's an error, never a guess. */
CodeCell *rt_resolve_cell(Runtime *rt, const char *name, bool *ambiguous_out, char *error, size_t error_size) {
    if (ambiguous_out) *ambiguous_out = false;
    CodeCell *func = rt_func_cell((int64_t)(uintptr_t)name);   /* f = func ...: source(f), inspect_asm(f), ... */
    if (func) return func;
    if (!name) { snprintf(error, error_size, "unknown function :?"); return NULL; }
    if (!rt_could_be_address((int64_t)(uintptr_t)name)) {
        if (ambiguous_out) *ambiguous_out = true;
        snprintf(error, error_size, "this takes a function's name, like :f, and %lld is a number", (long long)(intptr_t)name);
        return NULL;
    }

    const char *slash = strrchr(name, '/');
    if (slash && slash[1] >= '0' && slash[1] <= '9' && slash[2] == '\0' && slash - name < EDIT_MAX_NAME) {
        char base[EDIT_MAX_NAME];
        snprintf(base, sizeof(base), "%.*s", (int)(slash - name), name);
        CodeCell *exact = rt_find_cell(rt, base, slash[1] - '0');
        if (exact && exact->ast) return exact;
        bool is_own = is_builtin_call(base, (size_t)(slash[1] - '0'));
        char hint[200] = "";
        if (is_own) hint_for_function_name(rt, base, hint, sizeof(hint));
        snprintf(error, error_size, "%s :%.120s%s", is_own ? "no edit code for" : "unknown function", name, hint);
        return NULL;
    }

    if (count_defined(rt, name) > 1) {
        if (ambiguous_out) *ambiguous_out = true;
        char choices[160] = "";
        size_t used = 0;
        for (size_t i = 0; i < rt->cell_count; i++) {
            CodeCell *cell = rt->cells[i];
            if (!cell->ast || strcmp(cell->name, name) != 0) continue;
            int written = snprintf(choices + used, sizeof(choices) - used, "%s:%s/%d", used ? ", " : "", cell->name, cell->arity);
            if (written < 0 || (size_t)written >= sizeof(choices) - used) break;
            used += (size_t)written;
        }
        snprintf(error, error_size, "more than one function is named %s: say which one (%s)", name, choices);
        return NULL;
    }
    CodeCell *cell = rt_find_cell_by_name(rt, name);
    if (cell && cell->ast) return cell;
    char hint[200];
    hint_for_function_name(rt, name, hint, sizeof(hint));
    snprintf(error, error_size, "%s :%.120s%s", is_builtin_name(name) ? "no edit code for" : "unknown function", name, hint);
    return NULL;
}

/* Finds a function, or makes a cell for one that doesn't exist yet. So f can call g before g is written: the call goes to g's trampoline, which
 * leads to an error message until g is there. */
CodeCell *rt_get_or_create_cell(Runtime *rt, const char *name, int arity) {
    CodeCell *existing = rt_find_cell(rt, name, arity);
    if (existing) return existing;

    if (rt->cell_count == rt->cell_capacity) {
        size_t next = rt->cell_capacity ? rt->cell_capacity * 2 : 64;
        rt->cells = realloc(rt->cells, next * sizeof(CodeCell *));
        if (!rt->cells) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        rt->cell_capacity = next;
    }
    CodeCell *cell = calloc(1, sizeof(CodeCell));
    if (!cell) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    snprintf(cell->name, EDIT_MAX_NAME, "%s", name);
    cell->arity = arity;
    cell->is_cell = true;
    if (!arena_take(rt, &rt->trampolines, EDIT_TRAMPOLINE_SIZE, &cell->trampoline, &cell->trampoline_writable)) {
        free(cell);
        return NULL;
    }
    rt->cells[rt->cell_count++] = cell;
    /* Until it is defined, calls land on a stub that reports "undefined function". */
    if (!codegen_install_undefined_stub(rt, cell)) return NULL;
    return cell;
}

/* ---------- @attributes ---------- */

/* An @name. Its value isn't kept in a variable but inside the machine code, at every place that uses it; "table" lists those places. */
AttrEntry *rt_get_or_create_attr(Runtime *rt, const char *name) {
    for (size_t i = 0; i < rt->attr_count; i++) {
        if (strcmp(rt->attrs[i]->name, name) == 0) return rt->attrs[i];
    }
    if (rt->attr_count == rt->attr_capacity) {
        size_t next = rt->attr_capacity ? rt->attr_capacity * 2 : 16;
        rt->attrs = realloc(rt->attrs, next * sizeof(AttrEntry *));
        if (!rt->attrs) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        rt->attr_capacity = next;
    }
    AttrEntry *entry = calloc(1, sizeof(AttrEntry));
    if (!entry) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    snprintf(entry->name, EDIT_MAX_NAME, "%s", name);
    entry->capacity = 16;
    entry->table = calloc(entry->capacity, sizeof(int64_t));
    if (!entry->table) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    entry->table[0] = 1;                                   /* one site so far: */
    entry->table[1] = 0;                                   /* the stored value itself */
    entry->table[2] = (int64_t)(uintptr_t)&entry->table[1];
    rt->attrs[rt->attr_count++] = entry;
    return entry;
}

/* Adds one such place to the table. */
void rt_register_attr_site(Runtime *rt, AttrEntry *entry, uint8_t *writable_imm64) {
    (void)rt;
    size_t count = (size_t)entry->table[0];
    if (2 + count >= entry->capacity) {
        entry->capacity *= 2;
        entry->table = realloc(entry->table, entry->capacity * sizeof(int64_t));
        if (!entry->table) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        entry->table[2] = (int64_t)(uintptr_t)&entry->table[1]; /* the table moved */
    }
    entry->table[2 + count] = (int64_t)(uintptr_t)writable_imm64;
    entry->table[0] = (int64_t)(count + 1);
    memcpy(writable_imm64, &entry->table[1], sizeof(int64_t));
}

/* Drops the sites inside machine code that was replaced, so tables do not grow forever. */
void rt_forget_attr_sites(Runtime *rt, const uint8_t *writable_start, size_t length) {
    if (!writable_start) return;
    uintptr_t low = (uintptr_t)writable_start, high = low + length;
    for (size_t i = 0; i < rt->attr_count; i++) {
        int64_t *table = rt->attrs[i]->table;
        size_t count = (size_t)table[0], kept = 1; /* site 0 is the stored value */
        for (size_t s = 1; s < count; s++) {
            uintptr_t site = (uintptr_t)table[2 + s];
            if (site >= low && site < high) continue;
            table[2 + kept++] = (int64_t)site;
        }
        table[0] = (int64_t)kept;
    }
}

/* ---------- Literals, templates, history ---------- */

/* One copy of each text that's in a program, for as long as edit runs. The same text always has the same address, so comparing two addresses is
 * enough, and :name is a text like any other. */
int64_t rt_intern_string(Runtime *rt, const char *source) {
    for (size_t i = 0; i < rt->literal_count; i++) {
        if (strcmp(rt->literals[i], source) == 0) return (int64_t)(uintptr_t)rt->literals[i];
    }
    if (rt->literal_count == rt->literal_capacity) {
        size_t next = rt->literal_capacity ? rt->literal_capacity * 2 : 32;
        rt->literals = realloc(rt->literals, next * sizeof(char *));
        if (!rt->literals) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        rt->literal_capacity = next;
    }
    char *copy = copy_string(source);
    rt->literals[rt->literal_count++] = copy;
    return rt_hand_out(copy, HANDED_LITERAL, 0);
}

/* Keeps the new body of an "alter" for when it runs. The machine code only knows its number. */
int64_t rt_register_template(Runtime *rt, FnDef *tmpl) {
    if (rt->template_count == rt->template_capacity) {
        size_t next = rt->template_capacity ? rt->template_capacity * 2 : 16;
        rt->templates = realloc(rt->templates, next * sizeof(FnDef *));
        if (!rt->templates) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        rt->template_capacity = next;
    }
    int64_t id = (int64_t)rt->template_count;
    rt->templates[rt->template_count++] = tmpl;
    return id;
}

/* Keeps an old version of a function, for revert. After 256 of them the oldest one's source goes; its machine code stays. */
void rt_push_history(CodeCell *cell, CodeVersion version) {
    if (cell->history_count == EDIT_MAX_HISTORY) {
        fndef_free(cell->history[0].ast);
        free(cell->history[0].insns);
        memmove(&cell->history[0], &cell->history[1], (cell->history_count - 1) * sizeof(CodeVersion));
        cell->history_count--;
    }
    if (cell->history_count == cell->history_capacity) {
        size_t next = cell->history_capacity ? cell->history_capacity * 2 : 8;
        cell->history = realloc(cell->history, next * sizeof(CodeVersion));
        if (!cell->history) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        cell->history_capacity = next;
    }
    cell->history[cell->history_count++] = version;
}

/* Gives a function new machine code: from this moment on, every call goes there. The code itself is already in memory: a code generator made it
 * just now, or image.c took it out of a program made with --build. */
void rt_set_cell_code(Runtime *rt, CodeCell *cell, const uint8_t *code, size_t length, InsnInfo *insns, size_t insn_count, CodeVersion *previous_out) {
    memset(previous_out, 0, sizeof(*previous_out));
    /* There was a version before: its code stays in memory, and "previous_out" tells the caller about it, for the history. */
    if (cell->code) {
        /* the old code's @attribute sites will never be read again: stop patching them */
        rt_forget_attr_sites(rt, arena_writable(&rt->code, cell->code), cell->code_length);
        previous_out->version = cell->version;
        previous_out->code = cell->code;
        previous_out->code_length = cell->code_length;
        previous_out->insns = cell->insns;
        previous_out->insn_count = cell->insn_count;
    } else {
        free(cell->insns);
    }

    cell->insns = insns;
    cell->insn_count = insn_count;
    cell->insn_capacity = insn_count;
    cell->patch_count = 0;
    cell->raw_patched = false;
    cell->is_cell = cell->ast->is_cell;
    cell->code = code;
    cell->code_length = length;
    cell->version++;

    codegen_patch_trampoline(rt, cell, code);
}

/* What happens to the version before: it's kept for revert. "old" is its source. */
void rt_keep_previous(CodeCell *cell, FnDef *old, CodeVersion previous) {
    if (previous.code && old) {
        previous.ast = old;
        rt_push_history(cell, previous);
    } else {
        fndef_free(old);
        free(previous.insns);
    }
}

/* For a module that's opened again, at the prompt or in another file: its functions and @names may exist already. */
static bool live_name_exists(void *context, const char *full_name, const char *name, int arity, int line) {
    (void)name; (void)line;
    Runtime *rt = context;
    if (arity >= 0) {
        const CodeCell *cell = rt_find_cell(rt, full_name, arity);
        return cell && cell->ast;
    }
    for (size_t i = 0; i < rt->attr_count; i++) if (strcmp(rt->attrs[i]->name, full_name) == 0) return true;
    return false;
}

/* Makes "fn" the newest version of a function: compiles it, keeps the old version, and points the trampoline at the new code. From that moment
 * every call goes there. A call that's already running finishes in the old code. */
bool rt_define_and_compile(Runtime *rt, FnDef *fn, char *error, size_t error_size) {
    fndef_resolve_names(fn, live_name_exists, rt);
    if (is_builtin_name(fn->name)) {   /* calls would go to the builtin, never here */
        snprintf(error, error_size, "line %d: %s is one of edit's own functions: give yours another name",
                 fn->clause_count && fn->clauses[0].body ? fn->clauses[0].body->line : 0, fn->name);
        fndef_free(fn);
        return false;
    }
    CodeCell *cell = rt_get_or_create_cell(rt, fn->name, fn->param_count);
    if (!cell) { snprintf(error, error_size, "cannot map memory for %s/%d", fn->name, fn->param_count); fndef_free(fn); return false; }

    FnDef *old_ast = cell->ast;
    cell->ast = fn;
    CodeVersion previous;
    if (!codegen_compile_cell(rt, cell, &previous, error, error_size)) {
        cell->ast = old_ast;
        fndef_free(fn);
        return false;
    }
    rt_keep_previous(cell, old_ast, previous);
    return true;
}

/* A program made with --build only has the source of its functions in it if it uses one of these builtins somewhere. Code that came later, from
 * a rewrite or a load_file, can still ask for a source that isn't there. */
static void explain_missing_source(const CodeCell *cell, char *error, size_t error_size) {
    snprintf(error, error_size, "the source of %s/%d isn't in this program. edit_lang --build puts it in when one of the program's own files uses source, inspect_ast, rename, revert or snapshot",
             cell->name, cell->arity);
}

/* Revert recompiles the previous version's source, so @attributes and raw
 * patches never leave stale bytes behind. */
bool rt_revert_cell(Runtime *rt, const char *name, char *error, size_t error_size) {
    CodeCell *cell = rt_resolve_cell(rt, name, NULL, error, error_size);
    if (!cell) return false;
    if (cell->history_count == 0) { snprintf(error, error_size, "%s/%d has no previous version to revert to", cell->name, cell->arity); return false; }

    CodeVersion target = cell->history[cell->history_count - 1];
    if (target.ast->source_missing) { explain_missing_source(cell, error, error_size); return false; }
    FnDef *current_ast = cell->ast;
    cell->ast = target.ast;
    CodeVersion replaced;
    if (!codegen_compile_cell(rt, cell, &replaced, error, error_size)) {
        cell->ast = current_ast;
        return false;
    }
    cell->history_count--;
    free(target.insns);
    free(replaced.insns);
    fndef_free(current_ast);
    cell->version = target.version;
    return true;
}

/* Prints a function as edit code, in color. */
static void show_source(Runtime *rt, const FnDef *fn) {
    char *source = syntax_fndef_to_string(rt->syntax, fn);
    show_code(stdout, source);
    free(source);
}

/* For :history NAME at the prompt: every version, with its source. */
void rt_print_history(Runtime *rt, const char *name) {
    char why[320];
    CodeCell *cell = rt_resolve_cell(rt, name, NULL, why, sizeof(why));
    if (!cell) { complain("%s", why); return; }
    for (size_t i = 0; i < cell->history_count; i++) {
        printf("%s=== %s/%d v%llu (%zu bytes @ %p) [previous] ===%s\n",
               color(COLOR_INFO), cell->name, cell->arity, (unsigned long long)cell->history[i].version,
               cell->history[i].code_length, (void *)cell->history[i].code, color_end());
        show_source(rt, cell->history[i].ast);
    }
    printf("%s=== %s/%d v%llu (%zu bytes @ %p) [live%s] ===%s\n",
           color(COLOR_INFO), cell->name, cell->arity, (unsigned long long)cell->version,
           cell->code_length, (void *)cell->code,
           cell->raw_patched ? ", raw-patched" : "", color_end());
    show_source(rt, cell->ast);
    fflush(stdout);
}

/* Runs machine code from outside any function, once, and gives its value. */
static bool run_top_code(Runtime *rt, TopCode code, int64_t *result_out, char *error, size_t error_size) {
    TopCode *outer = rt->top;
    push_top_code(rt, code);
    /* The bytes become a function here: a pointer to a function that takes nothing and gives a word. The detour through uintptr_t is there
     * because standard C has no cast from an address of data to one of a function; from a number it's allowed. */
    typedef int64_t (*ThunkFunction)(void);
    ThunkFunction function = (ThunkFunction)(uintptr_t)code.code;
    bool ok = call_native_guarded(rt, function, result_out, error, error_size);
    pop_top_code(rt, outer);
    return ok;
}

/* Compiles one piece of code outside any function (a "thunk"), runs it once, and gives its value. */
bool rt_eval_expr(Runtime *rt, Expr *expr, int64_t *result_out, char *error, size_t error_size) {
    TopCode code = { .file = rt->source ? rt->source->shown : NULL };
    if (!codegen_compile_thunk(rt, expr, &code.code, &code.length, &code.insns, &code.insn_count, error, error_size)) return false;
    return run_top_code(rt, code, result_out, error, error_size);
}

/* Compiles the functions of a program (and takes them out of it). */
bool rt_define_functions(Runtime *rt, Program *program, char *error, size_t error_size) {
    for (size_t i = 0; i < program->def_count; i++) {
        if (!rt_get_or_create_cell(rt, program->defs[i]->name, program->defs[i]->param_count)) {
            snprintf(error, error_size, "cannot map memory for %s", program->defs[i]->name);
            return false;
        }
    }
    for (size_t i = 0; i < program->def_count; i++) {
        FnDef *fn = program->defs[i];
        program->defs[i] = NULL;
        if (!rt_define_and_compile(rt, fn, error, error_size)) return false;
    }
    return true;
}

/* main() can be in a module too. module_main (EDIT_MAX_NAME long) gets it, or stays empty. */
static bool find_module_main(const Program *program, char *module_main, char *error, size_t error_size) {
    module_main[0] = '\0';
    for (size_t i = 0; i < program->def_count && program->top_stmts.count == 0; i++) {
        const char *name = program->defs[i]->name, *point = strrchr(name, '.');
        if (program->defs[i]->param_count != 0 || !point || strcmp(point, ".main") != 0) continue;
        if (*module_main) { snprintf(error, error_size, "%s and %s are both a main(): add a line that calls the one to start with", module_main, name); return false; }
        snprintf(module_main, EDIT_MAX_NAME, "%s", name);
    }
    return true;
}

/* Makes one block of a program's top-level lines. It borrows them, so the program still has to free them. */
static void as_block(Expr *block, const Program *program) {
    memset(block, 0, sizeof(*block));
    block->kind = EXPR_BLOCK;
    block->as.block.stmts = program->top_stmts;
}

/* Compiles a file and doesn't run it, for --build: rt->image collects the machine code. shown: its name in error messages, or NULL for the
 * program itself. path: what its __file__ will be. */
bool rt_compile_program(Runtime *rt, Program *program, const char *shown, const char *path, char *error, size_t error_size) {
    if (!shown) {
        char module_main[EDIT_MAX_NAME];
        if (!find_module_main(program, module_main, error, error_size)) return false;
        image_set_main(rt, module_main);
    }
    for (size_t i = 0; i < program->def_count; i++) {
        program->defs[i]->file = shown;
        program->defs[i]->path = path;
    }
    SourceFile source = { .path = path, .shown = shown, .full = path, .outer = rt->source };
    rt->source = &source;
    bool ok = rt_define_functions(rt, program, error, error_size);
    if (ok && program->top_stmts.count > 0) {
        Expr block;
        as_block(&block, program);
        const uint8_t *code = NULL;
        size_t length = 0, insn_count = 0;
        InsnInfo *insns = NULL;
        ok = codegen_compile_thunk(rt, &block, &code, &length, &insns, &insn_count, error, error_size);
        free(insns);
    }
    rt->source = source.outer;
    return ok;
}

/* A program without top-level lines starts with main(), or with the main() of a module. Without one of those, nothing happens. */
static bool run_main(Runtime *rt, const char *module_main, int64_t *result, char *error, size_t error_size) {
    CodeCell *main_cell = rt_find_cell(rt, "main", 0);
    if ((!main_cell || !main_cell->code) && *module_main) main_cell = rt_find_cell(rt, module_main, 0);
    if (!main_cell || !main_cell->code) return true;
    typedef int64_t (*MainFunction)(void);
    MainFunction main_function = (MainFunction)(uintptr_t)main_cell->trampoline;
    return call_native_guarded(rt, main_function, result, error, error_size);
}

/* Runs a parsed program: first all its functions are compiled, so their order doesn't matter, then its top-level lines run. */
bool rt_run_program(Runtime *rt, Program *program, int64_t *last_value, char *error, size_t error_size) {
    char module_main[EDIT_MAX_NAME];
    if (!find_module_main(program, module_main, error, error_size)) return false;
    if (!rt_define_functions(rt, program, error, error_size)) return false;
    int64_t result = 0;
    if (program->top_stmts.count > 0) {
        Expr block;
        as_block(&block, program);
        if (!rt_eval_expr(rt, &block, &result, error, error_size)) return false;
    } else if (!run_main(rt, module_main, &result, error, error_size)) return false;
    if (last_value) *last_value = result;
    return true;
}

/* The same for a file that --build put in this program: its machine code is there already. */
static bool run_built_file(Runtime *rt, const SourceFile *source, int64_t *last_value, char *error, size_t error_size) {
    TopCode code = { .file = source->shown };
    int64_t result = 0;
    if (!image_define_functions(rt, source->built, error, error_size) || !image_top_code(rt, source->built, &code, error, error_size)) return false;
    bool ok = code.code ? run_top_code(rt, code, &result, error, error_size) : run_main(rt, image_module_main(), &result, error, error_size);
    if (ok && last_value) *last_value = result;
    return ok;
}

/* ---------- Source files ---------- */

/* How many lines a text has. */
static size_t count_lines(const char *text) {
    size_t lines = 0;
    for (; *text; text++) if (*text == '\n') lines++;
    return lines;
}

/* The path from the root folder, without "." and ".." parts. Links stay as they are. */
const char *rt_full_path(Runtime *rt, const char *path) {
    char folder[4096] = "";
    if (path[0] != '/' && !getcwd(folder, sizeof(folder))) return (const char *)(uintptr_t)rt_intern_string(rt, path);
    char *full = malloc(strlen(folder) + strlen(path) + 3);
    if (!full) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    sprintf(full, "%s/%s/", folder, path);
    size_t length = 0;
    for (const char *part = full + 1; *part;) {   /* what's kept is never longer than what was read */
        size_t size = strcspn(part, "/");
        if (size == 2 && part[0] == '.' && part[1] == '.') { while (length > 0 && full[--length] != '/') { } }
        else if (size > 0 && !(size == 1 && part[0] == '.')) {
            full[length] = '/';
            memmove(full + length + 1, part, size);
            length += 1 + size;
        }
        part += size;
        if (*part) part++;
    }
    full[length] = '\0';
    const char *kept = (const char *)(uintptr_t)rt_intern_string(rt, length ? full : "/");
    free(full);
    return kept;
}

/* The value of __line__, __file__ and the like. Most are known when the code is compiled, and become plain numbers or texts in it. */
int64_t rt_special_value(Runtime *rt, const char *name, const char *path, const char *function, int line) {
    if (strcmp(name, "__line__") == 0) return line;
    if (strcmp(name, "__function__") == 0) return function ? rt_intern_string(rt, function) : 0;
    if (strcmp(name, "__version__") == 0) return rt_intern_string(rt, EDIT_VERSION);
    if (strcmp(name, "__loaded__") == 0) return rt->loaded;
    /* --build: the program can run on another computer than this one, so it looks these up when it starts */
    if (rt->image && strcmp(name, "__file__") != 0) return image_special_text(rt, name);
    if (strcmp(name, "__machine__") == 0) return rt_intern_string(rt, EDIT_MACHINE_NAME);
    const Location *location = find_location(name);
    if (location) return rt_intern_string(rt, location_path(location));
    return path ? rt_intern_string(rt, path) : 0;
}

/* Asks each time: a program can go to another folder with a system call. */
int64_t rt_current_folder(Runtime *rt) {
    char folder[4096];
    return getcwd(folder, sizeof(folder)) ? rt_intern_string(rt, folder) : 0;
}

/* __debug__: the last error, or 0. */
int64_t rt_debug_text(Runtime *rt) {
    return rt->debug_text ? (int64_t)(uintptr_t)rt->debug_text : 0;
}

#define MOST_DEBUG_LINES 1000

/* __debug__length__ = n */
int64_t rt_set_debug_length(Runtime *rt, int64_t lines) {
    char what[100] = "";
    if (rt_is_text(lines)) snprintf(what, sizeof(what), "a text");
    else if (lines < 1 || lines > MOST_DEBUG_LINES) snprintf(what, sizeof(what), "%lld", (long long)lines);
    if (*what) builtin_error(rt, __builtin_return_address(0), "__debug__length__ is a number of lines from 1 to %d, and this is %s", MOST_DEBUG_LINES, what);
    else rt->debug_length = lines;
    return lines;
}

/* Keep the last __debug__length__ lines of an error, for __debug__. */
void rt_set_debug(Runtime *rt, const char *text) {
    if (!text) return;
    /* What was typed comes first and "last error:" is always there: the bare message, printed
     * later, looks like a new error in the line that prints it. */
    char *all = NULL;
    size_t size = 0;
    FILE *out = open_memstream(&all, &size);
    if (!out) return;
    if (rt->debug_input) {
        const char *input = rt->debug_input;
        size_t length = strlen(input);
        while (length > 0 && isspace((unsigned char)input[length - 1])) length--;
        if (rt->debug_number) fprintf(out, "In [%zu]: ", rt->debug_number);
        else fputs("input: ", out);
        for (size_t i = 0; i < length; i++) {
            fputc(input[i], out);
            if (input[i] == '\n') fputs("   ...: ", out);
        }
        fputc('\n', out);
    }
    fprintf(out, "last error: %s", text);
    fclose(out);

    int64_t cap = rt->debug_length;
    int64_t keep = 1;   /* lines = newlines + 1 */
    for (const char *c = all; *c; c++) if (*c == '\n') keep++;
    const char *start = all;
    for (const char *c = all; *c && keep > cap; c++) if (*c == '\n') { start = c + 1; keep--; }
    rt->debug_text = (char *)(uintptr_t)rt_intern_string(rt, start);
    free(all);
}

/* The text of a file, as new memory. char ** because the answer is a char *, and the function's own answer is already whether it worked.
 * strlen would give the same length, because a file with a 0 byte in it is refused, but here it's known already. */
bool rt_read_text(const char *path, char **text_out, size_t *length_out, char *error, size_t error_size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat information;
    if (fd < 0 || fstat(fd, &information) < 0) {
        snprintf(error, error_size, "%s", strerror(errno));
        if (fd >= 0) close(fd);
        return false;
    }

    size_t capacity = information.st_size > 0 ? (size_t)information.st_size + 1 : 4096;
    size_t length = 0;
    char *text = NULL;
    for (;;) {   /* a pipe reports size 0, so read until the end */
        char *grown = realloc(text, capacity + 1);
        if (!grown) { free(text); close(fd); snprintf(error, error_size, "out of memory"); return false; }
        text = grown;
        ssize_t count = read(fd, text + length, capacity - length);
        if (count < 0) { snprintf(error, error_size, "%s", strerror(errno)); free(text); close(fd); return false; }
        if (count == 0) break;
        length += (size_t)count;
        if (length == capacity) capacity *= 2;
    }
    close(fd);
    text[length] = '\0';
    if (strlen(text) != length) {   /* the rest would be left out without a word */
        snprintf(error, error_size, "line %d: there's a 0 byte here, so this isn't a text file", 1 + (int)count_lines(text));
        free(text);
        return false;
    }
    *text_out = text;
    *length_out = length;
    return true;
}

#define IN_THIS_PROGRAM UINT64_MAX   /* the "device" of a file that --build put in the program */

/* Which file is at this path? Its two numbers, the way Linux tells files apart. For one that --build put in this program there are
 * no such numbers: it gets IN_THIS_PROGRAM and its place in the list, and "inside" gets that too. False: there's no file. */
static bool which_file(Runtime *rt, const char *path, uint64_t *device, uint64_t *inode, size_t *inside, const char **shown) {
    struct stat information;
    size_t number = image_find_file(rt_full_path(rt, path), shown);
    if (inside) *inside = number;
    if (!number && stat(path, &information) != 0) return false;
    *device = number ? IN_THIS_PROGRAM : (uint64_t)information.st_dev;
    *inode = number ? number : (uint64_t)information.st_ino;
    return true;
}

/* Reads and parses a file, and fills in "source" (which file it is). The caller puts it on rt->source. If the file is in this program
 * (source->built), there's nothing to read, and "program" stays empty. */
static bool read_source_file(Runtime *rt, const char *path, SourceFile *source, Program *program, char *error, size_t error_size) {
    const char *full = rt_full_path(rt, path), *shown = path;
    size_t inside = 0;
    uint64_t device = 0, inode = 0;
    memset(program, 0, sizeof(*program));
    size_t length = 0;
    bool there = which_file(rt, path, &device, &inode, &inside, &shown);
    for (const SourceFile *running = rt->source; there && running; running = running->outer) {
        if (running->device != device || running->inode != inode) continue;
        snprintf(error, error_size, "it's already running (it would load itself without end)");
        return false;
    }
    char *text = NULL;
    if (!inside && !rt_read_text(path, &text, &length, error, error_size)) return false;

    source->path = (const char *)(uintptr_t)rt_intern_string(rt, path);
    source->shown = (const char *)(uintptr_t)rt_intern_string(rt, shown);
    source->full = full;
    source->device = device;
    source->inode = inode;
    source->built = inside;
    source->outer = rt->source;
    if (inside) return true;
    bool ok = rt->syntax->parse(text, program, error, error_size);
    free(text);
    return ok;
}

/* Runs a file from outside edit code: the program itself, or the prompt's :load. */
bool rt_run_file(Runtime *rt, const char *path, bool is_program, int64_t *last_value, char *error, size_t error_size) {
    SourceFile source;
    Program program;
    if (!read_source_file(rt, path, &source, &program, error, error_size)) return false;
    if (is_program) source.shown = NULL;   /* its errors start with the file's name anyway */
    for (size_t i = 0; i < program.def_count; i++) {
        program.defs[i]->file = source.shown;
        program.defs[i]->path = source.full;
    }
    rt->source = &source;
    bool ok = source.built ? run_built_file(rt, &source, last_value, error, error_size) : rt_run_program(rt, &program, last_value, error, error_size);
    rt->source = source.outer;
    program_free(&program);
    return ok;
}

/* ---------- Builtins: every argument and result is one 64-bit word ---------- */


/* Whether what was shown last ended in the middle of a line, so the prompt has to start a new one. */
static bool g_line_open = false;

/* Did the last thing printed end in the middle of a line? The prompt then starts a new one. */
bool rt_line_open(void) { return g_line_open; }

/* print(x). As with every rt_builtin_ function here: machine code calls it directly, each argument is one 64-bit word, and so is the
 * result. (long long) is for printf: %lld wants exactly that type, and int64_t is a long on Linux. Both have 64 bits. */
int64_t rt_builtin_print(int64_t value) {
    g_line_open = false;
    printf("%lld\n", (long long)value);
    fflush(stdout);
    return value;
}

/* print_hex(x): the same word, written as hex digits. */
int64_t rt_builtin_print_hex(int64_t value) {
    g_line_open = false;
    printf("0x%llx\n", (unsigned long long)value);
    fflush(stdout);
    return value;
}

/* The word is an address of bytes ending in 0. Address 0 (nil) prints an empty line. */
static bool is_collection(const char *text) {
    HandedKind kind = rt_kind_of((int64_t)(uintptr_t)text);
    return kind == HANDED_LIST || kind == HANDED_MAP || kind == HANDED_FUNCTION;
}

/* A list or func where a text should be. Without this check its inside would be printed as if it were letters. */
static int64_t not_a_text(Runtime *rt, void *return_address, const char *who, const char *text) {
    if (rt_func_value((int64_t)(uintptr_t)text)) {
        builtin_error(rt, return_address, "%s: this is a function, not a text (f.(...) calls it, print_value shows it)", who);
        return 0;
    }
    bool list = rt_kind_of((int64_t)(uintptr_t)text) == HANDED_LIST;
    builtin_error(rt, return_address, "%s: this is a %s, not a text (%s)", who, list ? "list" : "map",
                  strcmp(who, "string_length") != 0 ? "print_value shows it" : list ? "list_length counts its items" : "map_length counts its keys");
    return 0;
}

/* print_string(text). fwrite and not printf("%s"), because a binary can have zeros in it. */
int64_t rt_builtin_print_string(Runtime *rt, const char *text) {
    if (!text) text = "";
    if (g_collection_count > 0 && is_collection(text)) return not_a_text(rt, __builtin_return_address(0), "print_string", text);
    size_t length = text_length(text);
    fwrite(text, 1, length, stdout);
    fputc('\n', stdout);
    g_line_open = false;
    fflush(stdout);
    return (int64_t)length;
}

/* write_string(text): the same, without a new line after it. */
int64_t rt_builtin_write_string(Runtime *rt, const char *text) {
    if (!text) text = "";
    if (g_collection_count > 0 && is_collection(text)) return not_a_text(rt, __builtin_return_address(0), "write_string", text);
    size_t length = text_length(text);
    fwrite(text, 1, length, stdout);
    fflush(stdout);
    if (length > 0) g_line_open = text[length - 1] != '\n';
    return (int64_t)length;
}

/* string_length(text), in bytes. */
int64_t rt_builtin_string_length(Runtime *rt, const char *source) {
    if (g_collection_count > 0 && is_collection(source)) return not_a_text(rt, __builtin_return_address(0), "string_length", source);
    return source ? (int64_t)text_length(source) : 0;
}


/* What's made from a <<...>> is one too. */
static int64_t hand_out_like(const char *a, const char *b, char *made, size_t length) {
    bool bytes = g_bytes_count > 0 && (rt_known_bytes((int64_t)(uintptr_t)a, NULL) || rt_known_bytes((int64_t)(uintptr_t)b, NULL));
    return bytes ? hand_out_bytes(made, length) : hand_out_text(made);
}

/* Results of string builtins are new memory, owned by the program (free(s) when done). */
int64_t rt_builtin_string_concat(const char *left, const char *right) {
    if (!left) left = "";
    if (!right) right = "";
    size_t left_length = text_length(left), right_length = text_length(right);
    char *buffer = take_memory(left_length + right_length + 1);
    memcpy(buffer, left, left_length);
    memcpy(buffer + left_length, right, right_length);
    buffer[left_length + right_length] = '\0';
    return hand_out_like(left, right, buffer, left_length + right_length);
}

/* string_equal(a, b): do they say the same? (== compares addresses.) */
int64_t rt_builtin_string_equal(const char *left, const char *right) {
    if (!left) left = "";
    if (!right) right = "";
    if (g_bytes_count == 0) return strcmp(left, right) == 0;
    size_t length = text_length(left);
    return length == text_length(right) && memcmp(left, right, length) == 0;
}

/* string_byte(text, n): the byte at place n as a number, or -1 past the end. */
int64_t rt_builtin_string_byte(const char *source, int64_t index) {
    if (!source || index < 0) return -1;
    size_t length = text_length(source);
    if ((size_t)index >= length) return -1;
    return (int64_t)(unsigned char)source[index];   /* no sign: byte 0xff would be -1 on x86-64, and that means "past the end" */
}

/* string_slice(text, start, length): a new text. What's past the end is left out, so it's never an error. */
int64_t rt_builtin_string_slice(const char *source, int64_t start, int64_t length) {
    if (!source) source = "";
    size_t total = text_length(source);
    if (start < 0) start = 0;
    size_t take = 0;
    if ((size_t)start < total && length > 0) {
        size_t available = total - (size_t)start;
        take = ((size_t)length < available) ? (size_t)length : available;
    }
    char *buffer = take_memory(take + 1);
    if (take) memcpy(buffer, source + start, take);
    buffer[take] = '\0';
    return hand_out_like(source, source, buffer, take);
}

/* string_contains(text, part): 1 or 0. */
int64_t rt_builtin_string_contains(const char *haystack, const char *needle) {
    if (!haystack || !needle) return 0;
    if (g_bytes_count == 0) return strstr(haystack, needle) != NULL;
    return memmem(haystack, text_length(haystack), needle, text_length(needle)) != NULL;
}

/* integer_to_string(n). */
int64_t rt_builtin_integer_to_string(int64_t number) {
    char text[32];
    snprintf(text, sizeof(text), "%lld", (long long)number);
    return hand_out_text(copy_string(text));
}

/* hex_to_string(n): "0xff". */
int64_t rt_builtin_hex_to_string(int64_t number) {
    char text[32];
    snprintf(text, sizeof(text), "0x%llx", (unsigned long long)number);
    return hand_out_text(copy_string(text));
}

/* ---------- <<...>> ---------- */

/* "bits" and not a number of bytes: a part can be 4 bits long, and the next one starts in the middle of a byte. "bytes" is a char * because
 * the finished binary goes to the program as one, like a text. */
typedef struct { char *bytes; size_t capacity; size_t bits; } BytesBuilder;

/* <<a, b>> becomes: make a builder, add each part, finish it. This makes the builder. */
int64_t rt_bytes_start(void) {
    BytesBuilder *builder = calloc(1, sizeof(BytesBuilder));
    if (!builder) out_of_memory(sizeof(BytesBuilder));
    return (int64_t)(uintptr_t)builder;
}

/* Room for this many more bytes, filled with 0, and for a 0 byte at the end. */
static void bytes_reserve(BytesBuilder *builder, size_t more) {
    size_t used = (builder->bits + 7) / 8, need = used + more + 1;
    if (need <= builder->capacity) return;
    size_t capacity = builder->capacity ? builder->capacity : 16;
    while (capacity < need) capacity *= 2;
    char *next = realloc(builder->bytes, capacity);
    if (!next) { free(builder->bytes); free(builder); out_of_memory(capacity); }
    memset(next + builder->capacity, 0, capacity - builder->capacity);
    builder->bytes = next;
    builder->capacity = capacity;
}

/* Adds one part. "format" says how many bits, and in which order the bytes go (BYTES_ in edit.h). Parts don't have to be whole bytes: <<1::4,
 * 2::4>> is one. */
void rt_bytes_add(Runtime *rt, int64_t address, int64_t value, int64_t format) {
    BytesBuilder *builder = (BytesBuilder *)(uintptr_t)address;
    if (format & BYTES_BINARY) {
        const char *text = value ? (const char *)(uintptr_t)value : "";
        size_t length = text_length(text);
        bytes_reserve(builder, length);
        memcpy(builder->bytes + builder->bits / 8, text, length);
        builder->bits += length * 8;
        return;
    }
    int bits = (int)(format & BYTES_BITS);
    /* <<name>> would quietly keep the lowest byte of an address */
    if (bits <= 32 && value >> 32 != 0 && (rt_is_text(value) || rt_known_text(value))) {
        free(builder->bytes);
        free(builder);
        builtin_error(rt, __builtin_return_address(0), "there's a text in << >>, and %d bits can't hold its address: write ::binary after it, like <<name::binary>>", bits);
        return;
    }
    if ((format & BYTES_FLOAT) && bits == 32) {
        /* The bits of the smaller decimal, not its value: "half = number" would turn 3.5 into 3. No sign, so the upper 32 bits become 0 */
        float number = (float)float_of(value);
        uint32_t half;
        memcpy(&half, &number, sizeof(half));
        value = half;
    }
    bytes_reserve(builder, 8);
    for (int i = 0; i < bits; i++) {   /* the highest bit first */
        int from = format & BYTES_LITTLE ? (i / 8) * 8 + 7 - i % 8 : bits - 1 - i;
        if (((uint64_t)value >> from) & 1) builder->bytes[builder->bits / 8] |= (char)(0x80 >> (builder->bits % 8));
        builder->bits++;
    }
}

/* Finishes it, and hands the binary to the program. */
int64_t rt_bytes_end(int64_t address) {
    BytesBuilder *builder = (BytesBuilder *)(uintptr_t)address;
    bytes_reserve(builder, 0);
    char *bytes = builder->bytes;
    size_t length = builder->bits / 8;
    free(builder);
    return hand_out_bytes(bytes, length);
}

/* string_to_integer(text). The 0 for strtoll means that "0x1f" is read too. */
int64_t rt_builtin_string_to_integer(const char *source) {
    return source ? (int64_t)strtoll(source, NULL, 0) : 0;
}

/* allocate(bytes): zeroed memory; the word returned is its address (0 if bytes <= 0). */
int64_t rt_builtin_allocate(int64_t bytes) {
    if (bytes <= 0) return 0;
    void *memory = calloc(1, (size_t)bytes);
    if (!memory) out_of_memory((size_t)bytes);
    return hand_out(memory);
}

/* Stops edit code with "message, called from ..., line N". return_address: from inside the builtin. */
static void builtin_error(Runtime *rt, void *return_address, const char *format, ...) {
    char message[800];   /* with room for a place behind it, in g_runtime_error */
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    char caller[192];
    if (!describe_code_address(rt, (uintptr_t)return_address - 1, caller, sizeof(caller))) snprintf(caller, sizeof(caller), "unknown code");
    snprintf(g_runtime_error, sizeof(g_runtime_error), "%s, called from %s", message, caller);
    raise_runtime_error();
}

/* Stops the edit program with an error message, written like printf. While edit code runs this doesn't come back: it jumps to the nearest try,
 * or to the end of the program. So free and close things first. "return_address" is a place in the program's machine code, from which the
 * message gets its line. */
void rt_error(Runtime *rt, void *return_address, const char *format, ...) {
    char message[400];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    builtin_error(rt, return_address, "%s", message);
}

/* For the other files: the static functions above, under a name they can use. */
void *rt_take_memory(size_t size) { return take_memory(size); }
int64_t rt_hand_out_like(const char *like, char *text, size_t length) { return hand_out_like(like, like, text, length); }
bool rt_stop_wanted(void) { return g_stop_wanted != 0; }
void rt_line_ended(void) { g_line_open = false; }

/* raise("text"): an error of the program's own */
int64_t rt_builtin_raise(Runtime *rt, int64_t reason) {
    char number[24];
    HandedKind kind = rt_kind_of(reason);
    bool text = kind == HANDED_MEMORY || rt_is_text(reason);
    snprintf(number, sizeof(number), "%lld", (long long)reason);
    free(g_raised);
    g_raised = copy_string(text ? (const char *)(uintptr_t)reason : number);
    builtin_error(rt, __builtin_return_address(0), "%.390s", g_raised);
    return 0;
}

/* ---------- try do ... rescue ... end ---------- */

/* A try starts: remembers what to go back to if there's an error. The machine code calls setjmp on what this gives. */
void *rt_try_begin(Runtime *rt) {
    TryFrame *frame = malloc(sizeof(TryFrame));
    if (!frame) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    frame->top = rt->top;
    frame->source = rt->source;
    frame->outer = g_try;
    frame->trace_depth = trace_depth();
    g_try = frame;
    return frame->jump;
}

/* A try ended without an error. Its value goes through. */
int64_t rt_try_end(int64_t value) {
    TryFrame *frame = g_try;
    g_try = frame->outer;
    free(frame);
    return value;
}

/* An error came back to the setjmp of the innermost try. Gives the message as new text. For Ctrl+C, this and the
 * jump are C code like a builtin: the program stops at the first edit instruction after it. */
int64_t rt_try_caught(Runtime *rt, int jumped) {
    TryFrame *frame = g_try;
    g_try = frame->outer;
    char error[1200];
    describe_error(rt, jumped, error, sizeof(error));
    pop_top_code(rt, frame->top);
    rt->source = frame->source;
    trace_set_depth(frame->trace_depth);
    free(frame);
    rt_set_debug(rt, error);
    char *message = g_raised ? g_raised : copy_string(error);   /* raise("x"): "x" itself, without the place */
    g_raised = NULL;
    g_runtime_error[0] = '\0';
    g_crash_signal = 0;
    return hand_out_text(message);
}

/* free(address): gives back memory from allocate, a string builtin, read_file, ... (0 is fine, and does nothing). */
int64_t rt_builtin_free(Runtime *rt, int64_t address) {
    if (address == 0) return 0;
    const HandedOut *entry = find_handed_out(address);
    if (entry && entry->owned) {
        builtin_error(rt, __builtin_return_address(0), "free: this text is a key of a map (map_remove takes it out)");
        return 0;
    }
    HandedKind kind = entry ? entry->kind : HANDED_NONE;
    if (kind == HANDED_FUNCTION) {   /* one without outside variables is only code, and stays */
        if (rt_func_release(rt, rt_func_value(address))) rt_take_back(address);
        return 0;
    }
    if (kind == HANDED_LIST || kind == HANDED_MAP) rt_collection_release(kind, (void *)(uintptr_t)address);
    if (kind == HANDED_LITERAL || !rt_take_back(address)) {
        builtin_error(rt, __builtin_return_address(0), "free(0x%llx): that memory is already free, or edit never handed it out",
                      (unsigned long long)address);
        return 0;
    }
    free((void *)(uintptr_t)address);
    return 0;
}

/* ---------- The program: its arguments, its end, and other files ---------- */

/* argument(0) is the first word after the file name on the command line, as text; 0 (nil) past the last one. */
int64_t rt_builtin_argument(Runtime *rt, int64_t index) {
    if (index < 0 || index >= rt->argument_count) return 0;
    return rt_hand_out(rt->arguments[index], HANDED_LITERAL, 0);   /* a text of the program's own, that free refuses */
}

/* argument_count(): how many words were behind the file name. */
int64_t rt_builtin_argument_count(Runtime *rt) { return rt->argument_count; }

/* exit(code): ends the program. At the prompt, that's edit_lang itself only when exit was typed there: when a
 * file or a function calls it, that program stops and the prompt goes on, past any rescue. Linux keeps only the low 8 bits, so 256 would turn into 0, "it worked". */
int64_t rt_builtin_exit(Runtime *rt, int64_t code) {
    if (code < 0 || code > 255) {
        builtin_error(rt, __builtin_return_address(0), "exit(%lld): the code goes from 0 to 255", (long long)code);
        return 0;
    }
    fflush(NULL);
    if (rt->at_prompt && (rt->source || rt_cell_at(rt, (uintptr_t)__builtin_return_address(0)))) {
        rt->exit_code = (int)code;
        g_in_native = 0;
        siglongjmp(g_edit_jump, JUMPED_EXIT);
    }
    exit((int)code);
}

/* Is this a file that load_file or import has run already, or one that is running now? (Two paths can lead to one file. Its
 * device and inode numbers are what Linux itself knows it by.) */
static bool file_was_loaded(Runtime *rt, uint64_t device, uint64_t inode) {
    for (const SourceFile *running = rt->source; running; running = running->outer) if (running->device == device && running->inode == inode) return true;
    for (size_t i = 0; i < rt->loaded_file_count; i++) if (rt->loaded_files[i].device == device && rt->loaded_files[i].inode == inode) return true;
    return false;
}

/* Notes that a file was run. Files are told apart by their number on the disk (device and inode), not by their path: one file can have many
 * paths. */
static void remember_loaded_file(Runtime *rt, uint64_t device, uint64_t inode) {
    if (file_was_loaded(rt, device, inode)) return;
    rt->loaded_files = realloc(rt->loaded_files, (rt->loaded_file_count + 1) * sizeof(*rt->loaded_files));
    if (!rt->loaded_files) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    rt->loaded_files[rt->loaded_file_count].device = device;
    rt->loaded_files[rt->loaded_file_count++].inode = inode;
}

/* Runs another file here and now: defines its functions (over any with the same name and arity, as rewrite does), then runs its
 * top-level code. Gives that code's last value (0 if there's none). load_file and import both come here; "what" is how the program
 * wrote it, for errors: load_file("lists.edit"). */
static int64_t run_other_file(Runtime *rt, void *return_address, const char *what, const char *path) {
    char error[256];
    SourceFile source;
    Program program;
    if (!read_source_file(rt, path, &source, &program, error, sizeof(error))) {
        builtin_error(rt, return_address, "%s: %s", what, error);
        return 0;
    }
    rt->source = &source;   /* if an error jumps out of here, call_native_guarded puts the old one back */
    bool ok = !source.built || image_define_functions(rt, source.built, error, sizeof(error));
    for (size_t i = 0; i < program.def_count && ok; i++) {
        FnDef *fn = program.defs[i];
        program.defs[i] = NULL;
        fn->file = source.shown;
        fn->path = source.full;
        ok = rt_define_and_compile(rt, fn, error, sizeof(error));
    }
    TopCode code = { .file = source.shown };
    if (ok && source.built) ok = image_top_code(rt, source.built, &code, error, sizeof(error));
    if (ok && program.top_stmts.count > 0) {
        Expr block;
        memset(&block, 0, sizeof(block));
        block.kind = EXPR_BLOCK;
        block.as.block.stmts = program.top_stmts;
        ok = codegen_compile_thunk(rt, &block, &code.code, &code.length, &code.insns, &code.insn_count, error, sizeof(error));
    }
    program_free(&program);
    if (!ok) {
        builtin_error(rt, return_address, "%s: %s", what, error);
        return 0;
    }

    int64_t value = 0;
    if (code.code) {
        TopCode *outer = rt->top;
        push_top_code(rt, code);
        typedef int64_t (*ThunkFunction)(void);
        value = ((ThunkFunction)(uintptr_t)code.code)();
        pop_top_code(rt, outer);
    }
    rt->source = source.outer;
    remember_loaded_file(rt, source.device, source.inode);   /* only now: a file that stopped with an error can be imported again */
    return value;
}

/* load_file(path): runs it every time. A relative path starts from the folder of the file that is running, or from the current one
 * at the prompt. */
int64_t rt_builtin_load_file(Runtime *rt, const char *path) {
    void *return_address = __builtin_return_address(0);
    char full[4096], what[160];
    const char *folder_end = rt->source ? strrchr(rt->source->path, '/') : NULL;
    int folder_length = path && path[0] != '/' && folder_end ? (int)(folder_end - rt->source->path) + 1 : 0;
    int length = snprintf(full, sizeof(full), "%.*s%s", folder_length, folder_length ? rt->source->path : "", path ? path : "");
    if (length < 0 || (size_t)length >= sizeof(full)) {
        builtin_error(rt, return_address, "load_file: the path is too long (%d characters)", length);
        return 0;
    }
    snprintf(what, sizeof(what), "load_file(\"%.120s\")", full);
    return run_other_file(rt, return_address, what, full);
}

/* import money: finds the package (packages.c), and runs its file, but only the first time. So ten files can all import the same
 * package, and two packages can import each other. Gives nil: a package is there for its functions, not for a value. */
int64_t rt_builtin_import(Runtime *rt, const char *name) {
    void *return_address = __builtin_return_address(0);
    char error[1000], what[160];
    PackageFile found;
    const SourceFile *program = rt->source;   /* the outermost file: the program that was started */
    while (program && program->outer) program = program->outer;
    snprintf(what, sizeof(what), "import %.120s", name);
    if (!find_package(rt, name, rt->source ? rt->source->full : NULL, program ? program->full : NULL, &found, error, sizeof(error))) {
        builtin_error(rt, return_address, "%s: %s", what, error);
        return 0;
    }
    uint64_t device, inode;
    if (which_file(rt, found.path, &device, &inode, NULL, NULL) && file_was_loaded(rt, device, inode)) return 0;
    run_other_file(rt, return_address, what, found.path);
    return 0;
}

/* ---------- Files, devices and system calls ----------
 * Words only, like the kernel: these return a number, and a failure is a negative
 * error code (-2 is "no such file"); error_text(code) says what it means.
 * read_file and map_file give back an address, so they stop with an error instead. */

/* system_call(number, a, b, c, d, e): the raw Linux system call. The kernel takes its
 * arguments in rdi, rsi, rdx, r10, r8 (and r9), and returns -errno on failure. */
int64_t rt_builtin_system_call(int64_t number, int64_t a, int64_t b, int64_t c, int64_t d, int64_t e) {
#if defined(__aarch64__)
    /* ARM64: the number goes in x8, the arguments in x0..x4, and svc #0 calls the kernel.
     * The numbers differ from x86-64's (getpid is 172 here, 39 there). */
    register int64_t call_number __asm__("x8") = number;
    register int64_t first __asm__("x0") = a;
    register int64_t second __asm__("x1") = b;
    register int64_t third __asm__("x2") = c;
    register int64_t fourth __asm__("x3") = d;
    register int64_t fifth __asm__("x4") = e;
    __asm__ volatile ("svc #0"
                      : "+r"(first)
                      : "r"(call_number), "r"(second), "r"(third), "r"(fourth), "r"(fifth)
                      : "memory");
    return first;
#else
    /* "register ... __asm__" ties a variable to one register. The other four have a letter for that ("D" is rdi), and r10 and r8 don't. */
    register int64_t fourth __asm__("r10") = d;
    register int64_t fifth __asm__("r8") = e;
    int64_t result;
    __asm__ volatile ("syscall"
                      : "=a"(result)
                      : "a"(number), "D"(a), "S"(b), "d"(c), "r"(fourth), "r"(fifth)
                      : "rcx", "r11", "memory");
    return result;
#endif
}

/* Is this the word :read, for example? Equal texts have one address (rt_intern_string), so comparing two numbers does it. */
static bool word_is_atom(Runtime *rt, int64_t word, const char *name) {
    return word == rt_intern_string(rt, name);
}

/* What went wrong, as a negative number: -2 for ENOENT ("no such file"). Linux does it this way itself; error_text(n) turns it into words. */
static int64_t failure(void) { return -(int64_t)errno; }

/* A program gives a whole word as the number of an open file, and Linux takes an int. A word that doesn't fit becomes -1, which is never
 * open, so Linux answers "Bad file descriptor". Cutting it off instead would make a different, perhaps open file of it: 4294967297 would
 * be 1, the screen. */
static int file_number(int64_t fd) { return fd >= 0 && fd <= INT_MAX ? (int)fd : -1; }

/* open(path, mode): mode is :read, :write (create or empty it), :append, :read_write,
 * or a raw number of O_* flags. Gives the file descriptor. */
int64_t rt_builtin_open(Runtime *rt, const char *path, int64_t mode) {
    if (!path) return -EFAULT;
    int flags;
    if      (word_is_atom(rt, mode, "read"))       flags = O_RDONLY;
    else if (word_is_atom(rt, mode, "write"))      flags = O_WRONLY | O_CREAT | O_TRUNC;
    else if (word_is_atom(rt, mode, "append"))     flags = O_WRONLY | O_CREAT | O_APPEND;
    else if (word_is_atom(rt, mode, "read_write")) flags = O_RDWR | O_NOCTTY;
    else if (mode < 0 || mode > INT_MAX)           return -EINVAL;   /* another :word, or a number that isn't one of flags */
    else                                           flags = (int)mode;
    int fd = open(path, flags | O_CLOEXEC, 0644);
    return fd < 0 ? failure() : fd;
}

/* read(fd, address, length): straight to Linux. It may give fewer bytes than wanted, and 0 at the end. */
int64_t rt_builtin_read(int64_t fd, int64_t buffer, int64_t length) {
    if (length < 0) return -EINVAL;
    ssize_t count = read(file_number(fd), (void *)(uintptr_t)buffer, (size_t)length);
    return count < 0 ? failure() : count;
}

/* write(fd, address, length). */
int64_t rt_builtin_write(int64_t fd, int64_t buffer, int64_t length) {
    if (length < 0) return -EINVAL;
    ssize_t count = write(file_number(fd), (const void *)(uintptr_t)buffer, (size_t)length);
    if (count > 0 && (fd == STDOUT_FILENO || fd == STDERR_FILENO)) g_line_open = ((const char *)(uintptr_t)buffer)[count - 1] != '\n';
    return count < 0 ? failure() : count;
}

/* close(fd). If the connection was an encrypted one, what belongs to that goes too. */
int64_t rt_builtin_close(int64_t fd) {
    tls_end(fd, false);
    return close(file_number(fd)) < 0 ? failure() : 0;
}

/* seek(fd, offset, from): from is :start, :current or :end. Gives the new position. */
int64_t rt_builtin_seek(Runtime *rt, int64_t fd, int64_t offset, int64_t from) {
    int whence;
    if      (word_is_atom(rt, from, "start"))   whence = SEEK_SET;
    else if (word_is_atom(rt, from, "current")) whence = SEEK_CUR;
    else if (word_is_atom(rt, from, "end"))     whence = SEEK_END;
    else                                        whence = from >= 0 && from <= INT_MAX ? (int)from : -1;   /* Linux refuses -1 */
    off_t position = lseek(file_number(fd), (off_t)offset, whence);
    return position < 0 ? failure() : (int64_t)position;
}

/* ioctl(fd, request, argument): the settings of a device. What they mean depends on the device. The request is an unsigned long because
 * glibc declares it so: its bits say which device, which command and how many bytes. The argument is an address or a number, as the device
 * wants; Linux gets the same 64 bits either way. */
int64_t rt_builtin_ioctl(int64_t fd, int64_t request, int64_t argument) {
    int result = ioctl(file_number(fd), (unsigned long)request, (void *)(uintptr_t)argument);
    return result < 0 ? failure() : result;
}

/* file_size(path), or a negative number. */
int64_t rt_builtin_file_size(const char *path) {
    struct stat information;
    if (!path) return -EFAULT;
    if (stat(path, &information) < 0) return failure();
    return (int64_t)information.st_size;
}

/* An error that names the file and says what Linux said. */
static void io_error(const char *what, const char *path) {
    snprintf(g_runtime_error, sizeof(g_runtime_error), "%s(\"%s\"): %s", what, path ? path : "", strerror(errno));
    raise_runtime_error();
}

/* read_file(path): the whole file in new memory (one extra 0 byte at the end, so text
 * works with print_string). free(address) gives it back; file_size(path) is its length. */
int64_t rt_builtin_read_file(const char *path) {
    int fd = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) { io_error("read_file", path); return 0; }
    struct stat information;
    if (fstat(fd, &information) < 0) { int saved = errno; close(fd); errno = saved; io_error("read_file", path); return 0; }
    size_t capacity = information.st_size > 0 ? (size_t)information.st_size : 4096;
    size_t length = 0;
    uint8_t *buffer = malloc(capacity + 1);
    if (!buffer) { fprintf(stderr, "edit: out of memory (read_file)\n"); exit(1); }
    for (;;) {   /* files in /proc and /sys report size 0, so read until the end */
        if (length == capacity) {
            capacity *= 2;
            uint8_t *grown = realloc(buffer, capacity + 1);
            if (!grown) { fprintf(stderr, "edit: out of memory (read_file)\n"); exit(1); }
            buffer = grown;
        }
        ssize_t count = read(fd, buffer + length, capacity - length);
        if (count < 0) { int saved = errno; free(buffer); close(fd); errno = saved; io_error("read_file", path); return 0; }
        if (count == 0) break;
        length += (size_t)count;
    }
    close(fd);
    buffer[length] = 0;
    return hand_out_read((char *)buffer, length);
}

/* write_file(path, address, length): creates or replaces the file. Gives the bytes written. */
static int64_t save_file(const char *path, int64_t buffer, int64_t length, int how) {
    if (!path) return -EFAULT;
    if (length < 0) return -EINVAL;
    int fd = open(path, O_WRONLY | O_CREAT | how | O_CLOEXEC, 0644);
    if (fd < 0) return failure();
    size_t done = 0;
    while (done < (size_t)length) {
        ssize_t count = write(fd, (const uint8_t *)(uintptr_t)buffer + done, (size_t)length - done);
        if (count < 0) { int64_t code = failure(); close(fd); return code; }
        done += (size_t)count;
    }
    close(fd);
    return (int64_t)done;
}

/* map_file(path, offset, length): the file's bytes mapped straight into memory, shared,
 * so a store changes the file (or the device). Read-only if the file can't be written.
 * length 0 means "to the end of the file". unmap(address, length) lets go. */
int64_t rt_builtin_map_file(const char *path, int64_t offset, int64_t length) {
    if (!path) { errno = EFAULT; io_error("map_file", path); return 0; }
    int protection = PROT_READ | PROT_WRITE;
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) { protection = PROT_READ; fd = open(path, O_RDONLY | O_CLOEXEC); }
    if (fd < 0) { io_error("map_file", path); return 0; }
    if (length == 0) {
        struct stat information;
        if (fstat(fd, &information) < 0 || information.st_size <= offset) {
            close(fd);
            snprintf(g_runtime_error, sizeof(g_runtime_error),
                     "map_file(\"%s\"): give a length (the file is empty past offset %lld, or is a device)", path, (long long)offset);
            raise_runtime_error();
            return 0;
        }
        length = information.st_size - offset;
    }
    void *address = mmap(NULL, (size_t)length, protection, MAP_SHARED, fd, (off_t)offset);
    int saved = errno;
    close(fd);
    if (address == MAP_FAILED) { errno = saved; io_error("map_file", path); return 0; }
    return (int64_t)(uintptr_t)address;
}

/* unmap(address, length): gives back what map_file or map_memory gave. */
int64_t rt_builtin_unmap(int64_t address, int64_t length) {
    return munmap((void *)(uintptr_t)address, (size_t)length) < 0 ? failure() : 0;
}

/* write_file(path, address, length) and append_file. O_TRUNC empties the file first, O_APPEND writes behind what's there. */
int64_t rt_builtin_write_file(const char *path, int64_t buffer, int64_t length)  { return save_file(path, buffer, length, O_TRUNC); }
int64_t rt_builtin_append_file(const char *path, int64_t buffer, int64_t length) { return save_file(path, buffer, length, O_APPEND); }

/* The whole text, or the whole binary */
static int64_t save_text(Runtime *rt, void *caller, const char *who, const char *path, int64_t text, int how) {
    if (rt_is_text(text)) return save_file(path, text, (int64_t)text_length((const char *)(uintptr_t)text), how);
    builtin_error(rt, caller, "%s(path, text) saves a text, and this isn't one (%s(path, address, length) saves what's in memory)", who, who);
    return 0;
}

/* The same with a text, whose length is known. */
int64_t rt_builtin_write_file_text(Runtime *rt, const char *path, int64_t text)  { return save_text(rt, __builtin_return_address(0), "write_file", path, text, O_TRUNC); }
int64_t rt_builtin_append_file_text(Runtime *rt, const char *path, int64_t text) { return save_text(rt, __builtin_return_address(0), "append_file", path, text, O_APPEND); }

/* file_exists(path). */
int64_t rt_builtin_file_exists(const char *path) { return path && access(path, F_OK) == 0; }
/* A file, or a folder with nothing in it */
int64_t rt_builtin_delete_file(const char *path) { return !path ? -EFAULT : remove(path) < 0 ? failure() : 0; }

/* rename_file(old, new). If "new" is there already, it's replaced. */
int64_t rt_builtin_rename_file(const char *path, const char *new_path) { return !path || !new_path ? -EFAULT : rename(path, new_path) < 0 ? failure() : 0; }

/* make_folder(path). */
int64_t rt_builtin_make_folder(const char *path) { return !path ? -EFAULT : mkdir(path, 0755) < 0 ? failure() : 0; }

/* error_text(code): what a negative result means, as new text ("No such file or directory"). */
int64_t rt_builtin_error_text(int64_t code) {
    if (code < -INT_MAX || code > INT_MAX) {   /* not a number of an error: it would be cut off, and the text would be about another one */
        char text[48];
        snprintf(text, sizeof(text), "Unknown error %lld", (long long)code);
        return hand_out_text(copy_string(text));
    }
    return hand_out_text(copy_string(strerror(code < 0 ? (int)-code : (int)code)));
}

/* bits(value, start, count): count bits of value starting at bit start, as an unsigned number. */
int64_t rt_builtin_bits(int64_t value, int64_t start, int64_t count) {
    if (start < 0 || start > 63 || count <= 0) return 0;
    uint64_t shifted = (uint64_t)value >> start;   /* without a sign, or >> would shift in ones for a negative number */
    if (count >= 64) return (int64_t)shifted;
    return (int64_t)(shifted & ((1ULL << count) - 1));   /* 1ULL has 64 bits. A plain 1 has 32, and can't be shifted so far */
}

/* hex_dump(address, length): like xxd: offset, 16 bytes in hex, and the printable ones as text.
 * With a third argument the offsets start there: the address the bytes have in their own machine. */
int64_t rt_builtin_hex_dump(int64_t address, int64_t length) { return rt_builtin_hex_dump_from(address, length, 0); }

/* hex_dump(address, length, shown): 16 bytes in a line, first as hex and then as letters. */
int64_t rt_builtin_hex_dump_from(int64_t address, int64_t length, int64_t shown) {
    const uint8_t *bytes = (const uint8_t *)(uintptr_t)address;
    for (int64_t line = 0; line < length; line += 16) {
        printf("%08llx: ", (unsigned long long)(shown + line));
        for (int64_t i = 0; i < 16; i++) {
            if (line + i < length) printf("%02x", bytes[line + i]);
            else                   printf("  ");
            if (i % 2 == 1) putchar(' ');
        }
        putchar(' ');
        for (int64_t i = 0; i < 16 && line + i < length; i++) {
            uint8_t byte = bytes[line + i];
            putchar(byte >= 0x20 && byte < 0x7f ? byte : '.');
        }
        putchar('\n');
    }
    fflush(stdout);
    return length;
}

/* tcp_listen(host, port): opens a port, and gives its number for tcp_accept. SO_REUSEADDR lets a server start again right after it ended. */
int64_t rt_builtin_tcp_listen(const char *host, int64_t port) {
    if (port < 0 || port > 65535) return -1;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int option = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &option, sizeof(option));

    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    if (!host || host[0] == '\0' || strcmp(host, "0.0.0.0") == 0) address.sin_addr.s_addr = htonl(INADDR_ANY);
    else if (inet_pton(AF_INET, host, &address.sin_addr) != 1) { close(fd); return -1; }

    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 || listen(fd, 16) < 0) {
        close(fd); return -1;
    }
    return (int64_t)fd;
}

/* tcp_accept(server): waits until someone connects. */
int64_t rt_builtin_tcp_accept(int64_t server_fd) {
    if (server_fd < 0) return -1;
    int client_fd = accept4(file_number(server_fd), NULL, NULL, SOCK_CLOEXEC);
    return client_fd < 0 ? -1 : (int64_t)client_fd;
}

/* tcp_connect(host, port). */
int64_t rt_builtin_tcp_connect(const char *host, int64_t port) {
    if (!host || port < 1 || port > 65535) return -1;
    /* A numeric address connects straight away. Only a name needs looking up, which on Android goes
     * through the system's resolver over a local socket (which melbox refuses). */
    struct sockaddr_in numeric;
    memset(&numeric, 0, sizeof(numeric));
    numeric.sin_family = AF_INET;
    numeric.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &numeric.sin_addr) == 1) {
        int direct = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (direct < 0) return -1;
        if (connect(direct, (struct sockaddr *)&numeric, sizeof(numeric)) == 0) return (int64_t)direct;
        close(direct);
        return -1;
    }
    char port_text[16];
    snprintf(port_text, sizeof(port_text), "%lld", (long long)port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *found = NULL;
    if (getaddrinfo(host, port_text, &hints, &found) != 0) return -1;

    int fd = -1;
    for (struct addrinfo *entry = found; entry != NULL; entry = entry->ai_next) {
        fd = socket(entry->ai_family, entry->ai_socktype | SOCK_CLOEXEC, entry->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, entry->ai_addr, entry->ai_addrlen) == 0) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(found);
    return (int64_t)fd;
}

/* tcp_send(connection, text). Linux may take only a part at a time, so it goes on until everything is sent. */
int64_t rt_builtin_tcp_send(int64_t fd, const char *data) {
    if (fd < 0 || !data) return -1;
    size_t length = text_length(data), sent = 0;
    if (tls_is_open(fd)) return tls_write(fd, data, length) ? (int64_t)length : -1;
    while (sent < length) {
        ssize_t count = send(file_number(fd), data + sent, length - sent, MSG_NOSIGNAL);
        if (count < 0) { if (errno == EINTR) continue; return -1; }
        sent += (size_t)count;
    }
    return (int64_t)sent;
}

/* tcp_recv(connection, most): what has arrived, as a new text. An empty text means that the other side closed. */
int64_t rt_builtin_tcp_recv(int64_t fd, int64_t max_bytes) {
    if (fd < 0 || max_bytes <= 0) return hand_out_text(copy_string(""));
    if (max_bytes > 65536) max_bytes = 65536;
    char *buffer = take_memory((size_t)max_bytes + 1);
    ssize_t count;
    if (tls_is_open(fd)) count = tls_read(fd, buffer, (size_t)max_bytes);
    else do { count = recv(file_number(fd), buffer, (size_t)max_bytes, 0); } while (count < 0 && errno == EINTR);
    if (count < 0) count = 0;
    buffer[count] = '\0';
    return hand_out_read(buffer, (size_t)count);
}

/* tcp_close(connection). */
int64_t rt_builtin_tcp_close(int64_t fd) {
    if (fd < 0) return -1;
    tls_end(fd, true);
    return close(file_number(fd)) == 0 ? 0 : -1;
}

/* Finds the function for inspect_asm(:name) and the like. If it isn't there it says so and gives NULL. */
static CodeCell *need_cell(Runtime *rt, const char *name, bool need_code) {
    char why[320];
    CodeCell *cell = rt_resolve_cell(rt, name, NULL, why, sizeof(why));
    if (!cell) { complain("%s", why); return NULL; }
    if (need_code && !cell->code) { complain("unknown function :%s", name); return NULL; }
    return cell;
}

/* For builtins that answer 0, -1 or "" when there's no such function: only a name that could
 * mean several functions gets a message. */
static CodeCell *look_up_cell(Runtime *rt, const char *name) {
    char why[320];
    bool ambiguous = false;
    CodeCell *cell = rt_resolve_cell(rt, name, &ambiguous, why, sizeof(why));
    if (ambiguous) complain("%s", why);
    return cell;
}

/* edit's own functions are written in C, but they have machine code too, and that can be looked at like any other. For the
 * inspect functions: true with "own" filled; or a message and "stop" when the name is edit's own and there's nothing to show. */
static bool find_own_code(const char *name, OwnCode *own, bool *stop) {
    char why[320];
    OwnAnswer answer = own_code_find(name, own, why, sizeof(why));
    if (answer == OWN_UNCLEAR) complain("%s", why);
    *stop = answer == OWN_UNCLEAR;
    return answer == OWN_FOUND;
}

/* The same for code_address, read_byte and the like, which answer a number: a mistake stops the program, because a
 * quiet 0 would look like an answer. */
static bool need_own_code(const char *name, OwnCode *own) {
    char why[320];
    OwnAnswer answer = own_code_find(name, own, why, sizeof(why));
    if (answer != OWN_UNCLEAR) return answer == OWN_FOUND;
    snprintf(g_runtime_error, sizeof(g_runtime_error), "%s", why);
    raise_runtime_error();
    return false;
}

/* source(:print): there's no edit code, only the C it was written in */
static void need_not_builtin(Runtime *rt, const char *name) {
    OwnCode own;
    char why[320];
    if (own_code_find(name, &own, why, sizeof(why)) == OWN_NOT) return;
    rt_resolve_cell(rt, name, NULL, why, sizeof(why));
    snprintf(g_runtime_error, sizeof(g_runtime_error), "%s", why);
    raise_runtime_error();
}

/* Machine code as hex digits, 16 bytes in a line. */
static void show_hex(const uint8_t *code, size_t length) {
    for (size_t i = 0; i < length && !rt_stop_wanted(); i += 16) {
        printf("  %s+0x%03zx:%s", color(COLOR_INFO), i, color_end());
        for (size_t j = 0; j < 16 && i + j < length; j++) printf(" %02x", code[i + j]);
        fputc('\n', stdout);
    }
    fflush(stdout);
}

/* Machine code as zeros and ones, 4 bytes in a line. */
static void show_bits(const uint8_t *code, size_t length) {
    for (size_t i = 0; i < length && !rt_stop_wanted(); i += 4) {
        printf("  %s+0x%03zx:%s", color(COLOR_INFO), i, color_end());
        for (size_t j = 0; j < 4 && i + j < length; j++) {
            fputc(' ', stdout);
            print_byte_bits(stdout, code[i + j]);
        }
        fputc('\n', stdout);
    }
    fflush(stdout);
}

/* The line above the code of one of edit's own functions. */
static void show_own_title(const char *what, const OwnCode *own) {
    printf("%s--- %s [%s/%d, one of edit's own, in C, %zu bytes] ---%s\n", color(COLOR_INFO), what, own->builtin->name, own->builtin->arity, own->length, color_end());
}

/* For the builtins that show a source or work with it: an error if it stayed behind when --build made this program. */
static bool need_source(Runtime *rt, void *return_address, const char *who, const CodeCell *cell) {
    if (!cell->ast || !cell->ast->source_missing) return true;
    char why[320];
    explain_missing_source(cell, why, sizeof(why));
    builtin_error(rt, return_address, "%s: %s", who, why);
    return false;
}

/* inspect_ast(:f): the source of the function as it is now, after all changes. If someone changed its bytes directly, the source doesn't know
 * that, and a note says so. */
int64_t rt_builtin_inspect_ast(Runtime *rt, const char *name) {
    CodeCell *cell = need_cell(rt, name, false);
    if (!cell || !need_source(rt, __builtin_return_address(0), "inspect_ast", cell)) return 0;
    printf("%s--- source [%s/%d v%llu%s] ---%s\n", color(COLOR_INFO), cell->name, cell->arity,
           (unsigned long long)cell->version, cell->raw_patched ? ", raw-patched" : "", color_end());
    show_source(rt, cell->ast);
    if (cell->raw_patched) {
        for (size_t i = 0; i < cell->patch_count; i++) {
            printf("  %s# raw patch @ +0x%02zx: 0x%02x -> 0x%02x (%s)%s\n", color(COLOR_COMMENT),
                   cell->patches[i].offset, cell->patches[i].old_byte,
                   cell->patches[i].new_byte, cell->patches[i].note, color_end());
        }
    }
    fflush(stdout);
    return 1;
}

/* inspect_asm(:f): its machine code in the notation of NASM, with the line that each instruction came from. */
int64_t rt_builtin_inspect_asm(Runtime *rt, const char *name) {
    OwnCode own;
    bool stop;
    if (find_own_code(name, &own, &stop)) { own_code_show(&own); return 1; }
    if (stop) return 0;
    CodeCell *cell = need_cell(rt, name, true);
    if (!cell) return 0;
    printf("%s--- " EDIT_MACHINE_NAME " [%s/%d v%llu, %zu bytes @ %p, trampoline @ %p%s] ---%s\n",
           color(COLOR_INFO), cell->name, cell->arity, (unsigned long long)cell->version, cell->code_length,
           (void *)cell->code, (void *)cell->trampoline,
           cell->raw_patched ? ", raw-patched" : "", color_end());
    for (size_t i = 0; i < cell->insn_count; i++) {
        const InsnInfo *insn = &cell->insns[i];
        printf("  %s+0x%03zx:%s ", color(COLOR_INFO), insn->offset, color_end());
        for (size_t k = 0; k < 10; k++) {
            if (k < insn->length) printf("%02x ", cell->code[insn->offset + k]);
            else                  fputs("   ", stdout);
        }
        bool patched = false;
        for (size_t p = 0; p < cell->patch_count; p++) {
            if (cell->patches[p].offset >= insn->offset && cell->patches[p].offset < insn->offset + insn->length) {
                patched = true; break;
            }
        }
        fputc(' ', stdout);
        char text[192];
        if (*insn->nasm) snprintf(text, sizeof(text), "%s", insn->nasm);
        else own_code_instruction(cell->code + insn->offset, insn->length, text, sizeof(text));
        show_instruction(stdout, text);
        printf("%s%s%s\n", color(COLOR_ERROR), patched ? "   ; [patched live]" : "", color_end());
    }
    fflush(stdout);
    return 1;
}

/* inspect_hex(:f) */
int64_t rt_builtin_inspect_hex(Runtime *rt, const char *name) {
    OwnCode own;
    bool stop;
    if (find_own_code(name, &own, &stop)) { show_own_title("hex", &own); show_hex(own.code, own.length); return 1; }
    if (stop) return 0;
    CodeCell *cell = need_cell(rt, name, true);
    if (!cell) return 0;
    printf("%s--- hex [%s/%d v%llu, %zu bytes] ---%s\n", color(COLOR_INFO), cell->name, cell->arity, (unsigned long long)cell->version, cell->code_length, color_end());
    show_hex(cell->code, cell->code_length);
    return 1;
}

/* inspect_binary(:f) */
int64_t rt_builtin_inspect_binary(Runtime *rt, const char *name) {
    OwnCode own;
    bool stop;
    if (find_own_code(name, &own, &stop)) { show_own_title("binary", &own); show_bits(own.code, own.length); return 1; }
    if (stop) return 0;
    CodeCell *cell = need_cell(rt, name, true);
    if (!cell) return 0;
    printf("%s--- binary [%s/%d v%llu, %zu bytes] ---%s\n", color(COLOR_INFO), cell->name, cell->arity, (unsigned long long)cell->version, cell->code_length, color_end());
    show_bits(cell->code, cell->code_length);
    return 1;
}

/* inspect_all(:f): all of these, one after the other. */
int64_t rt_builtin_inspect_all(Runtime *rt, const char *name) {
    OwnCode own;
    bool stop, found = find_own_code(name, &own, &stop);
    if (stop || (!found && !need_cell(rt, name, true))) return 0;
    if (!found) rt_builtin_inspect_ast(rt, name);   /* edit's own have no edit code to show */
    rt_builtin_inspect_asm(rt, name);
    rt_builtin_inspect_hex(rt, name);
    rt_builtin_inspect_binary(rt, name);
    return 1;
}

/* source(:f): the source as a text, that a program can change and give to rewrite. */
int64_t rt_builtin_source(Runtime *rt, const char *name) {
    need_not_builtin(rt, name);
    CodeCell *cell = look_up_cell(rt, name);
    if (!cell || !cell->ast) return hand_out_text(copy_string(""));
    if (!need_source(rt, __builtin_return_address(0), "source", cell)) return 0;
    return hand_out_text(syntax_fndef_to_string(rt->syntax, cell->ast));
}

/* rewrite(text): takes new code for functions while the program runs. If the text can't be read, nothing changes. If one of several functions in
 * it doesn't compile, those before it are already new. */
int64_t rt_builtin_rewrite(Runtime *rt, const char *source) {
    if (!source) return 0;
    char error[256];
    Program program;
    if (!rt->syntax->parse(source, &program, error, sizeof(error))) {
        complain("rewrite: %s", error);
        return 0;
    }
    if (program.def_count == 0) {
        program_free(&program);
        complain("rewrite expects at least one def");
        return 0;
    }
    int64_t last_version = 0;
    for (size_t i = 0; i < program.def_count; i++) {
        FnDef *fn = program.defs[i];
        program.defs[i] = NULL;
        char name[EDIT_MAX_NAME];
        snprintf(name, sizeof(name), "%s", fn->name);
        int arity = fn->param_count;
        const CodeCell *before = rt_find_cell(rt, name, arity);   /* new code in an old place: the same __file__ */
        fn->path = before && before->ast ? before->ast->path : rt->source ? rt->source->full : NULL;
        if (!rt_define_and_compile(rt, fn, error, sizeof(error))) {
            complain("rewrite: %s", error);
            program_free(&program);
            return 0;
        }
        CodeCell *cell = rt_find_cell(rt, name, arity);
        if (cell) last_version = (int64_t)cell->version;
    }
    program_free(&program);
    return last_version;
}

/* rename(:f, :old, :new): gives a variable or parameter another name everywhere in the function. It works on a copy, and compiles that as a new
 * version. */
int64_t rt_builtin_rename(Runtime *rt, const char *fn_name, const char *old_var, const char *new_var) {
    if (!fn_name || !old_var || !new_var) return 0;
    if (strlen(new_var) >= EDIT_MAX_NAME) {
        complain("rename: a name can be at most %d characters long", EDIT_MAX_NAME - 1);
        return 0;
    }
    if (is_special_name(old_var) || is_special_name(new_var)) {
        complain("rename: %s belongs to edit: it can't be renamed, and nothing else can get its name", is_special_name(old_var) ? old_var : new_var);
        return 0;
    }
    CodeCell *cell = need_cell(rt, fn_name, false);
    if (!cell || !need_source(rt, __builtin_return_address(0), "rename", cell)) return 0;

    FnDef *cloned = fndef_clone(cell->ast);
    int changes = fndef_rename_var(cloned, old_var, new_var, NULL);
    if (changes == 0) {
        complain("warning: rename(:%s, :%s, :%s) found no variable named %s",
                fn_name, old_var, new_var, old_var);
        fndef_free(cloned);
        return 0;
    }
    char error[256];
    if (!rt_define_and_compile(rt, cloned, error, sizeof(error))) {
        complain("rename: %s", error);
        return 0;
    }
    return (int64_t)cell->version;
}

/* versions(:f): how many there have been. */
int64_t rt_builtin_versions(Runtime *rt, const char *name) {
    need_not_builtin(rt, name);
    CodeCell *cell = look_up_cell(rt, name);
    if (!cell) return 0;
    return (int64_t)(cell->history_count + (cell->code ? 1 : 0));
}

/* Switches trace on or off for a function, by pointing its trampoline at another place. */
static int64_t set_traced(Runtime *rt, void *caller, const char *who, const char *name, bool traced) {
    char why[320];
    CodeCell *cell = rt_resolve_cell(rt, name, NULL, why, sizeof(why));
    if (!cell || !cell->code) { rt_error(rt, caller, "%s: %s", who, cell ? "this function has no code yet" : why); return 0; }
    if (cell->ast && cell->ast->is_func) { rt_error(rt, caller, "%s takes a function with a name of its own (def), and this is a func", who); return 0; }
    if (traced && !cell->trace_stub && !codegen_install_trace_stub(rt, cell)) { rt_error(rt, caller, "%s: cannot map memory for it", who); return 0; }
    bool was = cell->traced;
    cell->traced = traced;
    codegen_patch_trampoline(rt, cell, cell->code);
    return was != traced;
}
int64_t rt_builtin_trace(Runtime *rt, const char *name)   { return set_traced(rt, __builtin_return_address(0), "trace", name, true); }
int64_t rt_builtin_untrace(Runtime *rt, const char *name) { return set_traced(rt, __builtin_return_address(0), "untrace", name, false); }

/* revert(:f): goes back to the version before this one. The work is in rt_revert_cell: it takes the source of that version out of the history
 * and compiles it again. */
int64_t rt_builtin_revert(Runtime *rt, const char *name) {
    char error[320];
    if (!rt_revert_cell(rt, name, error, sizeof(error))) {
        complain("revert: %s", error);
        return 0;
    }
    CodeCell *cell = look_up_cell(rt, name);
    return cell ? (int64_t)cell->version : 0;
}

/* code_length(:f): bytes of machine code, or -1. */
int64_t rt_builtin_code_length(Runtime *rt, const char *name) {
    OwnCode own;
    if (need_own_code(name, &own)) return (int64_t)own.length;
    CodeCell *cell = look_up_cell(rt, name);
    return (cell && cell->code) ? (int64_t)cell->code_length : -1;
}

/* code_address(:f): where that code is. */
int64_t rt_builtin_code_address(Runtime *rt, const char *name) {
    OwnCode own;
    if (need_own_code(name, &own)) return (int64_t)(uintptr_t)own.code;
    CodeCell *cell = look_up_cell(rt, name);
    return (cell && cell->code) ? (int64_t)(uintptr_t)cell->code : 0;
}

/* read_byte(:f, n): byte n of the machine code, or -1 past its end. */
int64_t rt_builtin_read_byte(Runtime *rt, const char *name, int64_t offset) {
    OwnCode own;
    if (need_own_code(name, &own)) return offset < 0 || (size_t)offset >= own.length ? -1 : (int64_t)own.code[offset];
    CodeCell *cell = look_up_cell(rt, name);
    if (!cell || !cell->code || offset < 0 || (size_t)offset >= cell->code_length) return -1;
    return (int64_t)cell->code[offset];
}

/* Patches are for the program's functions: edit needs its own ones to keep running */
static bool may_patch(const char *who, const char *name) {
    OwnCode own;
    char why[320];
    if (own_code_find(name, &own, why, sizeof(why)) == OWN_NOT) return true;
    complain("%s: %s is one of edit's own: its machine code can be read, but not changed", who, name);
    return false;
}

/* patch_byte(:f, n, value): changes one byte of the machine code. */
int64_t rt_builtin_patch_byte(Runtime *rt, const char *name, int64_t offset, int64_t byte_value) {
    if (!may_patch("patch_hex", name)) return 0;
    CodeCell *cell = look_up_cell(rt, name);
    if (!cell || !cell->code || offset < 0) {
        complain("patch_byte: no machine code for :%s at %lld", name ? name : "?", (long long)offset);
        return 0;
    }
    uint8_t byte = (uint8_t)(byte_value & 0xff);
    char error[160];
    if (!codegen_patch_bytes(rt, cell, (size_t)offset, &byte, 1, "patch_hex", error, sizeof(error))) {
        complain("%s", error);
        return 0;
    }
    return (int64_t)cell->version;
}

/* patch_bit(:f, n, bit, value): changes one bit of it. */
int64_t rt_builtin_patch_bit(Runtime *rt, const char *name, int64_t byte_offset, int64_t bit_index, int64_t bit_value) {
    if (!may_patch("patch_bit", name)) return 0;
    CodeCell *cell = look_up_cell(rt, name);
    if (!cell || !cell->code || byte_offset < 0 || (size_t)byte_offset >= cell->code_length ||
        bit_index < 0 || bit_index > 7) {
        complain("patch_bit: offset or bit out of range for :%s", name ? name : "?");
        return 0;
    }
    uint8_t current = cell->code[byte_offset];
    uint8_t next = bit_value ? (uint8_t)(current | (1u << bit_index)) : (uint8_t)(current & ~(1u << bit_index));
    char note[64];
    snprintf(note, sizeof(note), "patch_bit bit %lld = %lld", (long long)bit_index, (long long)(bit_value ? 1 : 0));
    char error[160];
    if (!codegen_patch_bytes(rt, cell, (size_t)byte_offset, &next, 1, note, error, sizeof(error))) {
        complain("%s", error);
        return 0;
    }
    return (int64_t)cell->version;
}

/* snapshot(path): writes the program as it is right now, with all the changes it made to itself, as an edit file. */
int64_t rt_builtin_snapshot(Runtime *rt, const char *path) {
    if (!path) return 0;
    FILE *file = fopen(path, "w");
    if (!file) { perror("edit: snapshot"); return 0; }
    fprintf(file, "# edit snapshot: the program as it is right now\n\n");
    if (rt->attr_count > 0) {
        fprintf(file, "# @attributes (each value lives inside " EDIT_MACHINE_NAME " instructions):\n");
        for (size_t i = 0; i < rt->attr_count; i++) {
            fprintf(file, "@%s = %lld\n", rt->attrs[i]->name, (long long)rt->attrs[i]->table[1]);
        }
        fputc('\n', file);
    }
    for (size_t i = 0; i < rt->cell_count; i++) {
        CodeCell *cell = rt->cells[i];
        if (!cell->ast) continue;
        fprintf(file, "# %s/%d (version %llu, %zu bytes of " EDIT_MACHINE_NAME ")\n",
                cell->name, cell->arity, (unsigned long long)cell->version, cell->code_length);
        if (cell->ast->source_missing) fputs("# (its source isn't in this program)\n", file);
        else rt->syntax->print_fndef(file, cell->ast);
        fputc('\n', file);
    }
    bool any_raw = false;
    for (size_t i = 0; i < rt->cell_count; i++) {
        CodeCell *cell = rt->cells[i];
        if (!cell->raw_patched || cell->patch_count == 0) continue;
        if (!any_raw) {
            fprintf(file, "# raw machine-code patches:\n");
            any_raw = true;
        }
        for (size_t p = 0; p < cell->patch_count; p++) {
            fprintf(file, "patch_hex(:%s/%d, %zu, 0x%02x)  # was 0x%02x (%s)\n",
                    cell->name, cell->arity, cell->patches[p].offset,
                    cell->patches[p].new_byte, cell->patches[p].old_byte,
                    cell->patches[p].note);
        }
    }
    fclose(file);
    return 1;
}

/* "alter f(x) do ... end" ends up here when it runs. It takes the kept template, puts in the values of each bake(...), and makes that the new f. */
int64_t rt_builtin_alter_apply(Runtime *rt, int64_t template_id, const int64_t *bake_values, int64_t bake_count, int64_t mode) {
    if (template_id < 0 || (size_t)template_id >= rt->template_count) {
        snprintf(g_runtime_error, sizeof(g_runtime_error), "alter: invalid template %lld", (long long)template_id);
        raise_runtime_error();
        return 0;
    }
    const FnDef *tmpl = rt->templates[template_id];
    CodeCell *existing = rt_find_cell(rt, tmpl->name, tmpl->param_count);

    int index = 0;
    FnClause new_clause;
    memset(&new_clause, 0, sizeof(new_clause));
    new_clause.param_count = tmpl->clauses[0].param_count;
    for (int i = 0; i < new_clause.param_count; i++) {
        new_clause.patterns[i] = expr_instantiate_bakes(tmpl->clauses[0].patterns[i], bake_values, (int)bake_count, &index);
    }
    new_clause.guard = expr_instantiate_bakes(tmpl->clauses[0].guard, bake_values, (int)bake_count, &index);
    new_clause.body = expr_instantiate_bakes(tmpl->clauses[0].body, bake_values, (int)bake_count, &index);

    FnDef *next_fn = NULL;
    if (mode == 1 && existing && existing->ast) {
        if (!need_source(rt, __builtin_return_address(0), "alter", existing)) return 0;
        next_fn = fndef_clone(existing->ast);
        if (next_fn->clause_count == next_fn->clause_capacity) {
            size_t next_capacity = next_fn->clause_capacity ? next_fn->clause_capacity * 2 : 4;
            next_fn->clauses = realloc(next_fn->clauses, next_capacity * sizeof(FnClause));
            if (!next_fn->clauses) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
            next_fn->clause_capacity = next_capacity;
        }
        memmove(&next_fn->clauses[1], &next_fn->clauses[0], next_fn->clause_count * sizeof(FnClause));
        next_fn->clauses[0] = new_clause;
        next_fn->clause_count++;
    } else {
        next_fn = calloc(1, sizeof(FnDef));
        if (!next_fn) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        next_fn->name = copy_string(tmpl->name);
        next_fn->file = tmpl->file;
        next_fn->path = existing && existing->ast ? existing->ast->path : tmpl->path;
        next_fn->is_cell = true;
        next_fn->param_count = new_clause.param_count;
        next_fn->clause_count = 1;
        next_fn->clause_capacity = 1;
        next_fn->clauses = calloc(1, sizeof(FnClause));
        if (!next_fn->clauses) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        next_fn->clauses[0] = new_clause;
    }

    char error[256];
    char name[EDIT_MAX_NAME];
    snprintf(name, sizeof(name), "%s", tmpl->name);
    int arity = tmpl->param_count;
    if (!rt_define_and_compile(rt, next_fn, error, sizeof(error))) {
        snprintf(g_runtime_error, sizeof(g_runtime_error), "alter %s/%d failed: %s", name, arity, error);
        raise_runtime_error();
        return 0;
    }
    CodeCell *cell = rt_find_cell(rt, name, arity);
    return cell ? (int64_t)cell->version : 0;
}

/* The machine code calls this when no clause of a function fits its arguments. */
int64_t rt_builtin_no_match_error(Runtime *rt, const char *fn_name, int64_t line) {
    (void)rt;
    snprintf(g_runtime_error, sizeof(g_runtime_error),
             "no clause of %s matched its arguments (it starts at line %lld)",
             fn_name ? fn_name : "?", (long long)line);
    raise_runtime_error();
    return 0;
}

/* Reached through the trampoline of a function that has no code yet. */
void rt_builtin_undefined_function(Runtime *rt, CodeCell *cell, uintptr_t return_address) {
    char caller[192];
    if (!describe_code_address(rt, return_address - 1, caller, sizeof(caller))) snprintf(caller, sizeof(caller), "unknown code");
    char others[256] = "";
    size_t used = 0;
    for (size_t i = 0; i < rt->cell_count; i++) {
        CodeCell *other = rt->cells[i];
        if (other == cell || !other->ast || strcmp(other->name, cell->name) != 0) continue;
        int written = snprintf(others + used, sizeof(others) - used, "%s%s/%d", used ? ", " : "", other->name, other->arity);
        if (written < 0 || (size_t)written >= sizeof(others) - used) break;
        used += (size_t)written;
    }
    if (used) {
        snprintf(g_runtime_error, sizeof(g_runtime_error),
                 "undefined function %s/%d, called from %s (defined: %s)", cell->name, cell->arity, caller, others);
    } else {
        char hint[EDIT_MAX_NAME * 2 + 64];
        if (cell->named_like_variable) snprintf(hint, sizeof(hint), " (%s is a variable: %s.(...) calls the function in it)", cell->name, cell->name);
        else hint_for_call(rt, cell->name, hint, sizeof(hint));
        snprintf(g_runtime_error, sizeof(g_runtime_error),
                 "undefined function %s/%d, called from %s%s", cell->name, cell->arity, caller, hint);
    }
    raise_runtime_error();
}
