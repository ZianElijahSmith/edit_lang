#include "edit.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <setjmp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* ---------- Crash safety net ---------- */

static sigjmp_buf              g_edit_jump;
static volatile sig_atomic_t   g_in_native = 0;
static volatile int            g_crash_signal = 0;
static volatile uintptr_t      g_crash_rip = 0;
static volatile uintptr_t      g_crash_rsp = 0;
static volatile uintptr_t      g_crash_rbp = 0;
static uintptr_t               g_entry_rsp = 0;
static char                    g_runtime_error[1024];
static bool                    g_signals_installed = false;
static uint8_t                 g_altstack_buffer[65536];

static const char *signal_reason(int signal_number) {
    switch (signal_number) {
        case SIGINT:  return "interrupted (Ctrl+C)";
        case SIGILL:  return "illegal instruction (the CPU hit bytes that are not an instruction)";
        case SIGTRAP: return "breakpoint trap (int3 / 0xcc)";
        case SIGBUS:  return "bus error";
        case SIGFPE:  return "arithmetic fault (division by zero, or the smallest integer divided by -1)";
        case SIGSEGV: return "segmentation fault (a word was used as an address that is not readable or writable)";
        default:      return "fatal signal";
    }
}

static void edit_signal_handler(int signal_number, siginfo_t *info, void *context) {
    (void)info;
    if (!g_in_native) {
        signal(signal_number, SIG_DFL);
        raise(signal_number);
        return;
    }
    ucontext_t *user_context = (ucontext_t *)context;
    g_crash_signal = signal_number;
    g_crash_rip = (uintptr_t)user_context->uc_mcontext.gregs[REG_RIP];
    g_crash_rsp = (uintptr_t)user_context->uc_mcontext.gregs[REG_RSP];
    g_crash_rbp = (uintptr_t)user_context->uc_mcontext.gregs[REG_RBP];
    g_in_native = 0;
    siglongjmp(g_edit_jump, 1);
}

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
        g_in_native = 0;
        siglongjmp(g_edit_jump, 2);
    }
}

static bool line_in_insns(const InsnInfo *insns, size_t count, size_t offset, int *line_out) {
    for (size_t i = 0; i < count; i++) {
        if (offset >= insns[i].offset && offset < insns[i].offset + insns[i].length) {
            *line_out = insns[i].line;
            return true;
        }
    }
    return false;
}

static void format_place(char *buffer, size_t size, const char *who, bool has_line, int line, const char *extra) {
    if (has_line && line > 0) snprintf(buffer, size, "%s, line %d%s", who, line, extra);
    else                      snprintf(buffer, size, "%s%s", who, extra);
}

