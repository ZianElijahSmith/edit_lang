/* From a tree to machine code, for x86-64 processors. arm64.c does the same for ARM64, function by function. Whatever changes here usually
 * has to change there too. Both are in every edit_lang: backend.c picks the one for this computer, or for --build --target the other one.
 *
 * It's a simple compiler. It goes through the tree once and writes instructions as it goes, with one rule that makes everything
 * else easy: after the code for any expression, its value is in the register rax. So "a + b" is: code for a, put rax away, code
 * for b, add the two. Values that are put away go on the stack, in "slots" of 8 bytes below rbp.
 *
 * What to know before changing something:
 *   - "Emitter" is everything about the function that's being compiled: its bytes so far, its variables, its first error.
 *   - An x86-64 instruction has 1 to 15 bytes. The names x64_... are functions that write one of them. Others are written out as
 *     bytes, with what they mean next to them. inspect_asm(:name) shows the result, and "objdump -d" can check it.
 *   - Calls follow the rules of Linux (System V): the first six arguments are in ARG_REGS, the result in rax, and any call may
 *     change the other registers. So nothing that's still needed may be only in a register when something is called.
 *   - A jump forward is written before its goal is known. It gets a 0, and x64_patch_rel32 fills it in later.
 *   - Nothing here runs the code. That's call_native_guarded in runtime.c.
 *
 * This file, codegen.c, is used by backend.c. What they use is declared in backend.h. */
#include "edit.h"
#include "builtins.h"
#include "backend.h"
#include "image.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/* These numbers are the processor's own: it has 16 registers, so a number has 4 bits. The lowest 3 go into one byte of an instruction
 * (reg & 7), and the 4th into another (reg >= 8). An enum without a name, because they are used as plain ints, to calculate with. */
enum {
    REG_RAX = 0,
    REG_RCX = 1,
    REG_RDX = 2,
    REG_RSP = 4,
    REG_RBP = 5,
    REG_RSI = 6,
    REG_RDI = 7,
    REG_R8  = 8,
    REG_R9  = 9,
    REG_R10 = 10,
    REG_R11 = 11
};

static const int ARG_REGS[EDIT_MAX_PARAMS] = {
    REG_RDI, REG_RSI, REG_RDX, REG_RCX, REG_R8, REG_R9
};

/* The name of a register, for the listing that inspect_asm shows. The processor only knows their numbers. */
static const char *reg_name(int reg) {
    switch (reg) {
        case REG_RAX: return "rax"; case REG_RCX: return "rcx";
        case REG_RDX: return "rdx"; case REG_RSP: return "rsp";
        case REG_RBP: return "rbp"; case REG_RSI: return "rsi";
        case REG_RDI: return "rdi"; case REG_R8:  return "r8";
        case REG_R9:  return "r9";  case REG_R10: return "r10";
        case REG_R11: return "r11"; default:      return "r?";
    }
}

typedef struct {
    char name[EDIT_MAX_NAME];   /* the text itself and not a pointer: nothing to free. The tokenizer refuses names that don't fit */
    int  rbp_offset;            /* 8, 16, 24, ...: how far below rbp. The minus only comes in when it's written into an instruction */
} LocalVar;

/* [first | rest]: where its values are, and the list it's made from */
typedef struct { const ListPattern *pattern; int base, value_slot; } PendingRest;
#define MAX_FAILS 64   /* the places where the patterns of one clause can say no */

/* The while, once and try blocks around the code being compiled. break and return jump out of them.
 * The jumps are kept as numbers (which one of e->insns), not as pointers: that array moves when it grows, and a pointer into it would then
 * be wrong. A Scope is a variable of the C function that compiles the block, so it's gone when that one returns. "outer" makes a chain of
 * them, from the innermost to the outermost. */
typedef struct Scope {
    bool          is_loop;
    bool          is_try;
    size_t       *sites;         /* a loop: the jumps of its breaks. once: every place that marks it as done */
    size_t        site_count;
    size_t        site_capacity;
    size_t       *continues;     /* a loop: the jumps of its continues */
    size_t        continue_count;
    size_t        continue_capacity;
    size_t        jump_offset;   /* once: the jump that gets rewritten */
    struct Scope *outer;
} Scope;

typedef struct {
    Runtime   *rt;
    CodeCell  *cell;         /* the function; NULL for top-level code */
    uint8_t   *buffer;       /* the machine code so far, in ordinary memory: it can grow and move, because nothing runs it here */
    size_t     length;
    size_t     capacity;

    InsnInfo  *insns;
    size_t     insn_count;
    size_t     insn_capacity;

    LocalVar   locals[EDIT_MAX_LOCALS];  /* a fixed array: nothing to free, and forgetting variables is only setting the count back */
    int        local_count;
    LocalVar   waiting[EDIT_MAX_LOCALS]; /* slots already set to 0, for variables first set in code that may not run */
    int        waiting_count;
    int        waiting_base;             /* a case or cond arm sees only its own */
    int        frame_bytes;
    bool       top_level;    /* top-level code: variables outside any def live in rt->variables */
    const char *file;        /* the loaded file this code is from, or NULL */
    const char *path;        /* its __file__, or NULL */
    const char *function;    /* its __function__, or NULL in top-level code */

    Scope     *scope;        /* the innermost while or once block */

    PendingRest rests[EDIT_MAX_PARAMS];   /* rest lists of the clause being compiled, that still have to be made */
    int         rest_count;

    CodeLink  *links;        /* the values in the code that are only right in this run (see note_link) */
    size_t     link_count;
    size_t     link_capacity;

    char      *error;
    size_t     error_size;
    bool       failed;
    int        current_line; /* source line of the expression being compiled */
} Emitter;

/* Notes the first error while compiling. After that nothing more is made (see "failed"), and the caller gets the message. */
static void emit_error(Emitter *emitter, const char *format, ...) {
    if (emitter->failed) return;
    va_list args;
    va_start(args, format);
    vsnprintf(emitter->error, emitter->error_size, format, args);
    va_end(args);
    emitter->failed = true;
}

/* "line 1: print(x) takes 1 argument, but got 0" */
static void emit_argument_count(Emitter *emitter, const Expr *call) {
    char message[200];
    describe_argument_count(call->as.call.callee, call->as.call.args.count, message, sizeof(message));
    emit_error(emitter, "line %d: %s", call->line, message);
}

/* Makes sure there's room for "extra" more bytes of machine code. */
static void emit_reserve(Emitter *emitter, size_t extra) {
    if (emitter->length + extra <= emitter->capacity) return;
    size_t next = emitter->capacity ? emitter->capacity * 2 : 256;
    while (next < emitter->length + extra) next *= 2;
    emitter->buffer = realloc(emitter->buffer, next);
    if (!emitter->buffer) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    emitter->capacity = next;
}

/* Adds one instruction: its bytes, and a line of text for inspect_asm.
 *
 *   size_t (the answer)   which instruction it is, for a jump that's filled in later. Not a pointer: e->insns can move
 *   bytes, count          bytes don't say where they end (0 is an ordinary one), so their number has to be passed too
 *   format, ...           as for printf */
static size_t emit_insn_tagged(Emitter *emitter, const uint8_t *bytes, size_t count,
                               bool is_prologue, bool is_epilogue, const char *format, ...) {
    size_t start = emitter->length;
    emit_reserve(emitter, count);
    memcpy(emitter->buffer + emitter->length, bytes, count);
    emitter->length += count;

    if (emitter->insn_count == emitter->insn_capacity) {
        size_t next = emitter->insn_capacity ? emitter->insn_capacity * 2 : 64;
        emitter->insns = realloc(emitter->insns, next * sizeof(InsnInfo));
        if (!emitter->insns) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        emitter->insn_capacity = next;
    }
    InsnInfo *info = &emitter->insns[emitter->insn_count++];
    info->offset = start;
    info->length = count;
    info->line = emitter->current_line;
    info->is_prologue = is_prologue;
    info->is_epilogue = is_epilogue;
    va_list args;
    va_start(args, format);
    vsnprintf(info->nasm, sizeof(info->nasm), format, args);
    va_end(args);
    return emitter->insn_count - 1;
}

#define emit_insn(e, b, n, ...) emit_insn_tagged((e), (b), (n), false, false, __VA_ARGS__)

/* Writes a number as 4 bytes, the lowest first: that's how x86-64 stores numbers ("little-endian").
 * *(uint32_t *)dest = value looks shorter, but C only allows it where a uint32_t could be: at an address that's a multiple of 4. The number
 * in an instruction can start at any byte. And this way the order is right on every computer that edit is compiled for. */
static void put_u32(uint8_t *dest, uint32_t value) {
    dest[0] = (uint8_t)(value & 0xff);
    dest[1] = (uint8_t)((value >> 8) & 0xff);
    dest[2] = (uint8_t)((value >> 16) & 0xff);
    dest[3] = (uint8_t)((value >> 24) & 0xff);
}

/* The same with 8 bytes. */
static void put_u64(uint8_t *dest, uint64_t value) {
    put_u32(dest, (uint32_t)(value & 0xffffffffu));
    put_u32(dest + 4, (uint32_t)(value >> 32));
}

/* Takes 8 more bytes on the stack, for a variable or for a value that's needed later. A slot is named by how far it is below rbp, the register
 * that stays the same during the whole function. */
static int alloc_slot(Emitter *emitter) {
    emitter->frame_bytes += 8;
    return emitter->frame_bytes;
}

/* Several slots next to each other, for when C code gets their address and goes through them. */
static int alloc_slots_contiguous(Emitter *emitter, int count) {
    if (count <= 0) return 0;
    emitter->frame_bytes += count * 8;
    return emitter->frame_bytes;
}

/* The slot of a variable, or -1. It looks from the newest to the oldest: an inner one with the same name is found first. */
static int find_local(const Emitter *emitter, const char *name) {
    for (int i = emitter->local_count - 1; i >= 0; i--) {
        if (strcmp(emitter->locals[i].name, name) == 0) return emitter->locals[i].rbp_offset;
    }
    return -1;
}

/* The slot kept for a variable that code which may not run (an if, a while, ...) is going to set. */
static int find_waiting(const Emitter *emitter, const char *name) {
    for (int i = emitter->waiting_count - 1; i >= emitter->waiting_base; i--) {
        if (strcmp(emitter->waiting[i].name, name) == 0) return emitter->waiting[i].rbp_offset;
    }
    return -1;
}

/* From here on, this name means this slot. */
static int bind_local_to_slot(Emitter *emitter, const char *name, int slot) {
    if (emitter->local_count >= EDIT_MAX_LOCALS) {
        emit_error(emitter, "too many local variables (max %d)", EDIT_MAX_LOCALS);
        return slot;
    }
    snprintf(emitter->locals[emitter->local_count].name, EDIT_MAX_NAME, "%s", name);
    emitter->locals[emitter->local_count].rbp_offset = slot;
    emitter->local_count++;
    return slot;
}

/* The slot of a variable, with a new one if it's the first time. */
static int get_or_alloc_local(Emitter *emitter, const char *name) {
    int offset = find_local(emitter, name);
    if (offset >= 0) return offset;
    int waiting = find_waiting(emitter, name);
    return bind_local_to_slot(emitter, name, waiting >= 0 ? waiting : alloc_slot(emitter));
}

/* ---------- x86-64 Instruction Encoders ---------- */

/* Puts a register into a slot. The bytes of an instruction, as in the manual of the processor: 48 or 4c says "64 bits" (and which half of the
 * registers), 89 is "store", the next byte says which register and that the address is rbp plus a number, and then comes that number. */
static void x64_mov_rbp_from_reg(Emitter *e, int rbp_offset, int reg) {
    uint8_t b[7];
    b[0] = (reg >= 8) ? 0x4c : 0x48;
    b[1] = 0x89;
    b[2] = (uint8_t)(0x85 | ((reg & 7) << 3));          /* C calculates with ints, also with bytes. The cast: only the lowest 8 bits */
    put_u32(b + 3, (uint32_t)(int32_t)(-rbp_offset));   /* the same 32 bits without the sign, to take them apart: -8 is f8 ff ff ff */
    emit_insn(e, b, 7, "mov [rbp - %d], %s", rbp_offset, reg_name(reg));
}

/* The other way: from a slot into a register. Only the second byte differs (8b, "load"). */
static void x64_mov_reg_from_rbp(Emitter *e, int reg, int rbp_offset) {
    uint8_t b[7];
    b[0] = (reg >= 8) ? 0x4c : 0x48;
    b[1] = 0x8b;
    b[2] = (uint8_t)(0x85 | ((reg & 7) << 3));
    put_u32(b + 3, (uint32_t)(int32_t)(-rbp_offset));
    emit_insn(e, b, 7, "mov %s, [rbp - %d]", reg_name(reg), rbp_offset);
}

/* The address of a slot, and not what's in it. */
static void x64_lea_rdx_rbp(Emitter *e, int rbp_offset) {
    uint8_t b[7];
    b[0] = 0x48; b[1] = 0x8d; b[2] = 0x95;
    put_u32(b + 3, (uint32_t)(int32_t)(-rbp_offset));
    emit_insn(e, b, 7, "lea rdx, [rbp - %d]", rbp_offset);
}

/* Puts a number into rax, where every result goes. If it fits into 32 bits there's a shorter instruction. That one repeats the sign in the
 * upper 32 bits, so the test has to be with a sign too: INT32_MIN to INT32_MAX, and not 0 to UINT32_MAX.
 * (long long)value: int64_t is a "long" on Linux, and %lld is for a "long long". Both have 64 bits, but the compiler warns about it. */
static void x64_mov_rax_imm(Emitter *e, int64_t value) {
    if (value >= INT32_MIN && value <= INT32_MAX) {
        uint8_t b[7];
        b[0] = 0x48; b[1] = 0xc7; b[2] = 0xc0;
        put_u32(b + 3, (uint32_t)(int32_t)value);
        emit_insn(e, b, 7, "mov rax, %lld", (long long)value);
    } else {
        uint8_t b[10];
        b[0] = 0x48; b[1] = 0xb8;
        put_u64(b + 2, (uint64_t)value);
        emit_insn(e, b, 10, "mov rax, 0x%llx", (unsigned long long)value);
    }
}

/* Puts any 64-bit number into any register: 10 bytes, 8 of them the number itself. It gives the number of the instruction, for code that changes
 * the value later. uint64_t, because it can be anything: a number, an address, the bits of a decimal. Here it's only 8 bytes to write. */
static size_t x64_mov_reg_imm64(Emitter *e, int reg, uint64_t value, const char *comment) {
    uint8_t b[10];
    b[0] = (reg >= 8) ? 0x49 : 0x48;
    b[1] = (uint8_t)(0xb8 + (reg & 7));
    put_u64(b + 2, value);
    if (comment) {
        return emit_insn(e, b, 10, "mov %s, 0x%llx  ; %s", reg_name(reg), (unsigned long long)value, comment);
    }
    return emit_insn(e, b, 10, "mov %s, 0x%llx", reg_name(reg), (unsigned long long)value);
}

/* Remembers that the instruction "insn_index" has an 8-byte value in it that's only right in this run of edit: an address, or an @name.
 * --build writes the code into a file, and image.c has to put another value there each time that program starts. */
static void note_link(Emitter *e, size_t insn_index, LinkKind kind, uint64_t value) {
    if (e->link_count == e->link_capacity) {
        size_t next = e->link_capacity ? e->link_capacity * 2 : 32;
        e->links = realloc(e->links, next * sizeof(CodeLink));
        if (!e->links) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        e->link_capacity = next;
    }
    e->links[e->link_count++] = (CodeLink){ .kind = kind, .offset = e->insns[insn_index].offset + 2, .value = value };   /* the value comes after 2 bytes */
}

/* x64_mov_reg_imm64 for an address. Every address has to go through here: with x64_mov_reg_imm64 the code would work today, and crash in a
 * program made with --build. */
static void x64_mov_reg_address(Emitter *e, int reg, uint64_t address, const char *comment) {
    note_link(e, x64_mov_reg_imm64(e, reg, address, comment), LINK_ADDRESS, address);
}

/* Calls a C function. Its address goes into r10 first: a direct call only reaches 2 GB far, and edit's own code can be further away.
 * void *target: these functions all have different parameters, and only the address matters here. The callers write
 * (void *)(uintptr_t)rt_try_end, because C itself doesn't promise that the address of a function fits in a void *. On Linux it does, and
 * the way through a number says that it's meant. */
static void x64_call_abs(Emitter *e, const void *target, const char *label) {
    x64_mov_reg_address(e, REG_R10, (uint64_t)(uintptr_t)target, label);
    uint8_t b[3] = { 0x41, 0xff, 0xd2 };
    emit_insn(e, b, 3, "call r10  ; %s", label);
}

/* The end of a function: gives the stack back and returns. */
static void x64_epilogue(Emitter *e) {
    uint8_t mov_sp_bp[3] = { 0x48, 0x89, 0xec };
    uint8_t pop_rbp[1]   = { 0x5d };
    uint8_t ret_op[1]    = { 0xc3 };
    emit_insn_tagged(e, mov_sp_bp, 3, false, true, "mov rsp, rbp");
    emit_insn_tagged(e, pop_rbp,   1, false, true, "pop rbp");
    emit_insn_tagged(e, ret_op,    1, false, true, "ret");
}

/* A jump whose goal isn't known yet, because the code there hasn't been made. It has zeros in it for now. x64_patch_rel32 fills in the distance
 * later. cc is a uint8_t because it's a byte of the instruction, the second one: 0x84 jumps if zero, 0x85 if not, 0x8d if greater or
 * equal. */
static size_t x64_emit_jcc_placeholder(Emitter *e, uint8_t cc, const char *mnem) {
    uint8_t b[6] = { 0x0f, cc, 0, 0, 0, 0 };
    return emit_insn(e, b, 6, "%s <pending>", mnem);
}
static size_t x64_emit_jz_placeholder(Emitter *e)  { return x64_emit_jcc_placeholder(e, 0x84, "jz"); }
static size_t x64_emit_jnz_placeholder(Emitter *e) { return x64_emit_jcc_placeholder(e, 0x85, "jnz"); }
static size_t x64_emit_jump_placeholder(Emitter *e) {
    uint8_t b[5] = { 0xe9, 0, 0, 0, 0 };
    return emit_insn(e, b, 5, "jmp <pending>");
}

/* Now the goal is known: writes the distance, counted from the end of the jump. */
static void x64_patch_rel32(Emitter *e, size_t insn_index, size_t target_offset, const char *mnem) {
    InsnInfo *info = &e->insns[insn_index];
    size_t disp_pos = info->offset + info->length - 4;
    /* A loop jumps back, so the distance can be negative, and with two size_t it would be a huge number. So: first a type with a sign, then
     * subtract. int32_t, because the instruction has 4 bytes for it. */
    int32_t rel = (int32_t)((int64_t)target_offset - (int64_t)(info->offset + info->length));
    put_u32(e->buffer + disp_pos, (uint32_t)rel);
    snprintf(info->nasm, sizeof(info->nasm), "%s +0x%zx", mnem, target_offset);
}

/* ---------- Expression Compilation ---------- */

static void emit_expr(Emitter *e, const Expr *expr, bool tail);
static int emit_bytes_match(Emitter *e, const Expr *pattern, int value_slot, bool must);

/* The builtin table (names, arities, C functions) is shared by every backend: builtins.c */

/* load_* / store_* compile to single instructions: the word is used as an address,
 * exactly as written. Smaller loads fill the rest of the word with zeros (unsigned). */
static void emit_memory_builtin(Emitter *e, const Expr *expr) {
    const char *name = expr->as.call.callee;
    size_t argc = expr->as.call.args.count;
    const MemoryAccess *access = find_memory_access(name);
    bool is_load = access->is_load;
    if (argc != (is_load ? 1u : 2u)) {
        emit_argument_count(e, expr);
        return;
    }
    emit_expr(e, expr->as.call.args.items[0], false);
    if (e->failed) return;
    if (is_load) {
        switch (access->size) {
            case 1: { uint8_t b[4] = { 0x48, 0x0f, 0xb6, 0x00 }; emit_insn(e, b, 4, "movzx rax, byte [rax]  ; load_byte"); break; }
            case 2: { uint8_t b[3] = { 0x0f, 0xb7, 0x00 };       emit_insn(e, b, 3, "movzx eax, word [rax]  ; load_16"); break; }
            case 4: { uint8_t b[2] = { 0x8b, 0x00 };             emit_insn(e, b, 2, "mov eax, [rax]  ; load_32 (clears the top half)"); break; }
            default: { uint8_t b[3] = { 0x48, 0x8b, 0x00 };      emit_insn(e, b, 3, "mov rax, [rax]  ; load_word"); break; }
        }
        return;
    }
    int address_slot = alloc_slot(e);
    x64_mov_rbp_from_reg(e, address_slot, REG_RAX);
    emit_expr(e, expr->as.call.args.items[1], false);
    if (e->failed) return;
    uint8_t mov_rcx_rax[3] = { 0x48, 0x89, 0xc1 };
    emit_insn(e, mov_rcx_rax, 3, "mov rcx, rax");
    x64_mov_reg_from_rbp(e, REG_RAX, address_slot);
    switch (access->size) {
        case 1: { uint8_t b[2] = { 0x88, 0x08 };       emit_insn(e, b, 2, "mov [rax], cl  ; store_byte"); break; }
        case 2: { uint8_t b[3] = { 0x66, 0x89, 0x08 }; emit_insn(e, b, 3, "mov [rax], cx  ; store_16"); break; }
        case 4: { uint8_t b[2] = { 0x89, 0x08 };       emit_insn(e, b, 2, "mov [rax], ecx  ; store_32"); break; }
        default: { uint8_t b[3] = { 0x48, 0x89, 0x08 }; emit_insn(e, b, 3, "mov [rax], rcx  ; store_word"); break; }
    }
    uint8_t mov_rax_rcx[3] = { 0x48, 0x89, 0xc8 };
    emit_insn(e, mov_rax_rcx, 3, "mov rax, rcx  ; the stored value");
}

/* A call of one of the C functions behind the builtins. Every argument is worked out and put into a slot first; only then do they go into the
 * registers, because working out the next one uses those registers too. */
static void emit_c_call(Emitter *e, bool pass_rt, void *fn, const char *label, const ExprList *args) {
    size_t argc = args->count;
    int slots[EDIT_MAX_ARGS];
    for (size_t i = 0; i < argc; i++) {
        emit_expr(e, args->items[i], false);
        if (e->failed) return;
        slots[i] = alloc_slot(e);
        x64_mov_rbp_from_reg(e, slots[i], REG_RAX);
    }
    int reg_index = 0;
    if (pass_rt) {
        x64_mov_reg_address(e, ARG_REGS[reg_index++], (uint64_t)(uintptr_t)e->rt, "runtime");
    }
    for (size_t i = 0; i < argc; i++) {
        x64_mov_reg_from_rbp(e, ARG_REGS[reg_index++], slots[i]);
    }
    x64_call_abs(e, fn, label);
}

/* A call of a builtin. A few, like load8, become instructions right here. The others are in the table of builtins.c. */
static void emit_builtin_call(Emitter *e, const Expr *expr) {
    const char *name = expr->as.call.callee;
    size_t argc = expr->as.call.args.count;

    if (is_memory_name(name)) { emit_memory_builtin(e, expr); return; }
    /* One instruction each: call a C function for this, and the call would take longer than the work. */
    if (is_byte_swap_name(name)) {
        if (argc != 1) { emit_argument_count(e, expr); return; }
        emit_expr(e, expr->as.call.args.items[0], false);
        if (e->failed) return;
        if (strcmp(name, "byte_swap") == 0) {
            uint8_t b[3] = { 0x48, 0x0f, 0xc8 }; emit_insn(e, b, 3, "bswap rax  ; byte_swap");
        } else if (strcmp(name, "byte_swap_32") == 0) {
            uint8_t b[2] = { 0x0f, 0xc8 }; emit_insn(e, b, 2, "bswap eax  ; byte_swap_32 (clears the top half)");
        } else {
            uint8_t rotate[4] = { 0x66, 0xc1, 0xc0, 0x08 }; emit_insn(e, rotate, 4, "rol ax, 8  ; byte_swap_16");
            uint8_t extend[3] = { 0x0f, 0xb7, 0xc0 };      emit_insn(e, extend, 3, "movzx eax, ax");
        }
        return;
    }

    /* patch_hex(:f, offset, a, b, c): any number of bytes, so it can't be in the table. It becomes one call for each byte, at offset, offset +
     * 1 and so on. */
    if (strcmp(name, "patch_byte") == 0 || strcmp(name, "patch_hex") == 0 || strcmp(name, "poke") == 0) {
        if (argc < 3) { emit_argument_count(e, expr); return; }
        int s_fn = alloc_slot(e);
        int s_offset = alloc_slot(e);
        emit_expr(e, expr->as.call.args.items[0], false);
        x64_mov_rbp_from_reg(e, s_fn, REG_RAX);
        emit_expr(e, expr->as.call.args.items[1], false);
        x64_mov_rbp_from_reg(e, s_offset, REG_RAX);

        for (size_t k = 2; k < argc; k++) {
            int s_value = alloc_slot(e);
            emit_expr(e, expr->as.call.args.items[k], false);
            x64_mov_rbp_from_reg(e, s_value, REG_RAX);

            x64_mov_reg_from_rbp(e, REG_RAX, s_offset);
            if (k > 2) {
                int s_delta = alloc_slot(e);
                x64_mov_rbp_from_reg(e, s_delta, REG_RAX);
                x64_mov_rax_imm(e, (int64_t)(k - 2));
                uint8_t mov_rcx_rax[3] = { 0x48, 0x89, 0xc1 };
                emit_insn(e, mov_rcx_rax, 3, "mov rcx, rax");
                x64_mov_reg_from_rbp(e, REG_RAX, s_delta);
                uint8_t add_ac[3] = { 0x48, 0x01, 0xc8 };
                emit_insn(e, add_ac, 3, "add rax, rcx");
            }
            int s_current = alloc_slot(e);
            x64_mov_rbp_from_reg(e, s_current, REG_RAX);

            x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
            x64_mov_reg_from_rbp(e, REG_RSI, s_fn);
            x64_mov_reg_from_rbp(e, REG_RDX, s_current);
            x64_mov_reg_from_rbp(e, REG_RCX, s_value);
            x64_call_abs(e, (void *)(uintptr_t)rt_builtin_patch_byte, "rt_builtin_patch_byte");
        }
        return;
    }

    /* All others: look it up by its name, then by its name with this many values. */
    const Builtin *builtin = find_builtin(name);
    if (!builtin) { emit_error(e, "line %d: unknown builtin '%s'", expr->line, name); return; }
    builtin = find_builtin_call(name, argc);
    if (!builtin) {
        emit_argument_count(e, expr);
        return;
    }
    emit_c_call(e, builtin->pass_rt, (void *)(uintptr_t)builtin->function, builtin->label, &expr->as.call.args);
}

/* Checks the list of jumps to be filled in. */
static bool room_for_jump(Emitter *e, size_t count, size_t most) {
    if (count < most) return true;
    emit_error(e, "line %d: this pattern has too many parts", e->current_line);
    return false;
}

/* rt_list_match and the others: runtime, pattern, slots, and what else they take.
 * int must, and not bool, because there are three answers: 1, 0, and -1 for a function that doesn't have this parameter. value_slot is 0
 * for "none": the first slot is 8, so 0 can't be one. */
static void emit_list_call(Emitter *e, const ListPattern *pattern, int base, int value_slot, int must, void *function, const char *label) {
    x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
    x64_mov_reg_address(e, REG_RSI, (uint64_t)(uintptr_t)pattern, "[...] as a pattern");
    x64_lea_rdx_rbp(e, base);
    if (value_slot) x64_mov_reg_from_rbp(e, REG_RCX, value_slot);
    if (must >= 0) x64_mov_reg_imm64(e, REG_R8, (uint64_t)must, must ? "it has to fit" : "it may not fit");
    x64_call_abs(e, function, label);
}

/* A jump that's taken if rax is 0. In edit, 0 is false and everything else is true. */
static size_t emit_jump_if_zero(Emitter *e) {
    uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
    emit_insn(e, test_aa, 3, "test rax, rax");
    return x64_emit_jz_placeholder(e);
}

/* The values are in their slots if it fits. The rests aren't made yet: emit_rests_and_guard does that when all the patterns fit.
 * fail_jumps is an array of the caller, with room for max_fails. fail_count is an address, because all the patterns of a clause add their
 * jumps to the same array, one after the other: each goes on where the one before it stopped. */