/* Names the function (and source line) that owns a machine-code address. */
static bool describe_code_address(Runtime *rt, uintptr_t address, char *buffer, size_t size) {
    char who[EDIT_MAX_NAME + 32];
    int line = 0;
    for (int i = 0; i < rt->cell_count; i++) {
        CodeCell *cell = rt->cells[i];
        snprintf(who, sizeof(who), "%s/%d", cell->name, cell->arity);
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
    uintptr_t top = (uintptr_t)rt->top_code;
    if (rt->top_code && address >= top && address < top + rt->top_code_length) {
        bool found = line_in_insns(rt->top_insns, rt->top_insn_count, address - top, &line);
        format_place(buffer, size, "top level", found, line, "");
        return true;
    }
    return false;
}

void rt_describe_address(Runtime *rt, uintptr_t address, char *buffer, size_t size) {
    if (!describe_code_address(rt, address, buffer, size)) {
        snprintf(buffer, size, "0x%llx", (unsigned long long)address);
    }
}

/* A crash inside a builtin or libc: walk the frame-pointer chain back to edit code. */
static bool describe_from_frames(Runtime *rt, uintptr_t frame, uintptr_t low, char *buffer, size_t size) {
    for (int depth = 0; depth < 64; depth++) {
        if (frame < low || frame >= g_entry_rsp || (frame & 7) != 0) return false;
        const uintptr_t *pointer = (const uintptr_t *)frame;
        uintptr_t return_address = pointer[1];
        if (describe_code_address(rt, return_address - 1, buffer, size)) return true;
        if (pointer[0] <= frame) return false;
        frame = pointer[0];
    }
    return false;
}

/* libc code may reuse rbp, breaking the frame chain. Fallback: scan the stack
 * for a return address just after one of edit's `call r10` (41 ff d2). */
static bool describe_from_stack_scan(Runtime *rt, uintptr_t low, char *buffer, size_t size) {
    for (uintptr_t slot = low & ~(uintptr_t)7; slot + 8 <= g_entry_rsp; slot += 8) {
        uintptr_t value = *(const uintptr_t *)slot;
        if (value < 3 || !describe_code_address(rt, value - 1, buffer, size)) continue;
        const uint8_t *call = (const uint8_t *)(value - 3);
        if (call[0] == 0x41 && call[1] == 0xff && call[2] == 0xd2) return true;
    }
    return false;
}

static CodeCell *cell_at_address(Runtime *rt, uintptr_t address) {
    for (int i = 0; i < rt->cell_count; i++) {
        CodeCell *cell = rt->cells[i];
        uintptr_t start = (uintptr_t)cell->code;
        if (cell->code && address >= start && address < start + cell->code_length) return cell;
        for (size_t h = 0; h < cell->history_count; h++) {
            uintptr_t old_start = (uintptr_t)cell->history[h].code;
            if (address >= old_start && address < old_start + cell->history[h].code_length) return cell;
        }
    }
    return NULL;
}

static bool call_native_guarded(Runtime *rt, int64_t (*function)(void), int64_t *result_out, char *error, size_t error_size) {
    g_runtime_error[0] = '\0';
    g_crash_signal = 0;

    int jumped = sigsetjmp(g_edit_jump, 1);
    if (jumped == 0) {
        volatile char stack_anchor = 0;
        g_entry_rsp = (uintptr_t)&stack_anchor;
        g_in_native = 1;
        int64_t value = function();
        g_in_native = 0;
        if (result_out) *result_out = value;
        return true;
    }

    g_in_native = 0;
    if (jumped == 2 && g_runtime_error[0] != '\0') {
        snprintf(error, error_size, "%s", g_runtime_error);
        return false;
    }

    char where[192];
    CodeCell *fault_cell = cell_at_address(rt, g_crash_rip);
    if (!describe_code_address(rt, g_crash_rip, where, sizeof(where))) {
        char caller[160];
        if (describe_from_frames(rt, g_crash_rbp, g_crash_rsp, caller, sizeof(caller)) ||
            describe_from_stack_scan(rt, g_crash_rsp, caller, sizeof(caller))) {
            snprintf(where, sizeof(where), "a builtin called from %s", caller);
        } else {
            snprintf(where, sizeof(where), "0x%llx", (unsigned long long)g_crash_rip);
        }
    }
    char hint[320] = "";
    if (fault_cell && fault_cell->history_count > 0) {
        snprintf(hint, sizeof(hint), " (hint: revert(:%s) or :revert %s goes back to the previous version)",
                 fault_cell->name, fault_cell->name);
    }

    if ((g_crash_signal == SIGSEGV || g_crash_signal == SIGBUS) &&
        g_entry_rsp > g_crash_rsp && (g_entry_rsp - g_crash_rsp) > (1024u * 1024u)) {
        snprintf(error, error_size, "stack overflow (about %zu MB deep) in %s%s",
                 (size_t)((g_entry_rsp - g_crash_rsp) >> 20), where, hint);
    } else {
        snprintf(error, error_size, "%s in %s%s", signal_reason(g_crash_signal), where, hint);
    }
    return false;
}

/* ---------- Executable memory: growable, dual-mapped chunks ---------- */

static size_t page_round(size_t size) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    return (size + page - 1) & ~(page - 1);
}