static void emit_list_pattern(Emitter *e, const Expr *pattern, int value_slot, size_t *fail_jumps, size_t *fail_count, size_t max_fails) {
    const ListPattern *made = rt_make_list_pattern(e->rt, pattern);
    size_t count = rt_list_pattern_count(made);
    int base = alloc_slots_contiguous(e, count ? (int)count : 1);
    emit_list_call(e, made, base, value_slot, 0, (void *)(uintptr_t)rt_list_match, "rt_list_match");
    if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_jump_if_zero(e);
    bool has_rest = false;
    for (size_t i = 0; i < count && !e->failed; i++) {
        bool is_rest;
        const char *name = rt_list_pattern_name(made, i, &is_rest);
        int slot = base - (int)i * 8, existing = find_local(e, name);
        has_rest = has_rest || is_rest;
        if (is_rest) continue;
        if (existing >= 0) {
            x64_mov_reg_from_rbp(e, REG_RAX, slot);
            x64_mov_reg_from_rbp(e, REG_RCX, existing);
            uint8_t cmp[3] = { 0x48, 0x39, 0xc8 };
            emit_insn(e, cmp, 3, "cmp rax, rcx");
            if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = x64_emit_jnz_placeholder(e);
        } else bind_local_to_slot(e, name, slot);
    }
    if (has_rest && e->rest_count < EDIT_MAX_PARAMS) e->rests[e->rest_count++] = (PendingRest){ made, base, value_slot };
}

static void emit_expr(Emitter *e, const Expr *expr, bool tail);

/* After the patterns of a clause: makes the rest lists, and runs its "when". If that says no, they are given back. */
static void emit_rests_and_guard(Emitter *e, const Expr *guard, size_t *fail_jumps, size_t *fail_count, size_t max_fails) {
    PendingRest rests[EDIT_MAX_PARAMS];
    int rest_count = e->rest_count;
    memcpy(rests, e->rests, sizeof(rests));
    e->rest_count = 0;
    for (int r = 0; r < rest_count; r++) {
        emit_list_call(e, rests[r].pattern, rests[r].base, rests[r].value_slot, -1, (void *)(uintptr_t)rt_list_rests, "rt_list_rests");
        for (size_t i = 0; i < rt_list_pattern_count(rests[r].pattern); i++) {
            bool is_rest;
            const char *name = rt_list_pattern_name(rests[r].pattern, i, &is_rest);
            if (is_rest) bind_local_to_slot(e, name, rests[r].base - (int)i * 8);
        }
    }
    if (!guard) return;
    emit_expr(e, guard, false);
    if (e->failed) return;
    if (rest_count > 0) {
        uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
        emit_insn(e, test_aa, 3, "test rax, rax");
        size_t to_body = x64_emit_jnz_placeholder(e);
        for (int r = 0; r < rest_count; r++) emit_list_call(e, rests[r].pattern, rests[r].base, 0, -1, (void *)(uintptr_t)rt_list_drop_rests, "rt_list_drop_rests");
        x64_mov_rax_imm(e, 0);
        if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_jump_if_zero(e);
        x64_patch_rel32(e, to_body, e->length, "jnz");
        return;
    }
    if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_jump_if_zero(e);
}

/* Code that compares the value in a slot with a pattern, and jumps away if it doesn't fit. Those jumps are collected in fail_jumps: they lead to
 * the next clause, wherever that will be. */
static void emit_pattern_match(Emitter *e, const Expr *pat, int value_slot, size_t *fail_jumps, size_t *fail_count, size_t max_fails) {
    /* A name takes any value: it simply becomes the name of that slot, without a single instruction. But if it already has a value
     * in this function, as in f(x, x) or a case on something else, it only fits that value. */
    if (pat->kind == EXPR_VAR) {
        if (strcmp(pat->as.var.name, "_") == 0) return;
        int existing = find_local(e, pat->as.var.name);
        if (existing >= 0) {
            x64_mov_reg_from_rbp(e, REG_RAX, value_slot);
            x64_mov_reg_from_rbp(e, REG_RCX, existing);
            uint8_t cmp[3] = { 0x48, 0x39, 0xc8 };
            emit_insn(e, cmp, 3, "cmp rax, rcx");
            if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = x64_emit_jnz_placeholder(e);
        } else {
            bind_local_to_slot(e, pat->as.var.name, value_slot);
        }
        return;
    }
    /* A number: compare all 64 bits. */
    if (pat->kind == EXPR_INT || pat->kind == EXPR_FLOAT) {
        x64_mov_rax_imm(e, pat->as.int_value);
        uint8_t mov_rcx_rax[3] = { 0x48, 0x89, 0xc1 };
        emit_insn(e, mov_rcx_rax, 3, "mov rcx, rax");
        x64_mov_reg_from_rbp(e, REG_RAX, value_slot);
        uint8_t cmp[3] = { 0x48, 0x39, 0xc8 };
        emit_insn(e, cmp, 3, "cmp rax, rcx");
        if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = x64_emit_jnz_placeholder(e);
        return;
    }
    /* An atom is there only once in memory, so comparing addresses is enough. */
    if (pat->kind == EXPR_ATOM) {
        int64_t ptr = rt_intern_string(e->rt, pat->as.string_value);
        x64_mov_reg_address(e, REG_RCX, (uint64_t)ptr, pat->as.string_value);
        x64_mov_reg_from_rbp(e, REG_RAX, value_slot);
        uint8_t cmp[3] = { 0x48, 0x39, 0xc8 };
        emit_insn(e, cmp, 3, "cmp rax, rcx");
        if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = x64_emit_jnz_placeholder(e);
        return;
    }
    /* A text can be there more than once, so a C function compares the letters. */
    if (pat->kind == EXPR_STRING) {
        int64_t ptr = rt_intern_string(e->rt, pat->as.string_value);
        x64_mov_reg_from_rbp(e, REG_RDI, value_slot);
        x64_mov_reg_address(e, REG_RSI, (uint64_t)ptr, pat->as.string_value);
        x64_call_abs(e, (void *)(uintptr_t)rt_text_fits, "rt_text_fits");
        uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
        emit_insn(e, test_aa, 3, "test rax, rax");
        if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = x64_emit_jz_placeholder(e);
        return;
    }
    /* <<...>>: a C function takes the binary apart, and says if it fits. */
    if (pat->kind == EXPR_BYTES) {
        int base = emit_bytes_match(e, pat, value_slot, false);
        if (e->failed) return;
        uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
        emit_insn(e, test_aa, 3, "test rax, rax");
        if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = x64_emit_jz_placeholder(e);
        for (size_t i = 0; i < pat->as.bytes.items.count; i++) {
            const Expr *item = pat->as.bytes.items.items[i];
            if (item->kind == EXPR_VAR && strcmp(item->as.var.name, "_") != 0) bind_local_to_slot(e, item->as.var.name, base - (int)i * 8);
        }
        return;
    }
    if (pat->kind == EXPR_LIST) { emit_list_pattern(e, pat, value_slot, fail_jumps, fail_count, max_fails); return; }
    emit_error(e, "unsupported pattern kind");
}

/* Before code that may not run: a variable it's the first to set starts as 0 (nil), the same as
 * a top-level variable. Without this, reading it later would give whatever was on the stack.
 * void *context is the Emitter: expr_visit_assigns calls this function, and ast.c doesn't know what an Emitter is. */
static void start_at_zero(void *context, const char *name) {
    Emitter *e = context;
    if (e->failed || e->top_level || find_local(e, name) >= 0 || find_waiting(e, name) >= 0) return;
    if (e->waiting_count >= EDIT_MAX_LOCALS) {
        emit_error(e, "too many local variables (max %d)", EDIT_MAX_LOCALS);
        return;
    }
    int slot = alloc_slot(e);
    LocalVar *waiting = &e->waiting[e->waiting_count++];
    snprintf(waiting->name, EDIT_MAX_NAME, "%s", name);
    waiting->rbp_offset = slot;
    x64_mov_rax_imm(e, 0);
    x64_mov_rbp_from_reg(e, slot, REG_RAX);
    char *text = e->insns[e->insn_count - 1].nasm;
    size_t used = strlen(text);
    snprintf(text + used, sizeof(e->insns[0].nasm) - used, "  ; %s starts as 0", name);
}

/* name = the value in rax */
static void store_variable(Emitter *e, const char *name) {
    if (e->top_level && find_local(e, name) < 0) {
        /* a top-level variable: store it at its fixed address, where the next input finds it */
        TopVariable *variable = rt_get_or_create_variable(e->rt, name);
        x64_mov_reg_address(e, REG_RCX, (uint64_t)(uintptr_t)&variable->value, name);
        uint8_t store[3] = { 0x48, 0x89, 0x01 };
        emit_insn(e, store, 3, "mov [rcx], rax  ; %s", name);
        return;
    }
    x64_mov_rbp_from_reg(e, get_or_alloc_local(e, name), REG_RAX);
}

static void emit_expr_inner(Emitter *e, const Expr *expr, bool tail);

/* Adds a number to a list that grows. The list, its count and its capacity belong to the caller, and all three can change: the list too,
 * because realloc can move it. So this gets the address of each, and the address of a "size_t *" is a "size_t **". */
static void add_to(size_t **sites, size_t *count, size_t *capacity, size_t site) {
    if (*count == *capacity) {
        *capacity = *capacity ? *capacity * 2 : 4;
        *sites = realloc(*sites, *capacity * sizeof(size_t));
        if (!*sites) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    }
    (*sites)[(*count)++] = site;
}

/* Adds a jump that leaves this block. */
static void add_site(Scope *scope, size_t site) { add_to(&scope->sites, &scope->site_count, &scope->site_capacity, site); }
static void free_scope(Scope *scope) { free(scope->sites); free(scope->continues); }

/* A once has to be marked as done and a try has to be closed, so there is work left after the last call. */
static bool inside_once_or_try(const Emitter *e) {
    for (const Scope *scope = e->scope; scope; scope = scope->outer) if (!scope->is_loop) return true;
    return false;
}

/* Rewrites the jump in front of a once block, so the block never runs again. Keeps the value in rax. */
static void emit_once_done(Emitter *e, Scope *once) {
    size_t mov_index = x64_mov_reg_imm64(e, REG_R11, 0, "once rw patch site");
    note_link(e, mov_index, LINK_WRITABLE, once->jump_offset);   /* the address isn't known yet: finalize_to_arena writes it */

    uint8_t patch_imm[7] = { 0x41, 0xc7, 0x03, 0, 0, 0, 0 };
    add_site(once, emit_insn(e, patch_imm, 7, "mov dword [r11], <skip>"));
}

/* The error handler of a try is no longer wanted. Keeps the value in rax. */
static void emit_try_done(Emitter *e) {
    uint8_t mov_rdi_rax[3] = { 0x48, 0x89, 0xc7 };
    emit_insn(e, mov_rdi_rax, 3, "mov rdi, rax");
    x64_call_abs(e, (void *)(uintptr_t)rt_try_end, "rt_try_end  ; no error: gives the value back");
}

/* What has to happen when a return or break jumps out of a try or once. */
static void emit_leave(Emitter *e, Scope *scope) {
    if (scope->is_try) emit_try_done(e);
    else emit_once_done(e, scope);
}

/* break and continue: finds the loop around it, and leaves everything in between properly. */
static void emit_break(Emitter *e, const Expr *expr) {   /* and continue */
    bool goes_on = expr->kind == EXPR_CONTINUE;
    Scope *loop = e->scope;
    while (loop && !loop->is_loop) loop = loop->outer;
    if (!loop) { emit_error(e, "line %d: %s only works inside a while or a for", expr->line, goes_on ? "continue" : "break"); return; }
    for (Scope *scope = e->scope; scope != loop; scope = scope->outer) emit_leave(e, scope);
    if (goes_on) add_to(&loop->continues, &loop->continue_count, &loop->continue_capacity, x64_emit_jump_placeholder(e));
    else add_site(loop, x64_emit_jump_placeholder(e));
}

/* return x. A tail call isn't possible inside a try: the try has to be closed after the call. */
static void emit_return(Emitter *e, const Expr *expr) {
    if (e->top_level) {
        emit_error(e, "line %d: return only works inside a function (exit(code) ends the program)", expr->line);
        return;
    }
    if (expr->as.return_expr.value) emit_expr(e, expr->as.return_expr.value, !inside_once_or_try(e));
    else x64_mov_rax_imm(e, 0);
    if (e->failed) return;
    for (Scope *scope = e->scope; scope; scope = scope->outer) if (!scope->is_loop) emit_leave(e, scope);
    x64_epilogue(e);
}

/* The variables outside a func that it uses become its captures, if they're there. */
typedef struct { Emitter *e; FnDef *fn; } CaptureSearch;
/* Notes a variable from outside that a func uses. */
static void capture_name(void *context, const char *name) {
    CaptureSearch *search = context;
    Emitter *e = search->e;
    if (find_local(e, name) < 0 && !(e->top_level && rt_find_variable(e->rt, name))) return;   /* not there: an error in its own code */
    ExprList *captures = &search->fn->captures;
    for (size_t i = 0; i < captures->count; i++) if (strcmp(captures->items[i]->as.var.name, name) == 0) return;
    Expr *variable = expr_new(EXPR_VAR, e->current_line);
    variable->as.var.name = copy_string(name);
    expr_list_push(captures, variable);
}

/* func x -> ... end: compiles it as a function of its own, then makes a value at run time from its code and copies of the outside variables. */
static void emit_func(Emitter *e, const Expr *expr) {
    FnDef *fn = fndef_from_func(expr, e->file, e->path);
    CaptureSearch search = { .e = e, .fn = fn };
    expr_visit_outside_names(expr, capture_name, &search);
    CodeCell *cell = rt_compile_func(e->rt, fn, e->error, e->error_size);
    if (!cell) { e->failed = true; return; }
    const ExprList *captures = &cell->ast->captures;
    if (captures->count == 0) {
        x64_mov_reg_address(e, REG_RAX, (uint64_t)(uintptr_t)cell->trampoline, "a func");
        return;
    }
    int base = alloc_slots_contiguous(e, (int)captures->count);
    for (size_t i = 0; i < captures->count; i++) {
        emit_expr(e, captures->items[i], false);
        if (e->failed) return;
        x64_mov_rbp_from_reg(e, base - (int)i * 8, REG_RAX);
    }
    x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
    x64_mov_reg_address(e, REG_RSI, (uint64_t)(uintptr_t)cell, "a func");
    x64_lea_rdx_rbp(e, base);
    x64_call_abs(e, (void *)(uintptr_t)rt_func_new, "rt_func_new  ; the func, with the variables it uses");
}

/* Takes the binary in value_slot apart: rax is 1 if it fits, and then every item has its value in slot base - i * 8.
 * must: an error if it doesn't fit. */
static int emit_bytes_match(Emitter *e, const Expr *pattern, int value_slot, bool must) {
    size_t count = pattern->as.bytes.items.count;
    int base = alloc_slots_contiguous(e, count ? (int)count : 1);
    for (size_t i = 0; i < count; i++) {
        const Expr *size = pattern->as.bytes.sizes[i];
        if (!size || (size->kind == EXPR_VAR && bytes_name_index(pattern, i, size->as.var.name) >= 0)) continue;
        emit_expr(e, size, false);
        if (e->failed) return base;
        x64_mov_rbp_from_reg(e, base - (int)i * 8, REG_RAX);
    }
    x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
    x64_mov_reg_address(e, REG_RSI, (uint64_t)(uintptr_t)rt_make_bytes_pattern(e->rt, pattern), "<<...>> as a pattern");
    x64_lea_rdx_rbp(e, base);
    x64_mov_reg_from_rbp(e, REG_RCX, value_slot);
    x64_mov_reg_imm64(e, REG_R8, must, must ? "it has to fit" : "it may not fit");
    x64_call_abs(e, (void *)(uintptr_t)rt_bytes_match, "rt_bytes_match");
    return base;
}

/* assert(x == 5): the two sides are worked out first, so that a failed one can show them */
static void emit_assert(Emitter *e, const Expr *condition) {
    /* Arrays without const, although nobody changes them: a name in the tree is a "char *", because all other nodes have it in memory of
     * their own. The nodes for these two are made by hand below, on the stack, and never freed. */
    static char left_name[] = "the left side", right_name[] = "the right side";   /* no program can have variables called that */
    OpKind op = condition->kind == EXPR_BINARY ? condition->as.binary.op : OP_NONE;
    bool floats = op >= OP_FLOAT_EQ && op <= OP_FLOAT_GE, words = op >= OP_EQ && op <= OP_GE;
    int kind = floats ? ASSERT_FLOATS : op == OP_EQ ? ASSERT_SAME : words ? ASSERT_WORDS : ASSERT_PLAIN;
    int left_slot = 0, right_slot = 0, saved = e->local_count;
    if (kind == ASSERT_PLAIN) emit_expr(e, condition, false);
    else {
        left_slot = alloc_slot(e);
        right_slot = alloc_slot(e);
        emit_expr(e, condition->as.binary.left, false);
        if (e->failed) return;
        x64_mov_rbp_from_reg(e, left_slot, REG_RAX);
        emit_expr(e, condition->as.binary.right, false);
        if (e->failed) return;
        x64_mov_rbp_from_reg(e, right_slot, REG_RAX);
        saved = e->local_count;
        bind_local_to_slot(e, left_name, left_slot);
        bind_local_to_slot(e, right_name, right_slot);
        Expr left = { .kind = EXPR_VAR, .line = condition->line, .as.var.name = left_name }, right = { .kind = EXPR_VAR, .line = condition->line, .as.var.name = right_name };
        Expr compare = { .kind = EXPR_BINARY, .line = condition->line };
        compare.as.binary.op = op;
        compare.as.binary.left = &left;
        compare.as.binary.right = &right;
        emit_expr(e, &compare, false);
        e->local_count = saved;
    }
    if (e->failed) return;
    uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
    emit_insn(e, test_aa, 3, "test rax, rax");
    size_t to_end = x64_emit_jnz_placeholder(e);
    char *text = expr_to_text(condition);
    x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
    x64_mov_reg_address(e, REG_RSI, (uint64_t)rt_intern_string(e->rt, text), "what was asserted");
    if (kind == ASSERT_PLAIN) { x64_mov_reg_imm64(e, REG_RDX, 0, NULL); x64_mov_reg_imm64(e, REG_RCX, 0, NULL); }
    else { x64_mov_reg_from_rbp(e, REG_RDX, left_slot); x64_mov_reg_from_rbp(e, REG_RCX, right_slot); }
    x64_mov_reg_imm64(e, REG_R8, (uint64_t)kind, "what to show");
    x64_call_abs(e, (void *)(uintptr_t)rt_assert_failed, "rt_assert_failed");
    free(text);
    x64_patch_rel32(e, to_end, e->length, "jnz");
}

/* Code for one node of the tree. Afterwards its value is in rax: that's the rule everything here relies on. "tail" means that nothing is left to
 * do after it, so a call can be a jump and takes no stack. Every instruction remembers the source line it came from, for error messages. */
static void emit_expr(Emitter *e, const Expr *expr, bool tail) {
    if (!expr || e->failed) return;
    int saved_line = e->current_line;
    if (expr->line > 0) e->current_line = expr->line;
    emit_expr_inner(e, expr, tail);
    e->current_line = saved_line;
}

/* The words in rax and rcx as decimals: they go into the registers for those, xmm0 and xmm1, and the result comes back to rax. */
static void emit_float_operator(Emitter *e, OpKind op) {
    uint8_t left[5] = { 0x66, 0x48, 0x0f, 0x6e, 0xc0 }, right[5] = { 0x66, 0x48, 0x0f, 0x6e, 0xc9 };
    emit_insn(e, left, 5, "movq xmm0, rax");
    emit_insn(e, right, 5, "movq xmm1, rcx");
    if (op <= OP_FLOAT_SLASH) {
        uint8_t code = op == OP_FLOAT_PLUS ? 0x58 : op == OP_FLOAT_MINUS ? 0x5c : op == OP_FLOAT_STAR ? 0x59 : 0x5e;
        const char *name = op == OP_FLOAT_PLUS ? "addsd" : op == OP_FLOAT_MINUS ? "subsd" : op == OP_FLOAT_STAR ? "mulsd" : "divsd";
        uint8_t work[4] = { 0xf2, 0x0f, code, 0xc1 }, back[5] = { 0x66, 0x48, 0x0f, 0x7e, 0xc0 };
        emit_insn(e, work, 4, "%s xmm0, xmm1", name);
        emit_insn(e, back, 5, "movq rax, xmm0");
        return;
    }
    /* With nan every comparison is 0, and only != is 1. "above" is false then, and for == and != the parity flag tells. */
    bool turned = op == OP_FLOAT_LT || op == OP_FLOAT_LE;   /* a < b is b > a */
    uint8_t compare[4] = { 0x66, 0x0f, 0x2e, turned ? 0xc8 : 0xc1 };
    emit_insn(e, compare, 4, turned ? "ucomisd xmm1, xmm0" : "ucomisd xmm0, xmm1");
    if (op == OP_FLOAT_EQ || op == OP_FLOAT_NEQ) {
        bool equal = op == OP_FLOAT_EQ;
        uint8_t set[3] = { 0x0f, equal ? 0x94 : 0x95, 0xc0 }, parity[3] = { 0x0f, equal ? 0x9b : 0x9a, 0xc1 }, both[2] = { equal ? 0x20 : 0x08, 0xc8 };
        emit_insn(e, set, 3, equal ? "sete al" : "setne al");
        emit_insn(e, parity, 3, equal ? "setnp cl  ; not nan" : "setp cl  ; nan");
        emit_insn(e, both, 2, equal ? "and al, cl" : "or al, cl");
    } else {
        bool or_equal = op == OP_FLOAT_LE || op == OP_FLOAT_GE;
        uint8_t set[3] = { 0x0f, or_equal ? 0x93 : 0x97, 0xc0 };
        emit_insn(e, set, 3, or_equal ? "setae al" : "seta al");
    }
    uint8_t extend[4] = { 0x48, 0x0f, 0xb6, 0xc0 };
    emit_insn(e, extend, 4, "movzx rax, al");
}

/* One case for each kind of node (ExprKind in edit.h). A new kind of node needs a case here and one in arm64.c. To see what a case makes, write
 * a small function and look at it with inspect_asm(:name). */