static bool map_chunk(Runtime *rt, const char *name, size_t size, ArenaChunk *out) {
    memset(out, 0, sizeof(*out));
    out->fd = -1;
    out->capacity = size;
    if (rt->dual_mapped) {
        int fd = memfd_create(name, MFD_CLOEXEC);
        if (fd < 0) return false;
        if (ftruncate(fd, (off_t)size) != 0) { close(fd); return false; }
        void *executable = mmap(NULL, size, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
        if (executable == MAP_FAILED) { close(fd); return false; }
        void *writable = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (writable == MAP_FAILED) { munmap(executable, size); close(fd); return false; }
        out->fd = fd;
        out->executable = executable;
        out->writable = writable;
        return true;
    }
    void *memory = mmap(NULL, size, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) return false;
    out->executable = out->writable = memory;
    return true;
}

static void unmap_chunk(Runtime *rt, ArenaChunk *chunk) {
    if (chunk->executable) munmap(chunk->executable, chunk->capacity);
    if (rt->dual_mapped && chunk->writable) munmap(chunk->writable, chunk->capacity);
    if (chunk->fd >= 0) close(chunk->fd);
}

bool arena_take(Runtime *rt, Arena *arena, size_t size, uint8_t **executable_out, uint8_t **writable_out) {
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

uint8_t *arena_writable(Arena *arena, const uint8_t *executable) {
    for (size_t i = 0; i < arena->chunk_count; i++) {
        ArenaChunk *chunk = &arena->chunks[i];
        if (executable >= chunk->executable && executable < chunk->executable + chunk->capacity) {
            return chunk->writable + (executable - chunk->executable);
        }
    }
    return NULL;
}

static void protect_range(const uint8_t *executable, size_t size, int protection) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    uintptr_t start = (uintptr_t)executable & ~(uintptr_t)(page - 1);
    uintptr_t end = ((uintptr_t)executable + size + page - 1) & ~(uintptr_t)(page - 1);
    if (mprotect((void *)start, end - start, protection) != 0) {
        perror("edit: mprotect");
        exit(1);
    }
}

void arena_write_begin(Runtime *rt, Arena *arena, const uint8_t *executable, size_t size) {
    (void)arena;
    if (!rt->dual_mapped) protect_range(executable, size, PROT_READ | PROT_WRITE);
}

void arena_write_end(Runtime *rt, Arena *arena, const uint8_t *executable, size_t size) {
    (void)arena;
    __builtin___clear_cache((char *)executable, (char *)executable + size);
    if (!rt->dual_mapped) protect_range(executable, size, PROT_READ | PROT_EXEC);
}

static void print_byte_bits(FILE *out, uint8_t byte) {
    for (int bit = 7; bit >= 0; bit--) fputc(((byte >> bit) & 1) ? '1' : '0', out);
}

bool rt_init(Runtime *rt, char *error, size_t error_size) {
    memset(rt, 0, sizeof(*rt));
    rt->syntax = &SYNTAX_ELIXIR;
    rt->code.name = "edit-code";
    rt->code.chunk_size = EDIT_CODE_CHUNK_SIZE;
    rt->trampolines.name = "edit-trampolines";
    rt->trampolines.chunk_size = EDIT_TRAMPOLINE_CHUNK_SIZE;

    install_signal_handlers();

    /* Prefer two mappings of the same memory (one executable, one writable);
     * fall back to mprotect switching where memfd is not available. */
    rt->dual_mapped = true;
    uint8_t *probe = NULL;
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

void rt_destroy(Runtime *rt) {
    for (int i = 0; i < rt->cell_count; i++) {
        CodeCell *cell = rt->cells[i];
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
    for (int i = 0; i < rt->attr_count; i++) {
        free(rt->attrs[i]->table);
        free(rt->attrs[i]);
    }
    free(rt->attrs);
    for (size_t i = 0; i < rt->template_count; i++) fndef_free(rt->templates[i]);
    free(rt->templates);
    for (size_t i = 0; i < rt->literal_count; i++) free(rt->literals[i]);
    free(rt->literals);
    free(rt->top_insns);

    Arena *arenas[2] = { &rt->code, &rt->trampolines };
    for (int a = 0; a < 2; a++) {
        for (size_t i = 0; i < arenas[a]->chunk_count; i++) unmap_chunk(rt, &arenas[a]->chunks[i]);
        free(arenas[a]->chunks);
    }
    memset(rt, 0, sizeof(*rt));
}

/* ---------- Functions: keyed by name and arity ---------- */

CodeCell *rt_find_cell(Runtime *rt, const char *name, int arity) {
    for (int i = 0; i < rt->cell_count; i++) {
        if (rt->cells[i]->arity == arity && strcmp(rt->cells[i]->name, name) == 0) return rt->cells[i];
    }
    return NULL;
}

/* For builtins that take just :name: the first defined function with that name. */
CodeCell *rt_find_cell_by_name(Runtime *rt, const char *name) {
    CodeCell *fallback = NULL;
    for (int i = 0; i < rt->cell_count; i++) {
        if (strcmp(rt->cells[i]->name, name) != 0) continue;
        if (rt->cells[i]->ast) return rt->cells[i];
        if (!fallback) fallback = rt->cells[i];
    }
    return fallback;
}

CodeCell *rt_get_or_create_cell(Runtime *rt, const char *name, int arity) {
    CodeCell *existing = rt_find_cell(rt, name, arity);
    if (existing) return existing;

    if (rt->cell_count == rt->cell_capacity) {
        int next = rt->cell_capacity ? rt->cell_capacity * 2 : 64;
        rt->cells = realloc(rt->cells, (size_t)next * sizeof(CodeCell *));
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

AttrEntry *rt_get_or_create_attr(Runtime *rt, const char *name) {
    for (int i = 0; i < rt->attr_count; i++) {
        if (strcmp(rt->attrs[i]->name, name) == 0) return rt->attrs[i];
    }
    if (rt->attr_count == rt->attr_capacity) {
        int next = rt->attr_capacity ? rt->attr_capacity * 2 : 16;
        rt->attrs = realloc(rt->attrs, (size_t)next * sizeof(AttrEntry *));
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
    for (int i = 0; i < rt->attr_count; i++) {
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
    return (int64_t)(uintptr_t)copy;
}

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

bool rt_define_and_compile(Runtime *rt, FnDef *fn, char *error, size_t error_size) {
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
    if (previous.code && old_ast) {
        previous.ast = old_ast;
        rt_push_history(cell, previous);
    } else {
        fndef_free(old_ast);
        free(previous.insns);
    }
    return true;
}

/* Revert recompiles the previous version's source, so @attributes and raw
 * patches never leave stale bytes behind. */
bool rt_revert_cell(Runtime *rt, const char *name, char *error, size_t error_size) {
    CodeCell *cell = rt_find_cell_by_name(rt, name);
    if (!cell || !cell->ast) { snprintf(error, error_size, "unknown function :%s", name); return false; }
    if (cell->history_count == 0) { snprintf(error, error_size, "%s/%d has no previous version to revert to", cell->name, cell->arity); return false; }

    CodeVersion target = cell->history[cell->history_count - 1];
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

void rt_print_history(Runtime *rt, const char *name) {
    CodeCell *cell = rt_find_cell_by_name(rt, name);
    if (!cell || !cell->ast) { fprintf(stderr, "edit: unknown function :%s\n", name); return; }
    for (size_t i = 0; i < cell->history_count; i++) {
        printf("=== %s/%d v%llu (%zu bytes @ %p) [previous] ===\n",
               cell->name, cell->arity, (unsigned long long)cell->history[i].version,
               cell->history[i].code_length, (void *)cell->history[i].code);
        rt->syntax->print_fndef(stdout, cell->history[i].ast);
    }
    printf("=== %s/%d v%llu (%zu bytes @ %p) [live%s] ===\n",
           cell->name, cell->arity, (unsigned long long)cell->version,
           cell->code_length, (void *)cell->code,
           cell->raw_patched ? ", raw-patched" : "");
    rt->syntax->print_fndef(stdout, cell->ast);
    fflush(stdout);
}

bool rt_eval_expr(Runtime *rt, Expr *expr, int64_t *result_out, char *error, size_t error_size) {
    uint8_t *code = NULL;
    size_t length = 0;
    InsnInfo *insns = NULL;
    size_t insn_count = 0;
    if (!codegen_compile_thunk(rt, expr, &code, &length, &insns, &insn_count, error, error_size)) return false;
    free(rt->top_insns);
    rt->top_code = code;
    rt->top_code_length = length;
    rt->top_insns = insns;
    rt->top_insn_count = insn_count;
    typedef int64_t (*ThunkFunction)(void);
    ThunkFunction function = (ThunkFunction)(uintptr_t)code;
    return call_native_guarded(rt, function, result_out, error, error_size);
}

bool rt_run_program(Runtime *rt, Program *program, int64_t *last_value, char *error, size_t error_size) {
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

    int64_t result = 0;
    if (program->top_stmts.count > 0) {
        Expr block;
        memset(&block, 0, sizeof(block));
        block.kind = EXPR_BLOCK;
        block.as.block.stmts = program->top_stmts;
        if (!rt_eval_expr(rt, &block, &result, error, error_size)) return false;
    } else {
        CodeCell *main_cell = rt_find_cell(rt, "main", 0);
        if (main_cell && main_cell->code) {
            typedef int64_t (*MainFunction)(void);
            MainFunction main_function = (MainFunction)(uintptr_t)main_cell->trampoline;
            if (!call_native_guarded(rt, main_function, &result, error, error_size)) return false;
        }
    }
    if (last_value) *last_value = result;
    return true;
}

/* ---------- Builtins: every argument and result is one 64-bit word ---------- */

static char *take_memory(size_t size) {
    char *memory = malloc(size);
    if (!memory) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    return memory;
}

int64_t rt_builtin_print(int64_t value) {
    printf("%lld\n", (long long)value);
    fflush(stdout);
    return value;
}

int64_t rt_builtin_print_hex(int64_t value) {
    printf("0x%llx\n", (unsigned long long)value);
    fflush(stdout);
    return value;
}

/* The word is an address of bytes ending in 0. Address 0 (nil) prints an empty line. */
int64_t rt_builtin_print_string(const char *text) {
    if (!text) text = "";
    fputs(text, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    return (int64_t)strlen(text);
}

int64_t rt_builtin_write_string(const char *text) {
    if (!text) text = "";
    fputs(text, stdout);
    fflush(stdout);
    return (int64_t)strlen(text);
}

int64_t rt_builtin_string_length(const char *source) { return source ? (int64_t)strlen(source) : 0; }

/* Results of string builtins are new memory, owned by the program (free(s) when done). */
int64_t rt_builtin_string_concat(const char *left, const char *right) {
    if (!left) left = "";
    if (!right) right = "";
    size_t left_length = strlen(left), right_length = strlen(right);
    char *buffer = take_memory(left_length + right_length + 1);
    memcpy(buffer, left, left_length);
    memcpy(buffer + left_length, right, right_length + 1);
    return (int64_t)(uintptr_t)buffer;
}

int64_t rt_builtin_string_equal(const char *left, const char *right) {
    if (!left) left = "";
    if (!right) right = "";
    return strcmp(left, right) == 0 ? 1 : 0;
}

int64_t rt_builtin_string_byte(const char *source, int64_t index) {
    if (!source || index < 0) return -1;
    size_t length = strlen(source);
    if ((size_t)index >= length) return -1;
    return (int64_t)(unsigned char)source[index];
}

int64_t rt_builtin_string_slice(const char *source, int64_t start, int64_t length) {
    if (!source) source = "";
    size_t total = strlen(source);
    if (start < 0) start = 0;
    size_t take = 0;
    if ((size_t)start < total && length > 0) {
        size_t available = total - (size_t)start;
        take = ((size_t)length < available) ? (size_t)length : available;
    }
    char *buffer = take_memory(take + 1);
    if (take) memcpy(buffer, source + start, take);
    buffer[take] = '\0';
    return (int64_t)(uintptr_t)buffer;
}

int64_t rt_builtin_string_contains(const char *haystack, const char *needle) {
    if (!haystack || !needle) return 0;
    return strstr(haystack, needle) != NULL ? 1 : 0;
}

int64_t rt_builtin_integer_to_string(int64_t number) {
    char text[32];
    snprintf(text, sizeof(text), "%lld", (long long)number);
    return (int64_t)(uintptr_t)copy_string(text);
}

int64_t rt_builtin_hex_to_string(int64_t number) {
    char text[32];
    snprintf(text, sizeof(text), "0x%llx", (unsigned long long)number);
    return (int64_t)(uintptr_t)copy_string(text);
}

int64_t rt_builtin_string_to_integer(const char *source) {
    return source ? (int64_t)strtoll(source, NULL, 0) : 0;
}

/* allocate(bytes): zeroed memory; the word returned is its address (0 if bytes <= 0). */
int64_t rt_builtin_allocate(int64_t bytes) {
    if (bytes <= 0) return 0;
    void *memory = calloc(1, (size_t)bytes);
    if (!memory) { fprintf(stderr, "edit: out of memory (allocate %lld)\n", (long long)bytes); exit(1); }
    return (int64_t)(uintptr_t)memory;
}

int64_t rt_builtin_free(int64_t address) {
    free((void *)(uintptr_t)address);
    return 0;
}

int64_t rt_builtin_tcp_listen(const char *host, int64_t port) {
    if (port < 0 || port > 65535) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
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

int64_t rt_builtin_tcp_accept(int64_t server_fd) {
    if (server_fd < 0) return -1;
    int client_fd = accept((int)server_fd, NULL, NULL);
    return client_fd < 0 ? -1 : (int64_t)client_fd;
}

int64_t rt_builtin_tcp_connect(const char *host, int64_t port) {
    if (!host || port < 1 || port > 65535) return -1;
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
        fd = socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, entry->ai_addr, entry->ai_addrlen) == 0) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(found);
    return (int64_t)fd;
}

int64_t rt_builtin_tcp_send(int64_t fd, const char *data) {
    if (fd < 0 || !data) return -1;
    size_t length = strlen(data), sent = 0;
    while (sent < length) {
        ssize_t count = send((int)fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (count < 0) { if (errno == EINTR) continue; return -1; }
        sent += (size_t)count;
    }
    return (int64_t)sent;
}

int64_t rt_builtin_tcp_recv(int64_t fd, int64_t max_bytes) {
    if (fd < 0 || max_bytes <= 0) return (int64_t)(uintptr_t)copy_string("");
    if (max_bytes > 65536) max_bytes = 65536;
    char *buffer = take_memory((size_t)max_bytes + 1);
    ssize_t count;
    do { count = recv((int)fd, buffer, (size_t)max_bytes, 0); } while (count < 0 && errno == EINTR);
    if (count < 0) count = 0;
    buffer[count] = '\0';
    return (int64_t)(uintptr_t)buffer;
}

int64_t rt_builtin_tcp_close(int64_t fd) {
    if (fd < 0) return -1;
    return close((int)fd) == 0 ? 0 : -1;
}

static CodeCell *need_cell(Runtime *rt, const char *name, bool need_code) {
    CodeCell *cell = name ? rt_find_cell_by_name(rt, name) : NULL;
    if (!cell || !cell->ast || (need_code && !cell->code)) {
        fprintf(stderr, "edit: unknown function :%s\n", name ? name : "?");
        return NULL;
    }
    return cell;
}

int64_t rt_builtin_inspect_ast(Runtime *rt, const char *name) {
    CodeCell *cell = need_cell(rt, name, false);
    if (!cell) return 0;
    printf("--- source [%s/%d v%llu%s] ---\n", cell->name, cell->arity,
           (unsigned long long)cell->version, cell->raw_patched ? ", raw-patched" : "");
    rt->syntax->print_fndef(stdout, cell->ast);
    if (cell->raw_patched) {
        for (size_t i = 0; i < cell->patch_count; i++) {
            printf("  # raw patch @ +0x%02zx: 0x%02x -> 0x%02x (%s)\n",
                   cell->patches[i].offset, cell->patches[i].old_byte,
                   cell->patches[i].new_byte, cell->patches[i].note);
        }
    }
    fflush(stdout);
    return 1;
}

int64_t rt_builtin_inspect_asm(Runtime *rt, const char *name) {
    CodeCell *cell = need_cell(rt, name, true);
    if (!cell) return 0;
    printf("--- x86-64 [%s/%d v%llu, %zu bytes @ %p, trampoline @ %p%s] ---\n",
           cell->name, cell->arity, (unsigned long long)cell->version, cell->code_length,
           (void *)cell->code, (void *)cell->trampoline,
           cell->raw_patched ? ", raw-patched" : "");
    for (size_t i = 0; i < cell->insn_count; i++) {
        const InsnInfo *insn = &cell->insns[i];
        printf("  +0x%03zx: ", insn->offset);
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
        printf(" %s%s\n", insn->nasm, patched ? "   ; [patched live]" : "");
    }
    fflush(stdout);
    return 1;
}

int64_t rt_builtin_inspect_hex(Runtime *rt, const char *name) {
    CodeCell *cell = need_cell(rt, name, true);
    if (!cell) return 0;
    printf("--- hex [%s/%d v%llu, %zu bytes] ---\n", cell->name, cell->arity, (unsigned long long)cell->version, cell->code_length);
    for (size_t i = 0; i < cell->code_length; i += 16) {
        printf("  +0x%03zx:", i);
        for (size_t j = 0; j < 16 && i + j < cell->code_length; j++) printf(" %02x", cell->code[i + j]);
        fputc('\n', stdout);
    }
    fflush(stdout);
    return 1;
}

int64_t rt_builtin_inspect_binary(Runtime *rt, const char *name) {
    CodeCell *cell = need_cell(rt, name, true);
    if (!cell) return 0;
    printf("--- binary [%s/%d v%llu, %zu bytes] ---\n", cell->name, cell->arity, (unsigned long long)cell->version, cell->code_length);
    for (size_t i = 0; i < cell->code_length; i += 4) {
        printf("  +0x%03zx:", i);
        for (size_t j = 0; j < 4 && i + j < cell->code_length; j++) {
            fputc(' ', stdout);
            print_byte_bits(stdout, cell->code[i + j]);
        }
        fputc('\n', stdout);
    }
    fflush(stdout);
    return 1;
}

int64_t rt_builtin_inspect_all(Runtime *rt, const char *name) {
    if (!need_cell(rt, name, true)) return 0;
    rt_builtin_inspect_ast(rt, name);
    rt_builtin_inspect_asm(rt, name);
    rt_builtin_inspect_hex(rt, name);
    rt_builtin_inspect_binary(rt, name);
    return 1;
}

int64_t rt_builtin_source(Runtime *rt, const char *name) {
    CodeCell *cell = name ? rt_find_cell_by_name(rt, name) : NULL;
    if (!cell || !cell->ast) return (int64_t)(uintptr_t)copy_string("");
    return (int64_t)(uintptr_t)syntax_fndef_to_string(rt->syntax, cell->ast);
}

int64_t rt_builtin_rewrite(Runtime *rt, const char *source) {
    if (!source) return 0;
    char error[256];
    Program program;
    if (!rt->syntax->parse(source, &program, error, sizeof(error))) {
        fprintf(stderr, "edit: rewrite: %s\n", error);
        return 0;
    }
    if (program.def_count == 0) {
        program_free(&program);
        fprintf(stderr, "edit: rewrite expects at least one def\n");
        return 0;
    }
    int64_t last_version = 0;
    for (size_t i = 0; i < program.def_count; i++) {
        FnDef *fn = program.defs[i];
        program.defs[i] = NULL;
        char name[EDIT_MAX_NAME];
        snprintf(name, sizeof(name), "%s", fn->name);
        int arity = fn->param_count;
        if (!rt_define_and_compile(rt, fn, error, sizeof(error))) {
            fprintf(stderr, "edit: rewrite: %s\n", error);
            program_free(&program);
            return 0;
        }
        CodeCell *cell = rt_find_cell(rt, name, arity);
        if (cell) last_version = (int64_t)cell->version;
    }
    program_free(&program);
    return last_version;
}

int64_t rt_builtin_rename(Runtime *rt, const char *fn_name, const char *old_var, const char *new_var) {
    if (!fn_name || !old_var || !new_var) return 0;
    CodeCell *cell = need_cell(rt, fn_name, false);
    if (!cell) return 0;

    FnDef *cloned = fndef_clone(cell->ast);
    int changes = fndef_rename_var(cloned, old_var, new_var, NULL);
    if (changes == 0) {
        fprintf(stderr, "edit: warning: rename(:%s, :%s, :%s) found no variable named %s\n",
                fn_name, old_var, new_var, old_var);
        fndef_free(cloned);
        return 0;
    }
    char error[256];
    if (!rt_define_and_compile(rt, cloned, error, sizeof(error))) {
        fprintf(stderr, "edit: rename: %s\n", error);
        return 0;
    }
    return (int64_t)cell->version;
}

int64_t rt_builtin_versions(Runtime *rt, const char *name) {
    CodeCell *cell = name ? rt_find_cell_by_name(rt, name) : NULL;
    if (!cell) return 0;
    return (int64_t)(cell->history_count + (cell->code ? 1 : 0));
}

int64_t rt_builtin_revert(Runtime *rt, const char *name) {
    char error[256];
    if (!rt_revert_cell(rt, name, error, sizeof(error))) {
        fprintf(stderr, "edit: revert: %s\n", error);
        return 0;
    }
    CodeCell *cell = rt_find_cell_by_name(rt, name);
    return cell ? (int64_t)cell->version : 0;
}

int64_t rt_builtin_code_length(Runtime *rt, const char *name) {
    CodeCell *cell = name ? rt_find_cell_by_name(rt, name) : NULL;
    return (cell && cell->code) ? (int64_t)cell->code_length : -1;
}

int64_t rt_builtin_code_address(Runtime *rt, const char *name) {
    CodeCell *cell = name ? rt_find_cell_by_name(rt, name) : NULL;
    return (cell && cell->code) ? (int64_t)(uintptr_t)cell->code : 0;
}

int64_t rt_builtin_read_byte(Runtime *rt, const char *name, int64_t offset) {
    CodeCell *cell = name ? rt_find_cell_by_name(rt, name) : NULL;
    if (!cell || !cell->code || offset < 0 || (size_t)offset >= cell->code_length) return -1;
    return (int64_t)cell->code[offset];
}

int64_t rt_builtin_patch_byte(Runtime *rt, const char *name, int64_t offset, int64_t byte_value) {
    CodeCell *cell = name ? rt_find_cell_by_name(rt, name) : NULL;
    if (!cell || !cell->code || offset < 0) {
        fprintf(stderr, "edit: patch_byte: no machine code for :%s at %lld\n", name ? name : "?", (long long)offset);
        return 0;
    }
    uint8_t byte = (uint8_t)(byte_value & 0xff);
    char error[160];
    if (!codegen_patch_bytes(rt, cell, (size_t)offset, &byte, 1, "patch_hex", error, sizeof(error))) {
        fprintf(stderr, "edit: %s\n", error);
        return 0;
    }
    return (int64_t)cell->version;
}

int64_t rt_builtin_patch_bit(Runtime *rt, const char *name, int64_t byte_offset, int64_t bit_index, int64_t bit_value) {
    CodeCell *cell = name ? rt_find_cell_by_name(rt, name) : NULL;
    if (!cell || !cell->code || byte_offset < 0 || (size_t)byte_offset >= cell->code_length ||
        bit_index < 0 || bit_index > 7) {
        fprintf(stderr, "edit: patch_bit: offset or bit out of range for :%s\n", name ? name : "?");
        return 0;
    }
    uint8_t current = cell->code[byte_offset];
    uint8_t next = bit_value ? (uint8_t)(current | (1u << bit_index)) : (uint8_t)(current & ~(1u << bit_index));
    char note[64];
    snprintf(note, sizeof(note), "patch_bit bit %lld = %lld", (long long)bit_index, (long long)(bit_value ? 1 : 0));
    char error[160];
    if (!codegen_patch_bytes(rt, cell, (size_t)byte_offset, &next, 1, note, error, sizeof(error))) {
        fprintf(stderr, "edit: %s\n", error);
        return 0;
    }
    return (int64_t)cell->version;
}

int64_t rt_builtin_snapshot(Runtime *rt, const char *path) {
    if (!path) return 0;
    FILE *file = fopen(path, "w");
    if (!file) { perror("edit: snapshot"); return 0; }
    fprintf(file, "# edit snapshot: the program as it is right now\n\n");
    if (rt->attr_count > 0) {
        fprintf(file, "# @attributes (each value lives inside x86-64 instructions):\n");
        for (int i = 0; i < rt->attr_count; i++) {
            fprintf(file, "@%s = %lld\n", rt->attrs[i]->name, (long long)rt->attrs[i]->table[1]);
        }
        fputc('\n', file);
    }
    for (int i = 0; i < rt->cell_count; i++) {
        CodeCell *cell = rt->cells[i];
        if (!cell->ast) continue;
        fprintf(file, "# %s/%d (version %llu, %zu bytes of x86-64)\n",
                cell->name, cell->arity, (unsigned long long)cell->version, cell->code_length);
        rt->syntax->print_fndef(file, cell->ast);
        fputc('\n', file);
    }
    bool any_raw = false;
    for (int i = 0; i < rt->cell_count; i++) {
        CodeCell *cell = rt->cells[i];
        if (!cell->raw_patched || cell->patch_count == 0) continue;
        if (!any_raw) {
            fprintf(file, "# raw machine-code patches:\n");
            any_raw = true;
        }
        for (size_t p = 0; p < cell->patch_count; p++) {
            fprintf(file, "patch_hex(:%s, %zu, 0x%02x)  # was 0x%02x (%s)\n",
                    cell->name, cell->patches[p].offset,
                    cell->patches[p].new_byte, cell->patches[p].old_byte,
                    cell->patches[p].note);
        }
    }
    fclose(file);
    return 1;
}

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
        next_fn = fndef_clone(existing->ast);
        if (next_fn->clause_count == next_fn->clause_capacity) {
            size_t next_capacity = next_fn->clause_capacity ? next_fn->clause_capacity * 2 : 4;
            next_fn->clauses = realloc(next_fn->clauses, next_capacity * sizeof(FnClause));
            next_fn->clause_capacity = next_capacity;
        }
        memmove(&next_fn->clauses[1], &next_fn->clauses[0], next_fn->clause_count * sizeof(FnClause));
        next_fn->clauses[0] = new_clause;
        next_fn->clause_count++;
    } else {
        next_fn = calloc(1, sizeof(FnDef));
        if (!next_fn) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        next_fn->name = copy_string(tmpl->name);
        next_fn->is_cell = true;
        next_fn->param_count = new_clause.param_count;
        next_fn->clause_count = 1;
        next_fn->clause_capacity = 1;
        next_fn->clauses = calloc(1, sizeof(FnClause));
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
    for (int i = 0; i < rt->cell_count; i++) {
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
        snprintf(g_runtime_error, sizeof(g_runtime_error),
                 "undefined function %s/%d, called from %s", cell->name, cell->arity, caller);
    }
    raise_runtime_error();
}