static void emit_expr_inner(Emitter *e, const Expr *expr, bool tail) {
    switch (expr->kind) {
        /* 5: the number itself is in the instruction. (Try inspect_asm on a function: 10 shows up as 0a in its bytes.) */
        case EXPR_INT:
            x64_mov_rax_imm(e, expr->as.int_value);
            break;

        /* 3.5: the same. A decimal is 64 bits too, and only the operators like +. treat it as one. */
        case EXPR_FLOAT: {
            char text[40];
            float_to_text(float_of(expr->as.int_value), text, sizeof(text));
            x64_mov_reg_imm64(e, REG_RAX, (uint64_t)expr->as.int_value, text);
            break;
        }

        /* "text" and :name: the value is the address of the text, which stays in memory as long as edit runs. */
        case EXPR_ATOM:
        case EXPR_STRING: {
            int64_t ptr = rt_intern_string(e->rt, expr->as.string_value);
            x64_mov_reg_address(e, REG_RAX, (uint64_t)ptr, expr->as.string_value);
            break;
        }

        /* x: one of the special names, or a variable of this function (on the stack), or a top-level one (at a fixed address). */
        case EXPR_VAR: {
            if (is_special_name(expr->as.var.name)) {
                const ExprList none = { 0 };
                const char *special = expr->as.var.name;
                if (strcmp(special, "__pwd__") == 0) emit_c_call(e, true, (void *)(uintptr_t)rt_current_folder, "__pwd__", &none);
                else if (strcmp(special, "__builtins__") == 0) emit_c_call(e, true, (void *)(uintptr_t)rt_builtins_text, "__builtins__", &none);
                else if (strcmp(special, "__debug__") == 0) emit_c_call(e, true, (void *)(uintptr_t)rt_debug_text, "__debug__", &none);
                else if (strcmp(special, "__debug__length__") == 0) {
                    x64_mov_reg_address(e, REG_RAX, (uint64_t)(uintptr_t)&e->rt->debug_length, special);
                    uint8_t load[3] = { 0x48, 0x8b, 0x00 };
                    emit_insn(e, load, 3, "mov rax, [rax]  ; __debug__length__");
                } else {   /* __line__ and __loaded__ are numbers, and the others are texts */
                    int64_t value = rt_special_value(e->rt, special, e->path, e->function, expr->line);
                    if (rt_is_text(value)) x64_mov_reg_address(e, REG_RAX, (uint64_t)value, special);
                    else x64_mov_reg_imm64(e, REG_RAX, (uint64_t)value, special);
                }
                break;
            }
            int offset = find_local(e, expr->as.var.name);
            if (offset >= 0) {
                x64_mov_reg_from_rbp(e, REG_RAX, offset);
                break;
            }
            TopVariable *variable = e->top_level ? rt_find_variable(e->rt, expr->as.var.name) : NULL;
            if (!variable) {
                char hint[256];
                hint_for_variable(e->rt, expr->as.var.name, e->top_level, hint, sizeof(hint));
                emit_error(e, "line %d: undefined variable '%s'%s", expr->line, expr->as.var.name, hint);
                return;
            }
            /* a top-level variable: load it from its fixed address */
            x64_mov_reg_address(e, REG_RAX, (uint64_t)(uintptr_t)&variable->value, expr->as.var.name);
            uint8_t load[3] = { 0x48, 0x8b, 0x00 };
            emit_insn(e, load, 3, "mov rax, [rax]  ; %s", expr->as.var.name);
            break;
        }

        /* return, break, continue and func have functions of their own, above. */
        case EXPR_RETURN: emit_return(e, expr); break;
        case EXPR_BREAK:
        case EXPR_CONTINUE: emit_break(e, expr); break;
        case EXPR_FUNC:   emit_func(e, expr);   break;

        /* [a, b] = x and <<a, b>> = x: a C function takes the value apart and puts the pieces into slots next to each other. Then each goes to
         * its variable. If it doesn't fit, the C function raises the error. */
        case EXPR_MATCH: {
            const Expr *pattern = expr->as.match.pattern;
            emit_expr(e, expr->as.match.value, false);
            if (e->failed) return;
            int value_slot = alloc_slot(e);
            x64_mov_rbp_from_reg(e, value_slot, REG_RAX);
            if (pattern->kind == EXPR_LIST) {
                const ListPattern *made = rt_make_list_pattern(e->rt, pattern);
                size_t count = rt_list_pattern_count(made);
                int slots = alloc_slots_contiguous(e, count ? (int)count : 1);
                emit_list_call(e, made, slots, value_slot, 1, (void *)(uintptr_t)rt_list_match, "rt_list_match");
                emit_list_call(e, made, slots, value_slot, -1, (void *)(uintptr_t)rt_list_rests, "rt_list_rests");
                for (size_t i = 0; i < count; i++) {
                    bool is_rest;
                    x64_mov_reg_from_rbp(e, REG_RAX, slots - (int)i * 8);
                    store_variable(e, rt_list_pattern_name(made, i, &is_rest));
                }
                x64_mov_reg_from_rbp(e, REG_RAX, value_slot);
                break;
            }
            int base = emit_bytes_match(e, pattern, value_slot, true);
            if (e->failed) return;
            for (size_t i = 0; i < pattern->as.bytes.items.count; i++) {
                const Expr *item = pattern->as.bytes.items.items[i];
                if (item->kind != EXPR_VAR || strcmp(item->as.var.name, "_") == 0) continue;
                x64_mov_reg_from_rbp(e, REG_RAX, base - (int)i * 8);
                store_variable(e, item->as.var.name);
            }
            x64_mov_reg_from_rbp(e, REG_RAX, value_slot);
            break;
        }

        /* "a #{x} b": start a text, add each part, finish it. */
        case EXPR_JOIN: {
            x64_call_abs(e, (void *)(uintptr_t)rt_text_start, "rt_text_start  ; \"");
            int builder_slot = alloc_slot(e), value_slot = alloc_slot(e);
            x64_mov_rbp_from_reg(e, builder_slot, REG_RAX);
            for (size_t i = 0; i < expr->as.collection.items.count; i++) {
                emit_expr(e, expr->as.collection.items.items[i], false);
                if (e->failed) return;
                x64_mov_rbp_from_reg(e, value_slot, REG_RAX);
                x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
                x64_mov_reg_from_rbp(e, REG_RSI, builder_slot);
                x64_mov_reg_from_rbp(e, REG_RDX, value_slot);
                x64_call_abs(e, (void *)(uintptr_t)rt_text_add, "rt_text_add");
            }
            x64_mov_reg_from_rbp(e, REG_RDI, builder_slot);
            x64_call_abs(e, (void *)(uintptr_t)rt_text_end, "rt_text_end  ; \"");
            break;
        }

        /* f.(x): works out the address and all arguments into slots, then loads the registers, then calls. If it's the last thing a function
         * does, it jumps instead (a "tail call"): the stack is given back first, so it can go on forever. */
        case EXPR_CALL_ADDRESS: {
            const Expr *target = expr->as.call_address.target;
            if (target->kind == EXPR_ATOM) {
                emit_error(e, "line %d: :%s is a name, not an address: use %s(...) or code_address(:%s).(...)",
                           expr->line, target->as.string_value, target->as.string_value, target->as.string_value);
                return;
            }
            size_t argc = expr->as.call_address.args.count;
            if (argc > EDIT_MAX_ARGS) { emit_error(e, "line %d: too many arguments (max %d)", expr->line, EDIT_MAX_ARGS); return; }
            emit_expr(e, target, false);
            if (e->failed) return;
            int target_slot = alloc_slot(e);
            x64_mov_rbp_from_reg(e, target_slot, REG_RAX);
            int arg_slots[EDIT_MAX_ARGS];
            for (size_t i = 0; i < argc; i++) {
                emit_expr(e, expr->as.call_address.args.items[i], false);
                if (e->failed) return;
                arg_slots[i] = alloc_slot(e);
                x64_mov_rbp_from_reg(e, arg_slots[i], REG_RAX);
            }
            for (size_t i = 0; i < argc; i++) x64_mov_reg_from_rbp(e, ARG_REGS[i], arg_slots[i]);
            x64_mov_reg_from_rbp(e, REG_R10, target_slot);
            uint8_t no_floats[2] = { 0x31, 0xc0 };
            emit_insn(e, no_floats, 2, "xor eax, eax  ; for C functions like printf: no floats");
            if (tail) {
                uint8_t mov_sp_bp[3] = { 0x48, 0x89, 0xec };
                uint8_t pop_rbp[1]   = { 0x5d };
                uint8_t jump_r10[3]  = { 0x41, 0xff, 0xe2 };
                emit_insn_tagged(e, mov_sp_bp, 3, false, true, "mov rsp, rbp");
                emit_insn_tagged(e, pop_rbp,   1, false, true, "pop rbp");
                emit_insn_tagged(e, jump_r10,  3, false, true, "jmp r10  ; tail call to an address");
            } else {
                uint8_t call_r10[3] = { 0x41, 0xff, 0xd2 };
                emit_insn(e, call_r10, 3, "call r10  ; an address");
            }
            break;
        }

        /* <<a, b::16>>: start a binary, add each part with its format, finish it. */
        case EXPR_BYTES: {
            x64_call_abs(e, (void *)(uintptr_t)rt_bytes_start, "rt_bytes_start  ; <<");
            int builder_slot = alloc_slot(e), value_slot = alloc_slot(e);
            x64_mov_rbp_from_reg(e, builder_slot, REG_RAX);
            for (size_t i = 0; i < expr->as.bytes.items.count; i++) {
                emit_expr(e, expr->as.bytes.items.items[i], false);
                if (e->failed) return;
                x64_mov_rbp_from_reg(e, value_slot, REG_RAX);
                x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
                x64_mov_reg_from_rbp(e, REG_RSI, builder_slot);
                x64_mov_reg_from_rbp(e, REG_RDX, value_slot);
                x64_mov_reg_imm64(e, REG_RCX, expr->as.bytes.formats[i], expr->as.bytes.formats[i] & BYTES_BINARY ? "::binary" : "its size in bits");
                x64_call_abs(e, (void *)(uintptr_t)rt_bytes_add, "rt_bytes_add");
            }
            x64_mov_reg_from_rbp(e, REG_RDI, builder_slot);
            x64_call_abs(e, (void *)(uintptr_t)rt_bytes_end, "rt_bytes_end  ; >>");
            break;
        }

        /* @name: the value is written right into the instruction. Where that is gets noted (note_link), so that @name = x can find and change
         * it. */
        case EXPR_ATTR: {
            AttrEntry *entry = rt_get_or_create_attr(e->rt, expr->as.string_value);
            char label[EDIT_MAX_NAME + 4];
            snprintf(label, sizeof(label), "@%s", expr->as.string_value);
            size_t insn_index = x64_mov_reg_imm64(e, REG_RAX, (uint64_t)entry->table[1], label);
            note_link(e, insn_index, LINK_ATTRIBUTE, (uint64_t)(uintptr_t)entry);
            break;
        }

        /* @name = x: a small loop that goes through the table of all places with this value, and overwrites each of them. So reading an @name
         * costs nothing, and setting it costs more. */
        case EXPR_ATTR_SET: {
            emit_expr(e, expr->as.attr_set.value, false);
            if (e->failed) return;
            AttrEntry *entry = rt_get_or_create_attr(e->rt, expr->as.attr_set.name);
            char label[EDIT_MAX_NAME + 10];
            snprintf(label, sizeof(label), "@%s entry", expr->as.attr_set.name);
            x64_mov_reg_address(e, REG_RSI, (uint64_t)(uintptr_t)&entry->table, label);
            uint8_t load_table[3] = { 0x48, 0x8b, 0x36 };
            emit_insn(e, load_table, 3, "mov rsi, [rsi]  ; the site table (it can grow)");
            uint8_t load_count[3] = { 0x48, 0x8b, 0x0e };
            emit_insn(e, load_count, 3, "mov rcx, [rsi]");
            size_t loop_offset = e->length;
            uint8_t load_ptr[5] = { 0x48, 0x8b, 0x54, 0xce, 0x08 };
            emit_insn(e, load_ptr, 5, "mov rdx, [rsi + rcx*8 + 8]");
            uint8_t store_value[3] = { 0x48, 0x89, 0x02 };
            emit_insn(e, store_value, 3, "mov [rdx], rax  ; patch @%s in code!", expr->as.attr_set.name);
            uint8_t dec_rcx[3] = { 0x48, 0xff, 0xc9 };
            emit_insn(e, dec_rcx, 3, "dec rcx");
            size_t jnz_loop = x64_emit_jnz_placeholder(e);
            x64_patch_rel32(e, jnz_loop, loop_offset, "jnz");
            break;
        }

        /* once do ... end: starts with a jump that goes nowhere, to the next instruction. When the body is done, that jump is rewritten so
         * that it goes past the body, forever. */
        case EXPR_ONCE: {
            expr_visit_assigns(expr->as.once_expr.body, start_at_zero, e);
            uint8_t jump_bytes[5] = { 0xe9, 0, 0, 0, 0 };
            size_t jump_index = emit_insn(e, jump_bytes, 5, "jmp +0  ; once (self-patching)");
            size_t body_offset = e->length;

            Scope scope = { .jump_offset = e->insns[jump_index].offset + 1, .outer = e->scope };
            e->scope = &scope;
            emit_expr(e, expr->as.once_expr.body, false);
            e->scope = scope.outer;
            if (e->failed) { free(scope.sites); return; }

            emit_once_done(e, &scope);
            size_t jump_done = x64_emit_jump_placeholder(e);

            size_t skip_offset = e->length;
            int32_t skip_disp = (int32_t)((int64_t)skip_offset - (int64_t)body_offset);   /* as in x64_patch_rel32 */
            for (size_t i = 0; i < scope.site_count; i++) {
                InsnInfo *patch = &e->insns[scope.sites[i]];
                put_u32(e->buffer + patch->offset + 3, (uint32_t)skip_disp);
                snprintf(patch->nasm, sizeof(patch->nasm), "mov dword [r11], 0x%x  ; rewrite once jmp!", (unsigned)skip_disp);
            }
            free(scope.sites);

            x64_mov_rax_imm(e, 0);
            x64_patch_rel32(e, jump_done, e->length, "jmp");
            break;
        }

        /* [a, b] and %{k => v}: make an empty one, then add each item. The slots keep the values safe during the calls. */
        case EXPR_LIST:
        case EXPR_MAP: {
            bool map = expr->kind == EXPR_MAP;
            const ExprList none = { 0 };
            emit_c_call(e, false, map ? (void *)(uintptr_t)rt_map_new : (void *)(uintptr_t)rt_list_new, map ? "rt_map_new" : "rt_list_new", &none);
            int slots[3] = { alloc_slot(e), alloc_slot(e), alloc_slot(e) };   /* the list or map, and one or two values */
            x64_mov_rbp_from_reg(e, slots[0], REG_RAX);
            size_t parts = map ? 2 : 1;
            for (size_t i = 0; i < expr->as.collection.items.count; i += parts) {
                for (size_t part = 0; part < parts; part++) {
                    emit_expr(e, expr->as.collection.items.items[i + part], false);
                    if (e->failed) return;
                    x64_mov_rbp_from_reg(e, slots[1 + part], REG_RAX);
                }
                x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
                for (size_t part = 0; part <= parts; part++) x64_mov_reg_from_rbp(e, ARG_REGS[1 + part], slots[part]);
                if (map) x64_call_abs(e, (void *)(uintptr_t)rt_builtin_map_set, "rt_builtin_map_set");
                else     x64_call_abs(e, (void *)(uintptr_t)rt_builtin_list_add, "rt_builtin_list_add");
            }
            x64_mov_reg_from_rbp(e, REG_RAX, slots[0]);
            break;
        }

        /* setjmp gives 0 the first time. An error in the body jumps back to it, and then it gives 1 or 2. */
        case EXPR_TRY: {
            expr_visit_assigns(expr, start_at_zero, e);
            const ExprList none = { 0 };
            emit_c_call(e, true, (void *)(uintptr_t)rt_try_begin, "rt_try_begin", &none);
            uint8_t mov_rdi_rax[3] = { 0x48, 0x89, 0xc7 };
            emit_insn(e, mov_rdi_rax, 3, "mov rdi, rax");
            x64_call_abs(e, (void *)(uintptr_t)_setjmp, "setjmp  ; an error in the try comes back here");
            uint8_t test_eax[2] = { 0x85, 0xc0 };
            emit_insn(e, test_eax, 2, "test eax, eax");
            size_t to_rescue = x64_emit_jnz_placeholder(e);
            Scope scope = { .is_try = true, .outer = e->scope };
            e->scope = &scope;
            emit_expr(e, expr->as.try_expr.body, false);
            e->scope = scope.outer;
            if (e->failed) return;
            emit_try_done(e);
            size_t to_end = x64_emit_jump_placeholder(e);
            x64_patch_rel32(e, to_rescue, e->length, "jnz");
            uint8_t mov_rsi_rax[3] = { 0x48, 0x89, 0xc6 };
            emit_insn(e, mov_rsi_rax, 3, "mov rsi, rax");
            emit_c_call(e, true, (void *)(uintptr_t)rt_try_caught, "rt_try_caught  ; gives the message", &none);
            if (expr->as.try_expr.name) store_variable(e, expr->as.try_expr.name);
            emit_expr(e, expr->as.try_expr.rescue, false);
            x64_patch_rel32(e, to_end, e->length, "jmp");
            break;
        }

        /* x = value. The value stays where it is, so "x = 5" has a value too. */
        case EXPR_ASSIGN: {
            emit_expr(e, expr->as.assign.value, false);
            if (e->failed) return;
            if (is_settable_special_name(expr->as.assign.name)) {
                const uint8_t mov_rsi_rax[3] = { 0x48, 0x89, 0xc6 };
                emit_insn(e, mov_rsi_rax, 3, "mov rsi, rax");
                x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
                x64_call_abs(e, (void *)(uintptr_t)rt_set_debug_length, "rt_set_debug_length");
                break;
            }
            store_variable(e, expr->as.assign.name);
            break;
        }

        /* -x, -.x and not x. */
        case EXPR_UNARY: {
            emit_expr(e, expr->as.unary.operand, false);
            if (e->failed) return;
            if (expr->as.unary.op == OP_MINUS) {
                uint8_t b[3] = { 0x48, 0xf7, 0xd8 };
                emit_insn(e, b, 3, "neg rax");
            } else if (expr->as.unary.op == OP_FLOAT_MINUS) {
                uint8_t b[5] = { 0x48, 0x0f, 0xba, 0xf8, 0x3f };
                emit_insn(e, b, 5, "btc rax, 63  ; turns the sign of a decimal around");
            } else if (expr->as.unary.op == OP_NOT) {
                uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
                uint8_t sete[3]    = { 0x0f, 0x94, 0xc0 };
                uint8_t movzx[4]   = { 0x48, 0x0f, 0xb6, 0xc0 };
                emit_insn(e, test_aa, 3, "test rax, rax");
                emit_insn(e, sete, 3, "sete al");
                emit_insn(e, movzx, 4, "movzx rax, al");
            }
            break;
        }

        /* a + b and the others. "and" and "or" are special: if the left side already decides, the right one isn't run at all. For all the
         * rest: work out the left side, keep it in a slot, work out the right side, then do the operation with both. */
        case EXPR_BINARY: {
            if (expr->as.binary.op == OP_CONCAT) {
                emit_expr(e, expr->as.binary.left, false);
                if (e->failed) return;
                int lhs_slot = alloc_slot(e);
                x64_mov_rbp_from_reg(e, lhs_slot, REG_RAX);

                emit_expr(e, expr->as.binary.right, false);
                if (e->failed) return;
                int rhs_slot = alloc_slot(e);
                x64_mov_rbp_from_reg(e, rhs_slot, REG_RAX);

                x64_mov_reg_from_rbp(e, REG_RDI, lhs_slot);
                x64_mov_reg_from_rbp(e, REG_RSI, rhs_slot);
                x64_call_abs(e, (void *)(uintptr_t)rt_builtin_string_concat, "rt_builtin_string_concat  ; <> (words are addresses of text)");
                break;
            }
            if (expr->as.binary.op == OP_AND) {
                expr_visit_assigns(expr->as.binary.right, start_at_zero, e);
                emit_expr(e, expr->as.binary.left, false);
                if (e->failed) return;
                uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
                emit_insn(e, test_aa, 3, "test rax, rax");
                size_t jz_done = x64_emit_jz_placeholder(e);
                emit_expr(e, expr->as.binary.right, tail);
                x64_patch_rel32(e, jz_done, e->length, "jz");
                break;
            }
            if (expr->as.binary.op == OP_OR) {
                expr_visit_assigns(expr->as.binary.right, start_at_zero, e);
                emit_expr(e, expr->as.binary.left, false);
                if (e->failed) return;
                uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
                emit_insn(e, test_aa, 3, "test rax, rax");
                size_t jnz_done = x64_emit_jnz_placeholder(e);
                emit_expr(e, expr->as.binary.right, tail);
                x64_patch_rel32(e, jnz_done, e->length, "jnz");
                break;
            }

            emit_expr(e, expr->as.binary.left, false);
            if (e->failed) return;
            int lhs_slot = alloc_slot(e);
            x64_mov_rbp_from_reg(e, lhs_slot, REG_RAX);

            emit_expr(e, expr->as.binary.right, false);
            if (e->failed) return;
            uint8_t mov_rcx_rax[3] = { 0x48, 0x89, 0xc1 };
            emit_insn(e, mov_rcx_rax, 3, "mov rcx, rax");
            x64_mov_reg_from_rbp(e, REG_RAX, lhs_slot);

            if (op_is_float(expr->as.binary.op)) { emit_float_operator(e, expr->as.binary.op); break; }

            switch (expr->as.binary.op) {
                case OP_PLUS:    { uint8_t b[3] = { 0x48, 0x01, 0xc8 }; emit_insn(e, b, 3, "add rax, rcx"); break; }
                case OP_MINUS:   { uint8_t b[3] = { 0x48, 0x29, 0xc8 }; emit_insn(e, b, 3, "sub rax, rcx"); break; }
                case OP_STAR:    { uint8_t b[4] = { 0x48, 0x0f, 0xaf, 0xc1 }; emit_insn(e, b, 4, "imul rax, rcx"); break; }
                case OP_SLASH:   {
                    uint8_t cqo[2] = { 0x48, 0x99 }; uint8_t idiv[3] = { 0x48, 0xf7, 0xf9 };
                    emit_insn(e, cqo, 2, "cqo"); emit_insn(e, idiv, 3, "idiv rcx"); break;
                }
                case OP_PERCENT: {
                    uint8_t cqo[2] = { 0x48, 0x99 }; uint8_t idiv[3] = { 0x48, 0xf7, 0xf9 }; uint8_t mrd[3] = { 0x48, 0x89, 0xd0 };
                    emit_insn(e, cqo, 2, "cqo"); emit_insn(e, idiv, 3, "idiv rcx"); emit_insn(e, mrd, 3, "mov rax, rdx"); break;
                }
                case OP_AMP:     { uint8_t b[3] = { 0x48, 0x21, 0xc8 }; emit_insn(e, b, 3, "and rax, rcx"); break; }
                case OP_BAR:     { uint8_t b[3] = { 0x48, 0x09, 0xc8 }; emit_insn(e, b, 3, "or rax, rcx"); break; }
                case OP_CARET:   { uint8_t b[3] = { 0x48, 0x31, 0xc8 }; emit_insn(e, b, 3, "xor rax, rcx"); break; }
                case OP_SHL:     { uint8_t b[3] = { 0x48, 0xd3, 0xe0 }; emit_insn(e, b, 3, "shl rax, cl"); break; }
                case OP_SHR:     { uint8_t b[3] = { 0x48, 0xd3, 0xf8 }; emit_insn(e, b, 3, "sar rax, cl"); break; }
                case OP_USHR:    { uint8_t b[3] = { 0x48, 0xd3, 0xe8 }; emit_insn(e, b, 3, "shr rax, cl"); break; }
                case OP_EQ: case OP_NEQ: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                    uint8_t cmp[3] = { 0x48, 0x39, 0xc8 };
                    emit_insn(e, cmp, 3, "cmp rax, rcx");
                    uint8_t cc = 0x94; const char *mnem = "sete al";
                    switch (expr->as.binary.op) {
                        case OP_EQ:  cc = 0x94; mnem = "sete al";  break;
                        case OP_NEQ: cc = 0x95; mnem = "setne al"; break;
                        case OP_LT:  cc = 0x9c; mnem = "setl al";  break;
                        case OP_LE:  cc = 0x9e; mnem = "setle al"; break;
                        case OP_GT:  cc = 0x9f; mnem = "setg al";  break;
                        case OP_GE:  cc = 0x9d; mnem = "setge al"; break;
                        default: break;
                    }
                    uint8_t setcc[3] = { 0x0f, cc, 0xc0 };
                    uint8_t movzx[4] = { 0x48, 0x0f, 0xb6, 0xc0 };
                    emit_insn(e, setcc, 3, "%s", mnem);
                    emit_insn(e, movzx, 4, "movzx rax, al");
                    break;
                }
                default:
                    emit_error(e, "unsupported binary operator");
                    break;
            }
            break;
        }

        /* f(x): is it an old short name, a builtin, or a function of the program? In the last case the call goes to its trampoline, never to
         * the code itself, so it always finds the newest version. A last call becomes a jump, as above. */
        case EXPR_CALL: {
            const char *full_name = codegen_full_name(expr->as.call.callee);
            if (full_name && !rt_find_cell_by_name(e->rt, expr->as.call.callee)) {
                bool elixir = strcmp(full_name, "bake") == 0;   /* Elixir's name for it; the others are short for something */
                emit_error(e, elixir ? "line %d: edit calls it %s, not %s: alter price(x) do x + bake(fee) end"
                                     : "line %d: edit writes out words of 6 letters or fewer: use %s, not %s",
                           expr->line, full_name, expr->as.call.callee);
                return;
            }
            if (strcmp(expr->as.call.callee, "assert") == 0 && expr->as.call.args.count == 1) { emit_assert(e, expr->as.call.args.items[0]); break; }
            if (is_builtin_name(expr->as.call.callee)) {
                emit_builtin_call(e, expr);
                break;
            }
            size_t argc = expr->as.call.args.count;
            if (argc > EDIT_MAX_ARGS) {
                emit_error(e, "too many arguments to '%s' (max %d)", expr->as.call.callee, EDIT_MAX_ARGS);
                return;
            }
            int arg_slots[EDIT_MAX_ARGS];
            for (size_t i = 0; i < argc; i++) {
                emit_expr(e, expr->as.call.args.items[i], false);
                if (e->failed) return;
                arg_slots[i] = alloc_slot(e);
                x64_mov_rbp_from_reg(e, arg_slots[i], REG_RAX);
            }
            for (size_t i = 0; i < argc; i++) {
                x64_mov_reg_from_rbp(e, ARG_REGS[i], arg_slots[i]);
            }
            CodeCell *target = rt_get_or_create_cell(e->rt, expr->as.call.callee, (int)argc);
            if (target && find_local(e, target->name) >= 0) target->named_like_variable = true;
            if (!target) { emit_error(e, "cannot map memory for %s/%zu", expr->as.call.callee, argc); return; }
            if (tail) {
                x64_mov_reg_address(e, REG_R10, (uint64_t)(uintptr_t)target->trampoline, target->name);
                uint8_t mov_sp_bp[3] = { 0x48, 0x89, 0xec };
                uint8_t pop_rbp[1]   = { 0x5d };
                uint8_t jump_r10[3]   = { 0x41, 0xff, 0xe2 };
                emit_insn_tagged(e, mov_sp_bp, 3, false, true, "mov rsp, rbp");
                emit_insn_tagged(e, pop_rbp,   1, false, true, "pop rbp");
                emit_insn_tagged(e, jump_r10,   3, false, true, "jmp r10  ; tail call %s", target->name);
            } else {
                x64_call_abs(e, target->trampoline, target->name);
            }
            break;
        }

        /* if: test, jump to the else part if it's 0, then part, jump to the end. The variables that either part sets are made first and start
         * as 0, because only one of the two will run. */
        case EXPR_IF: {
            expr_visit_assigns(expr->as.if_expr.then_branch, start_at_zero, e);
            expr_visit_assigns(expr->as.if_expr.else_branch, start_at_zero, e);
            emit_expr(e, expr->as.if_expr.cond, false);
            if (e->failed) return;
            uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
            emit_insn(e, test_aa, 3, "test rax, rax");
            size_t jz_else = x64_emit_jz_placeholder(e);

            emit_expr(e, expr->as.if_expr.then_branch, tail);
            if (e->failed) return;
            size_t jump_end = x64_emit_jump_placeholder(e);

            x64_patch_rel32(e, jz_else, e->length, "jz");
            if (expr->as.if_expr.else_branch) emit_expr(e, expr->as.if_expr.else_branch, tail);
            else x64_mov_rax_imm(e, 0);
            x64_patch_rel32(e, jump_end, e->length, "jmp");
            break;
        }

        /* cond: like if, else if, else if ... Each test that fails jumps to the next one. What an arm defines is forgotten after it. */
        case EXPR_COND: {
            for (size_t i = 1; i < expr->as.cond_expr.count; i++) expr_visit_assigns(expr->as.cond_expr.clauses[i].test, start_at_zero, e);
            size_t *done_jmps = calloc(expr->as.cond_expr.count + 1, sizeof(size_t));
            size_t done_count = 0;
            for (size_t i = 0; i < expr->as.cond_expr.count; i++) {
                emit_expr(e, expr->as.cond_expr.clauses[i].test, false);
                if (e->failed) { free(done_jmps); return; }
                uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
                emit_insn(e, test_aa, 3, "test rax, rax");
                size_t jz_next = x64_emit_jz_placeholder(e);

                int saved = e->local_count, saved_waiting = e->waiting_count, saved_base = e->waiting_base;
                e->waiting_base = e->waiting_count;
                emit_expr(e, expr->as.cond_expr.clauses[i].body, tail);
                e->local_count = saved; e->waiting_count = saved_waiting; e->waiting_base = saved_base;
                if (e->failed) { free(done_jmps); return; }
                done_jmps[done_count++] = x64_emit_jump_placeholder(e);

                x64_patch_rel32(e, jz_next, e->length, "jz");
            }
            x64_mov_rax_imm(e, 0);
            for (size_t i = 0; i < done_count; i++) x64_patch_rel32(e, done_jmps[i], e->length, "jmp");
            free(done_jmps);
            break;
        }

        /* case: the value is kept in a slot, and one pattern after the other is tried on it. If nothing fits, the result is 0. */
        case EXPR_CASE: {
            emit_expr(e, expr->as.case_expr.subject, false);
            if (e->failed) return;
            int subj_slot = alloc_slot(e);
            x64_mov_rbp_from_reg(e, subj_slot, REG_RAX);

            size_t *done_jmps = calloc(expr->as.case_expr.count + 1, sizeof(size_t));
            size_t done_count = 0;
            for (size_t i = 0; i < expr->as.case_expr.count; i++) {
                int saved = e->local_count, saved_waiting = e->waiting_count, saved_base = e->waiting_base;
                e->waiting_base = e->waiting_count;
                size_t fail_jmps[MAX_FAILS];
                size_t fail_count = 0;
                emit_pattern_match(e, expr->as.case_expr.clauses[i].pattern, subj_slot, fail_jmps, &fail_count, MAX_FAILS);
                emit_rests_and_guard(e, expr->as.case_expr.clauses[i].guard, fail_jmps, &fail_count, MAX_FAILS);
                if (e->failed) { free(done_jmps); return; }
                emit_expr(e, expr->as.case_expr.clauses[i].body, tail);
                e->local_count = saved; e->waiting_count = saved_waiting; e->waiting_base = saved_base;
                if (e->failed) { free(done_jmps); return; }
                done_jmps[done_count++] = x64_emit_jump_placeholder(e);

                for (size_t f = 0; f < fail_count; f++) {
                    const char *mnem = (e->buffer[e->insns[fail_jmps[f]].offset + 1] == 0x85) ? "jnz" : "jz";
                    x64_patch_rel32(e, fail_jmps[f], e->length, mnem);
                }
            }
            x64_mov_rax_imm(e, 0);
            for (size_t i = 0; i < done_count; i++) x64_patch_rel32(e, done_jmps[i], e->length, "jmp");
            free(done_jmps);
            break;
        }

        /* Two slots: the count, and the list. For range(...) no list is made: they are the number and its end,
         * or with a step the number and how many are left. */
        case EXPR_FOR: {
            const Expr *list = expr->as.for_expr.list;
            bool counts = expr_is_range(list);
            size_t bounds = counts ? list->as.call.args.count : 0;
            bool steps = bounds == 3;
            const char *value_name = expr->as.for_expr.value_name;   /* then the key and value are in the two slots after "at" */
            int at = value_name ? alloc_slots_contiguous(e, 3) : alloc_slot(e), end = alloc_slot(e), step = steps ? alloc_slot(e) : 0;
            if (counts) {
                Expr *const *arguments = list->as.call.args.items;
                if (bounds == 1) x64_mov_rax_imm(e, 0);
                else emit_expr(e, arguments[0], false);
                x64_mov_rbp_from_reg(e, at, REG_RAX);
                emit_expr(e, arguments[bounds == 1 ? 0 : 1], false);
                x64_mov_rbp_from_reg(e, end, REG_RAX);
                if (steps) {
                    emit_expr(e, arguments[2], false);
                    x64_mov_rbp_from_reg(e, step, REG_RAX);
                    x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
                    x64_mov_reg_from_rbp(e, REG_RSI, at);
                    x64_mov_reg_from_rbp(e, REG_RDX, end);
                    x64_mov_reg_from_rbp(e, REG_RCX, step);
                    x64_call_abs(e, (void *)(uintptr_t)rt_range_count, "rt_range_count  ; how many rounds");
                    x64_mov_rbp_from_reg(e, end, REG_RAX);
                }
            } else {
                emit_expr(e, list, false);
                x64_mov_rbp_from_reg(e, end, REG_RAX);
                x64_mov_rax_imm(e, 0);
                x64_mov_rbp_from_reg(e, at, REG_RAX);
            }
            if (e->failed) return;
            expr_visit_assigns(expr, start_at_zero, e);
            size_t loop_start = e->length, to_done;
            if (steps) {
                x64_mov_reg_from_rbp(e, REG_RAX, end);
                uint8_t test[3] = { 0x48, 0x85, 0xc0 };
                emit_insn(e, test, 3, "test rax, rax");
                to_done = x64_emit_jz_placeholder(e);
                x64_mov_reg_from_rbp(e, REG_RAX, at);
            } else if (counts) {
                x64_mov_reg_from_rbp(e, REG_RAX, at);
                x64_mov_reg_from_rbp(e, REG_RCX, end);
                uint8_t compare[3] = { 0x48, 0x39, 0xc8 };
                emit_insn(e, compare, 3, "cmp rax, rcx");
                to_done = x64_emit_jcc_placeholder(e, 0x8d, "jge");
            } else {
                x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
                x64_mov_reg_from_rbp(e, REG_RSI, end);
                x64_lea_rdx_rbp(e, at);
                if (value_name) x64_call_abs(e, (void *)(uintptr_t)rt_for_pair, "rt_for_pair  ; the next key and value; 0: no more");
                else x64_call_abs(e, (void *)(uintptr_t)rt_for_item, "rt_for_item  ; where the item is, or 0");
                uint8_t test[3] = { 0x48, 0x85, 0xc0 }, load[3] = { 0x48, 0x8b, 0x00 };
                emit_insn(e, test, 3, "test rax, rax");
                to_done = x64_emit_jz_placeholder(e);
                if (value_name && strcmp(value_name, "_") != 0) {
                    x64_mov_reg_from_rbp(e, REG_RAX, at - 16);
                    store_variable(e, value_name);
                }
                if (value_name) x64_mov_reg_from_rbp(e, REG_RAX, at - 8);
                else emit_insn(e, load, 3, "mov rax, [rax]");
            }
            if (strcmp(expr->as.for_expr.name, "_") != 0) store_variable(e, expr->as.for_expr.name);

            Scope scope = { .is_loop = true, .outer = e->scope };
            e->scope = &scope;
            emit_expr(e, expr->as.for_expr.body, false);
            e->scope = scope.outer;
            if (e->failed) { free_scope(&scope); return; }
            for (size_t i = 0; i < scope.continue_count; i++) x64_patch_rel32(e, scope.continues[i], e->length, "jmp");
            x64_mov_reg_from_rbp(e, REG_RAX, at);
            if (steps) {
                x64_mov_reg_from_rbp(e, REG_RCX, step);
                uint8_t add[3] = { 0x48, 0x01, 0xc8 }, less[3] = { 0x48, 0xff, 0xc8 };
                emit_insn(e, add, 3, "add rax, rcx");
                x64_mov_rbp_from_reg(e, at, REG_RAX);
                x64_mov_reg_from_rbp(e, REG_RAX, end);
                emit_insn(e, less, 3, "dec rax");
                x64_mov_rbp_from_reg(e, end, REG_RAX);
            } else {
                uint8_t next[3] = { 0x48, 0xff, 0xc0 };
                emit_insn(e, next, 3, "inc rax");
                x64_mov_rbp_from_reg(e, at, REG_RAX);
            }
            size_t jump_back = x64_emit_jump_placeholder(e);
            x64_patch_rel32(e, jump_back, loop_start, "jmp");
            x64_patch_rel32(e, to_done, e->length, counts && !steps ? "jge" : "jz");
            for (size_t i = 0; i < scope.site_count; i++) x64_patch_rel32(e, scope.sites[i], e->length, "jmp");
            free_scope(&scope);
            x64_mov_rax_imm(e, 0);
            break;
        }
        /* while: test, jump out if it's 0, body, jump back to the test. "scope" collects the break and continue in it, whose jumps are filled
         * in at the end. */
        case EXPR_WHILE: {
            expr_visit_assigns(expr->as.while_expr.body, start_at_zero, e);
            size_t loop_start = e->length;
            emit_expr(e, expr->as.while_expr.cond, false);
            if (e->failed) return;
            uint8_t test_aa[3] = { 0x48, 0x85, 0xc0 };
            emit_insn(e, test_aa, 3, "test rax, rax");
            size_t jz_done = x64_emit_jz_placeholder(e);

            Scope scope = { .is_loop = true, .outer = e->scope };
            e->scope = &scope;
            emit_expr(e, expr->as.while_expr.body, false);
            e->scope = scope.outer;
            if (e->failed) { free_scope(&scope); return; }
            size_t jump_back = x64_emit_jump_placeholder(e);
            x64_patch_rel32(e, jump_back, loop_start, "jmp");
            for (size_t i = 0; i < scope.continue_count; i++) x64_patch_rel32(e, scope.continues[i], loop_start, "jmp");

            x64_patch_rel32(e, jz_done, e->length, "jz");
            for (size_t i = 0; i < scope.site_count; i++) x64_patch_rel32(e, scope.sites[i], e->length, "jmp");
            free_scope(&scope);
            x64_mov_rax_imm(e, 0);
            break;
        }

        /* Several lines: each is worked out, and the last one's value is that of the block. Only the last can be a tail call. */
        case EXPR_BLOCK: {
            if (expr->as.block.stmts.count == 0) {
                x64_mov_rax_imm(e, 0);
                break;
            }
            for (size_t i = 0; i < expr->as.block.stmts.count; i++) {
                bool is_last = (i + 1 == expr->as.block.stmts.count);
                emit_expr(e, expr->as.block.stmts.items[i], tail && is_last);
                if (e->failed) return;
            }
            break;
        }

        /* alter f(x) do ... end: keeps the new function as a template (a tree, not code). When this runs, the bake(...) values are worked out
         * into slots, and rt_builtin_alter_apply in runtime.c compiles the template with them. */
        case EXPR_ALTER:
        case EXPR_CLAUSE_PREPEND: {
            FnDef *tmpl = calloc(1, sizeof(FnDef));
            if (!tmpl) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
            tmpl->name = copy_string(expr->as.alter_expr.target_name);
            tmpl->file = e->file;
            tmpl->path = e->path;
            tmpl->is_cell = true;
            tmpl->param_count = expr->as.alter_expr.param_count;
            tmpl->clause_count = 1;
            tmpl->clause_capacity = 1;
            tmpl->clauses = calloc(1, sizeof(FnClause));
            tmpl->clauses[0].param_count = tmpl->param_count;
            for (int i = 0; i < tmpl->param_count; i++) {
                tmpl->clauses[0].patterns[i] = expr_clone(expr->as.alter_expr.patterns[i]);
            }
            tmpl->clauses[0].guard = expr_clone(expr->as.alter_expr.guard);
            tmpl->clauses[0].body = expr_clone(expr->as.alter_expr.body);

            /* Collect bake(...) expressions across patterns, guard, and body in pre-order */
            int total_bakes = 0;
            for (int i = 0; i < tmpl->param_count; i++) total_bakes += expr_count_bakes(tmpl->clauses[0].patterns[i]);
            total_bakes += expr_count_bakes(tmpl->clauses[0].guard) + expr_count_bakes(tmpl->clauses[0].body);
            if (total_bakes > EDIT_MAX_BAKES) {
                emit_error(e, "line %d: alter %s uses %d bake values (at most %d)",
                           expr->line, tmpl->name, total_bakes, EDIT_MAX_BAKES);
                fndef_free(tmpl);
                return;
            }
            Expr *bake_exprs[EDIT_MAX_BAKES];
            int bake_count = 0;
            for (int i = 0; i < tmpl->param_count; i++) {
                expr_collect_bakes(tmpl->clauses[0].patterns[i], bake_exprs, &bake_count, EDIT_MAX_BAKES);
            }
            expr_collect_bakes(tmpl->clauses[0].guard, bake_exprs, &bake_count, EDIT_MAX_BAKES);
            expr_collect_bakes(tmpl->clauses[0].body, bake_exprs, &bake_count, EDIT_MAX_BAKES);

            int64_t template_id = rt_register_template(e->rt, tmpl);
            int base_offset = 0;
            if (bake_count > 0) {
                base_offset = alloc_slots_contiguous(e, bake_count);
                for (int i = 0; i < bake_count; i++) {
                    emit_expr(e, bake_exprs[i], false);
                    if (e->failed) return;
                    x64_mov_rbp_from_reg(e, base_offset - i * 8, REG_RAX);
                }
            }

            int64_t mode = (expr->kind == EXPR_CLAUSE_PREPEND) ? 1 : 0;
            x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)e->rt, "runtime");
            x64_mov_reg_imm64(e, REG_RSI, (uint64_t)template_id, tmpl->name);
            if (bake_count > 0) x64_lea_rdx_rbp(e, base_offset);
            else x64_mov_reg_imm64(e, REG_RDX, 0, "NULL");
            x64_mov_reg_imm64(e, REG_RCX, (uint64_t)bake_count, "bake_count");
            x64_mov_reg_imm64(e, REG_R8,  (uint64_t)mode, mode ? "prepend" : "replace");
            x64_call_abs(e, (void *)(uintptr_t)rt_builtin_alter_apply, "rt_builtin_alter_apply");
            break;
        }

        case EXPR_BAKE:
            emit_error(e, "line %d: bake(...) only works inside an alter", expr->line);
            break;
    }
}

/* ---------- Placing code in executable memory ---------- */

/* The code is done: it gets its place in memory, and the values that depend on that place are written into it.
 *
 *   const uint8_t **code_out         where it runs. An address as an answer, so it takes the address of a pointer. The memory belongs to the
 *                              arena, and nobody frees it
 *   InsnInfo **insns_out       the list of instructions. This one changes hands: e->insns becomes NULL below, so free_emitter leaves it
 *                              alone, and the caller has to free it
 *   executable and writable    two addresses for the same bytes: at one they can run, at the other they can be changed (see Arena) */
static bool finalize_to_arena(
    Runtime *rt,
    Emitter *e,
    size_t sub_index,
    const uint8_t **code_out,
    size_t *length_out,
    InsnInfo **insns_out,
    size_t *insn_count_out,
    char *error,
    size_t error_size
) {
    int aligned = (e->frame_bytes + 15) & ~15;
    InsnInfo *sub_info = &e->insns[sub_index];
    put_u32(e->buffer + sub_info->offset + 3, (uint32_t)aligned);
    snprintf(sub_info->nasm, sizeof(sub_info->nasm), "sub rsp, %d", aligned);

    const uint8_t *executable = NULL;
    uint8_t *writable = NULL;
    if (!arena_take(rt, &rt->code, e->length, &executable, &writable)) {
        snprintf(error, error_size, "cannot map more executable memory");
        return false;
    }

    for (size_t i = 0; i < e->link_count; i++) {
        if (e->links[i].kind == LINK_WRITABLE) put_u64(e->buffer + e->links[i].offset, (uint64_t)(uintptr_t)(writable + e->links[i].value));
    }

    arena_write_begin(rt, &rt->code, executable, e->length);
    memcpy(writable, e->buffer, e->length);
    arena_write_end(rt, &rt->code, executable, e->length);

    for (size_t i = 0; i < e->link_count; i++) {
        if (e->links[i].kind == LINK_ATTRIBUTE) rt_register_attr_site(rt, (AttrEntry *)(uintptr_t)e->links[i].value, writable + e->links[i].offset);
    }

    /* --build: this code has to go into the program that's being made. */
    if (rt->image) image_add_code(rt, &(MadeCode){ .cell = e->cell, .bytes = e->buffer, .executable = executable, .length = e->length, .insns = e->insns,
                                                   .insn_count = e->insn_count, .links = e->links, .link_count = e->link_count });

    *code_out = executable;
    *length_out = e->length;
    if (insns_out && insn_count_out) {
        *insns_out = e->insns;
        *insn_count_out = e->insn_count;
        e->insns = NULL;
    }
    return true;
}

/* Has the function one clause, without a guard, and with only names as parameters? Then nothing has to be compared, and shorter code does. */
static bool is_simple_single_clause(const FnDef *fn) {
    if (fn->clause_count != 1) return false;
    if (fn->clauses[0].guard != NULL) return false;
    for (int i = 0; i < fn->clauses[0].param_count; i++) {
        if (fn->clauses[0].patterns[i]->kind != EXPR_VAR) return false;
        if (strcmp(fn->clauses[0].patterns[i]->as.var.name, "_") == 0) return false;
    }
    return true;
}

/* Then code behind it would never run. */
static bool block_ends_with_return(const Expr *expr) {
    if (!expr) return false;
    if (expr->kind == EXPR_RETURN) return true;
    if (expr->kind == EXPR_BLOCK && expr->as.block.stmts.count > 0) {
        return block_ends_with_return(expr->as.block.stmts.items[expr->as.block.stmts.count - 1]);
    }
    return false;
}

/* The small piece of code that a func value points to: it puts the address of its outside variables into a register, and jumps to the code. So a
 * func can be called like any other address. "word" is a uint64_t and not a pointer, because the stub only carries it. For a func it's the
 * address of its values, and after free(func) the runtime, for the error message. */
static void x64_write_stub(Runtime *rt, const uint8_t *stub, uint8_t *writable, uint64_t word, const void *target, bool as_argument) {
    uint8_t code[EDIT_FUNC_STUB_SIZE];
    memset(code, 0x90, sizeof(code));
    code[0] = 0x48; code[1] = as_argument ? 0xbf : 0xb8;   /* mov rdi, word or mov rax, word */
    put_u64(code + 2, word);
    code[10] = 0x49; code[11] = 0xbb;                      /* mov r11, target */
    put_u64(code + 12, (uint64_t)(uintptr_t)target);
    code[20] = 0x41; code[21] = 0xff; code[22] = 0xe3;     /* jmp r11 */
    arena_write_begin(rt, &rt->trampolines, stub, sizeof(code));
    memcpy(writable, code, sizeof(code));
    arena_write_end(rt, &rt->trampolines, stub, sizeof(code));
}

/* The code between edit and a C function with decimals, for library_function(m, "double pow(double x, double y)"). Edit
 * puts every value in the ordinary registers. C wants its decimals in xmm0, xmm1, ..., and the rest in the ordinary ones,
 * without gaps. Gives the length. */
static size_t x64_make_c_stub(uint8_t *code, const CType *types, int count, CType result, const void *target) {
    /* The same registers as ARG_REGS, but as bytes: here they're put straight into the bytes of instructions. */
    static const uint8_t NUMBER[EDIT_MAX_ARGS] = { 7, 6, 2, 1, 8, 9 };   /* rdi, rsi, rdx, rcx, r8, r9 */
    size_t n = 0;
    int words = 0, floats = 0;
#define PUT(...) do { const uint8_t bytes[] = { __VA_ARGS__ }; memcpy(code + n, bytes, sizeof(bytes)); n += sizeof(bytes); } while (0)
    PUT(0x55);                                                /* push rbp */
    PUT(0x48, 0x89, 0xe5);                                    /* mov rbp, rsp */
    for (int i = 0; i < count; i++) {
        uint8_t from = NUMBER[i];
        if (types[i] == C_DOUBLE || types[i] == C_FLOAT) {
            uint8_t to = (uint8_t)floats++;
            PUT(0x66, 0x48 | from >> 3, 0x0f, 0x6e, (uint8_t)(0xc0 | to << 3 | (from & 7)));                        /* movq xmm_to, from */
            if (types[i] == C_FLOAT) PUT(0xf2, 0x0f, 0x5a, (uint8_t)(0xc0 | to << 3 | to));                         /* cvtsd2ss */
        } else {
            uint8_t to = NUMBER[words++];
            if (to != from) PUT((uint8_t)(0x48 | (from >> 3) << 2 | to >> 3), 0x89, (uint8_t)(0xc0 | (from & 7) << 3 | (to & 7)));   /* mov to, from */
        }
    }
    PUT(0xb8, (uint8_t)floats, 0, 0, 0);                      /* mov eax, how many: functions like printf want to know */
    PUT(0x49, 0xbb);                                          /* mov r11, target */
    put_u64(code + n, (uint64_t)(uintptr_t)target);
    n += 8;
    PUT(0x41, 0xff, 0xd3);                                    /* call r11 */
    if (result == C_FLOAT) PUT(0xf3, 0x0f, 0x5a, 0xc0);       /* cvtss2sd xmm0, xmm0 */
    if (result == C_FLOAT || result == C_DOUBLE) PUT(0x66, 0x48, 0x0f, 0x7e, 0xc0);   /* movq rax, xmm0 */
    else if (result == C_INT) PUT(0x48, 0x63, 0xc0);          /* movsxd rax, eax */
    else if (result == C_UNSIGNED) PUT(0x89, 0xc0);           /* mov eax, eax */
    else if (result == C_SHORT) PUT(0x48, 0x0f, 0xbf, 0xc0);  /* movsx rax, ax */
    else if (result == C_UNSIGNED_SHORT) PUT(0x0f, 0xb7, 0xc0);
    else if (result == C_SIGNED_CHAR) PUT(0x48, 0x0f, 0xbe, 0xc0);
    else if (result == C_UNSIGNED_CHAR) PUT(0x0f, 0xb6, 0xc0);
    else if (result == C_VOID) PUT(0x31, 0xc0);               /* xor eax, eax */
    PUT(0x5d, 0xc3);                                          /* pop rbp; ret */
#undef PUT
    return n;
}

/* A func starts with the address of its captures in rax: each one goes into a slot, and is a variable from then on. */
static void emit_load_captures(Emitter *e, const FnDef *fn, int *slots) {
    for (size_t i = 0; i < fn->captures.count; i++) {
        uint8_t load[7] = { 0x4c, 0x8b, 0x98, 0, 0, 0, 0 };
        put_u32(load + 3, (uint32_t)(i * 8));
        emit_insn(e, load, 7, "mov r11, [rax + %zu]  ; %s", i * 8, fn->captures.items[i]->as.var.name);
        slots[i] = alloc_slot(e);
        x64_mov_rbp_from_reg(e, slots[i], REG_R11);
    }
}

/* Inside a func, the copied outside variables are ordinary ones. */
static void bind_captures(Emitter *e, const FnDef *fn, const int *slots) {
    for (size_t i = 0; i < fn->captures.count; i++) bind_local_to_slot(e, fn->captures.items[i]->as.var.name, slots[i]);
}

/* Every call of a function goes through its trampoline: 16 bytes that only jump to the newest code. Changing where it jumps changes the function
 * for every caller at once. That's how a program can rewrite itself while it runs. */
static void x64_patch_trampoline(Runtime *rt, CodeCell *cell, const uint8_t *target) {
    if (cell->traced && target != cell->undefined_stub) target = cell->trace_stub;
    uint8_t stub[EDIT_TRAMPOLINE_SIZE];
    stub[0] = 0x49; stub[1] = 0xbb;                     /* mov r11, target */
    put_u64(stub + 2, (uint64_t)(uintptr_t)target);
    stub[10] = 0x41; stub[11] = 0xff; stub[12] = 0xe3;  /* jmp r11 */
    stub[13] = 0x90; stub[14] = 0x90; stub[15] = 0x90;

    arena_write_begin(rt, &rt->trampolines, cell->trampoline, EDIT_TRAMPOLINE_SIZE);
    memcpy(cell->trampoline_writable, stub, EDIT_TRAMPOLINE_SIZE);
    arena_write_end(rt, &rt->trampolines, cell->trampoline, EDIT_TRAMPOLINE_SIZE);
}

/* A function that is called before it exists lands here: the stub passes the
 * runtime, the function, and the caller's return address to a C handler that
 * reports "undefined function f/2, called from ..." and stops the program. */
static bool x64_install_undefined_stub(Runtime *rt, CodeCell *cell) {
    uint8_t stub[48];
    size_t at = 0;
    stub[at++] = 0x48; stub[at++] = 0xbf; put_u64(stub + at, (uint64_t)(uintptr_t)rt);   at += 8; /* mov rdi, runtime */
    stub[at++] = 0x48; stub[at++] = 0xbe; put_u64(stub + at, (uint64_t)(uintptr_t)cell); at += 8; /* mov rsi, cell */
    stub[at++] = 0x48; stub[at++] = 0x8b; stub[at++] = 0x14; stub[at++] = 0x24;                     /* mov rdx, [rsp] */
    stub[at++] = 0x48; stub[at++] = 0x83; stub[at++] = 0xec; stub[at++] = 0x08;                     /* sub rsp, 8 (align) */
    stub[at++] = 0x49; stub[at++] = 0xba;
    put_u64(stub + at, (uint64_t)(uintptr_t)rt_builtin_undefined_function); at += 8;                 /* mov r10, handler */
    stub[at++] = 0x41; stub[at++] = 0xff; stub[at++] = 0xd2;                                         /* call r10 */
    stub[at++] = 0x0f; stub[at++] = 0x0b;                                                            /* ud2 (never reached) */

    const uint8_t *executable = NULL;
    uint8_t *writable = NULL;
    if (!arena_take(rt, &rt->code, at, &executable, &writable)) return false;
    arena_write_begin(rt, &rt->code, executable, at);
    memcpy(writable, stub, at);
    arena_write_end(rt, &rt->code, executable, at);
    cell->undefined_stub = executable;
    x64_patch_trampoline(rt, cell, executable);
    return true;
}

/* rt_traced_call(the 6 values, the function): the values are where they were, and a 7th one goes on the stack. */
static bool x64_install_trace_stub(Runtime *rt, CodeCell *cell) {
    uint8_t stub[48];
    size_t at = 0;
    stub[at++] = 0x55;                                                                               /* push rbp */
    stub[at++] = 0x48; stub[at++] = 0x89; stub[at++] = 0xe5;                                         /* mov rbp, rsp */
    stub[at++] = 0x48; stub[at++] = 0x83; stub[at++] = 0xec; stub[at++] = 0x08;                     /* sub rsp, 8 (align) */
    stub[at++] = 0x49; stub[at++] = 0xbb; put_u64(stub + at, (uint64_t)(uintptr_t)cell); at += 8; /* mov r11, cell */
    stub[at++] = 0x41; stub[at++] = 0x53;                                                            /* push r11 */
    stub[at++] = 0x49; stub[at++] = 0xba;
    put_u64(stub + at, (uint64_t)(uintptr_t)rt_traced_call); at += 8;                                /* mov r10, rt_traced_call */
    stub[at++] = 0x41; stub[at++] = 0xff; stub[at++] = 0xd2;                                         /* call r10 */
    stub[at++] = 0xc9; stub[at++] = 0xc3;                                                            /* leave; ret */

    const uint8_t *executable = NULL;
    uint8_t *writable = NULL;
    if (!arena_take(rt, &rt->code, at, &executable, &writable)) return false;
    arena_write_begin(rt, &rt->code, executable, at);
    memcpy(writable, stub, at);
    arena_write_end(rt, &rt->code, executable, at);
    cell->trace_stub = executable;
    return true;
}

/* The start of a function: takes room on the stack. How much isn't known before the whole function is compiled, so the 0 is filled in later. */
static void emit_prologue(Emitter *e, size_t *sub_index_out) {
    uint8_t push_rbp[1]  = { 0x55 };
    uint8_t mov_bp_sp[3] = { 0x48, 0x89, 0xe5 };
    uint8_t sub_sp[7]    = { 0x48, 0x81, 0xec, 0, 0, 0, 0 };
    emit_insn_tagged(e, push_rbp,  1, true, false, "push rbp");
    emit_insn_tagged(e, mov_bp_sp, 3, true, false, "mov rbp, rsp");
    *sub_index_out = emit_insn_tagged(e, sub_sp, 7, true, false, "sub rsp, 0");
}

/* An empty one. It's new memory and not a variable of the function that compiles, because it has about 17 KB (room for 128 names, twice), and a
 * func in a func in a func needs one for each: on the stack, a few hundred of them were too much. */
static Emitter *new_emitter(void) {
    Emitter *e = calloc(1, sizeof(Emitter));
    if (!e) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    return e;
}

/* Frees what was only needed while compiling. */
static void free_emitter(Emitter *e) {
    free(e->buffer);
    free(e->insns);
    free(e->links);
    free(e);
}

/* Compiles cell->ast into new machine code and points the trampoline at it.
 * The replaced code is handed back in *previous_out (the caller keeps or frees it). */
static bool x64_compile_cell(Runtime *rt, CodeCell *cell, CodeVersion *previous_out, char *error, size_t error_size) {
    memset(previous_out, 0, sizeof(*previous_out));
    Emitter *e = new_emitter();
    e->rt = rt;
    e->cell = cell;
    e->error = error;
    e->error_size = error_size;

    const FnDef *fn = cell->ast;
    e->file = fn->file;
    e->path = fn->path;
    e->function = fn->name;
    if (fn->clause_count > 0 && fn->clauses[0].body) e->current_line = fn->clauses[0].body->line;
    size_t sub_index = 0;
    emit_prologue(e, &sub_index);
    int capture_slots[EDIT_MAX_LOCALS];
    if (fn->captures.count > EDIT_MAX_LOCALS) emit_error(e, "too many local variables (max %d)", EDIT_MAX_LOCALS);
    else emit_load_captures(e, fn, capture_slots);

    if (e->failed) {
    } else if (is_simple_single_clause(fn)) {
        bind_captures(e, fn, capture_slots);
        const FnClause *clause = &fn->clauses[0];
        for (int i = 0; i < clause->param_count; i++) {
            int offset = get_or_alloc_local(e, clause->patterns[i]->as.var.name);
            x64_mov_rbp_from_reg(e, offset, ARG_REGS[i]);
        }
        emit_expr(e, clause->body, true);
        if (!e->failed && !block_ends_with_return(clause->body)) x64_epilogue(e);
    } else {
        /* Several clauses, or patterns: the arguments go into slots first. Then for each clause: compare, and if something doesn't fit jump to
         * the next clause. After the last one comes the error "no clause matched". */
        int param_slots[EDIT_MAX_PARAMS];
        for (int i = 0; i < fn->param_count; i++) {
            param_slots[i] = alloc_slot(e);
            x64_mov_rbp_from_reg(e, param_slots[i], ARG_REGS[i]);
        }
        for (size_t c = 0; c < fn->clause_count && !e->failed; c++) {
            const FnClause *clause = &fn->clauses[c];
            e->local_count = e->waiting_count = e->waiting_base = 0;
            bind_captures(e, fn, capture_slots);
            size_t fail_jumps[MAX_FAILS];
            size_t fail_count = 0;
            for (int i = 0; i < clause->param_count; i++) {
                emit_pattern_match(e, clause->patterns[i], param_slots[i], fail_jumps, &fail_count, MAX_FAILS);
            }
            emit_rests_and_guard(e, clause->guard, fail_jumps, &fail_count, MAX_FAILS);
            emit_expr(e, clause->body, true);
            if (!e->failed && !block_ends_with_return(clause->body)) x64_epilogue(e);

            for (size_t f = 0; f < fail_count; f++) {
                const char *mnemonic = (e->buffer[e->insns[fail_jumps[f]].offset + 1] == 0x85) ? "jnz" : "jz";
                x64_patch_rel32(e, fail_jumps[f], e->length, mnemonic);
            }
        }
        if (!e->failed) {
            char who[EDIT_MAX_NAME + 80];
            fndef_describe(fn, who, sizeof(who));
            int64_t name_address = rt_intern_string(rt, who);
            x64_mov_reg_address(e, REG_RDI, (uint64_t)(uintptr_t)rt, "runtime");
            x64_mov_reg_address(e, REG_RSI, (uint64_t)name_address, who);
            x64_mov_reg_imm64(e, REG_RDX, (uint64_t)(fn->clause_count ? fn->clauses[0].body->line : 0), "line");
            x64_call_abs(e, (void *)(uintptr_t)rt_builtin_no_match_error, "rt_builtin_no_match_error");
            x64_epilogue(e);
        }
    }

    bool ok = false;
    const uint8_t *code = NULL;
    size_t code_length = 0;
    InsnInfo *insns = NULL;
    size_t insn_count = 0;
    if (!e->failed) {
        ok = finalize_to_arena(rt, e, sub_index, &code, &code_length, &insns, &insn_count, error, error_size);
    }
    free_emitter(e);
    if (!ok) return false;

    rt_set_cell_code(rt, cell, code, code_length, insns, insn_count, previous_out);
    return true;
}

/* The same for the code outside any function. It has no trampoline: it runs once, right after this. */
static bool x64_compile_thunk(Runtime *rt, Expr *body, const uint8_t **code_out, size_t *length_out,
                           InsnInfo **insns_out, size_t *insn_count_out, char *error, size_t error_size) {
    Emitter *e = new_emitter();
    e->rt = rt;
    e->error = error;
    e->error_size = error_size;
    e->top_level = true;
    e->file = rt->source ? rt->source->shown : NULL;
    e->path = rt->source ? rt->source->full : NULL;
    size_t variables_before = rt->variable_count;

    size_t sub_index = 0;
    emit_prologue(e, &sub_index);
    emit_expr(e, body, false);
    if (!e->failed && !block_ends_with_return(body)) x64_epilogue(e);

    bool ok = false;
    if (!e->failed) {
        ok = finalize_to_arena(rt, e, sub_index, code_out, length_out, insns_out, insn_count_out, error, error_size);
    }
    free_emitter(e);
    /* code that never runs must not leave new variables behind */
    if (!ok) rt_drop_variables_after(rt, variables_before);
    return ok;
}

const Backend BACKEND_X86_64 = {
    .machine = "x86-64",
    .compile_cell = x64_compile_cell,
    .compile_thunk = x64_compile_thunk,
    .write_stub = x64_write_stub,
    .make_c_stub = x64_make_c_stub,
    .patch_trampoline = x64_patch_trampoline,
    .install_undefined_stub = x64_install_undefined_stub,
    .install_trace_stub = x64_install_trace_stub,
};
