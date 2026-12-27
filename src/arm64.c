/* The ARM64 (AArch64) backend: the same functions as codegen.c (x86-64),
 * for Linux on ARM64: a Raspberry Pi with a 64-bit OS, or an Android phone (Termux).
 * It's in every edit_lang, also on x86-64, for edit_lang --build --target=ARM64 (see backend.c).
 *
 * Same plan as codegen.c, translated:
 *   x86-64            ARM64
 *   rax (result)      x0
 *   rcx (second)      x1
 *   rdi..r9 (args)    x0..x5
 *   rbp (frame)       x29, with the return address saved next to it (x30)
 *   call r10          blr x16
 *   mov rax, imm64    ldr x0, <literal>: an 8-byte slot after the function's code
 *
 * Constants live in those 8-byte slots (a "literal pool"), so the bytes are the numbers
 * here too: 10 is 0a 00 00 00 00 00 00 00 in the machine code, and patching that byte
 * changes the number. @attr values live in the same slots.
 *
 * ARM has separate instruction and data caches: after changing code, the CPU must be
 * told (arena_write_end does it, and so do the helpers below), or it may run old bytes.
 *
 * This file, arm64.c, is used by backend.c and image.c. What they use is declared in arm64.h and backend.h. */
#include "edit.h"
#include "builtins.h"
#include "arm64.h"
#include "backend.h"
#include "image.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static const int ARG_REGS[EDIT_MAX_PARAMS] = { ARM64_X0, ARM64_X1, ARM64_X2, ARM64_X3, ARM64_X4, ARM64_X5 };

/* LocalVar, PendingRest, Scope and Emitter are the same as in codegen.c. Why their fields have these types is explained there. */
typedef struct {
    char name[EDIT_MAX_NAME];
    int  frame_offset;          /* the slot is at x29 - frame_offset */
} LocalVar;

/* What a literal slot holds. */
typedef enum {
    LITERAL_VALUE,              /* the number itself */
    LITERAL_CODE_ADDRESS,       /* the executable address of an offset in this code */
} LiteralKind;

typedef struct {
    size_t      load_offset;    /* the ldr that reads it. How far from the start and not a pointer, because the code moves when it grows */
    LiteralKind kind;
    uint64_t    value;          /* LITERAL_VALUE: the value; LITERAL_CODE_ADDRESS: the code offset. 64 bits that are only written down */
    AttrEntry  *attr;           /* an @attr site: registered once the code is in place */
    bool        is_address;     /* only right in this run of edit: --build has to know (load_address) */
    char        note[EDIT_MAX_NAME + 32];   /* a copy: the caller often has the text in an array that's gone when the slots are written */
} Literal;

/* [first | rest]: where its values are, and the list it's made from */
typedef struct { const ListPattern *pattern; int base, value_slot; } PendingRest;
#define MAX_FAILS 64   /* the places where the patterns of one clause can say no */

/* The while, once and try blocks around the code being compiled. break and return jump out of them. */
typedef struct Scope {
    bool          is_loop;
    bool          is_try;
    size_t       *sites;         /* a loop: the jumps of its breaks. once: which of e->literals get the new branch, not of e->insns */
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
    uint8_t   *buffer;
    size_t     length;
    size_t     capacity;

    InsnInfo  *insns;
    size_t     insn_count;
    size_t     insn_capacity;

    LocalVar   locals[EDIT_MAX_LOCALS];
    int        local_count;
    LocalVar   waiting[EDIT_MAX_LOCALS]; /* slots already set to 0, for variables first set in code that may not run */
    int        waiting_count;
    int        waiting_base;             /* a case or cond arm sees only its own */
    int        frame_bytes;
    bool       top_level;
    const char *file;        /* the loaded file this code is from, or NULL */
    const char *path;        /* its __file__, or NULL */
    const char *function;    /* its __function__, or NULL in top-level code */

    Scope     *scope;        /* the innermost while or once block */

    PendingRest rests[EDIT_MAX_PARAMS];   /* rest lists of the clause being compiled, that still have to be made */
    int         rest_count;

    Literal   *literals;
    size_t     literal_count;
    size_t     literal_capacity;

    char      *error;
    size_t     error_size;
    bool       failed;
    int        current_line;
} Emitter;

/* Notes the first error while compiling. After that nothing more is made (see "failed"). */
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

static void out_of_memory(void) { fprintf(stderr, "edit: out of memory\n"); exit(1); }

/* Makes sure there's room for "extra" more bytes of machine code. */
static void emit_reserve(Emitter *emitter, size_t extra) {
    if (emitter->length + extra <= emitter->capacity) return;
    size_t next = emitter->capacity ? emitter->capacity * 2 : 256;
    while (next < emitter->length + extra) next *= 2;
    emitter->buffer = realloc(emitter->buffer, next);
    if (!emitter->buffer) out_of_memory();
    emitter->capacity = next;
}

/* Adds bytes to the code, with a line of text for them. "args" is the "..." of a function that called this one: a function can't pass its
 * own "..." on, but it can make a va_list of it and pass that. The answer is a number and not a pointer: emitter->insns can move. */
static size_t emit_bytes(Emitter *emitter, const uint8_t *bytes, size_t count, bool is_prologue, bool is_epilogue,
                         const char *format, va_list args) {
    size_t start = emitter->length;
    emit_reserve(emitter, count);
    memcpy(emitter->buffer + emitter->length, bytes, count);
    emitter->length += count;
    if (emitter->insn_count == emitter->insn_capacity) {
        size_t next = emitter->insn_capacity ? emitter->insn_capacity * 2 : 64;
        emitter->insns = realloc(emitter->insns, next * sizeof(InsnInfo));
        if (!emitter->insns) out_of_memory();
        emitter->insn_capacity = next;
    }
    InsnInfo *info = &emitter->insns[emitter->insn_count++];
    info->offset = start;
    info->length = count;
    info->line = emitter->current_line;
    info->is_prologue = is_prologue;
    info->is_epilogue = is_epilogue;
    vsnprintf(info->nasm, sizeof(info->nasm), format, args);
    return emitter->insn_count - 1;
}

/* Writes an instruction or number as 4 bytes, the lowest first. */
static void put_u32(uint8_t *dest, uint32_t value) {
    for (int i = 0; i < 4; i++) dest[i] = (uint8_t)(value >> (8 * i));
}
/* And back. Each byte becomes a uint32_t before the shift: C would make an int of it, and a byte from 0x80 up, shifted by 24, doesn't fit
 * in one. */
static uint32_t get_u32(const uint8_t *source) {
    return (uint32_t)source[0] | (uint32_t)source[1] << 8 | (uint32_t)source[2] << 16 | (uint32_t)source[3] << 24;
}

/* The same with 8 bytes, for addresses and big numbers. */
static void put_u64(uint8_t *dest, uint64_t value) {
    put_u32(dest, (uint32_t)value);
    put_u32(dest + 4, (uint32_t)(value >> 32));
}

/* One instruction word. Returns its index in e->insns.
 * The __attribute__ makes the compiler compare the text with the values after it, as it does for printf: "%d" with a size_t is an error
 * then. */
static size_t emit_word_tagged(Emitter *e, uint32_t word, bool is_prologue, bool is_epilogue, const char *format, ...)
    __attribute__((format(printf, 5, 6)));
/* Adds one instruction. On ARM64 each one is exactly 4 bytes. The text is what inspect_asm shows for it. */
static size_t emit_word_tagged(Emitter *e, uint32_t word, bool is_prologue, bool is_epilogue, const char *format, ...) {
    uint8_t bytes[4];
    put_u32(bytes, word);
    va_list args;
    va_start(args, format);
    size_t index = emit_bytes(e, bytes, 4, is_prologue, is_epilogue, format, args);
    va_end(args);
    return index;
}
#define emit_word(e, word, ...) emit_word_tagged((e), (word), false, false, __VA_ARGS__)

/* Data in the code (a literal slot), listed by inspect_asm like an instruction. */
static size_t emit_data(Emitter *e, const uint8_t *bytes, size_t count, const char *format, ...)
    __attribute__((format(printf, 4, 5)));
/* Adds bytes that aren't instructions, like the big numbers behind a function. */
static size_t emit_data(Emitter *e, const uint8_t *bytes, size_t count, const char *format, ...) {
    va_list args;
    va_start(args, format);
    size_t index = emit_bytes(e, bytes, count, false, false, format, args);
    va_end(args);
    return index;
}

/* Takes 8 more bytes on the stack, for a variable or a value that's needed later. A slot is named by how far it is below x29, the register that
 * stays the same during the whole function. */
static int alloc_slot(Emitter *emitter) {
    emitter->frame_bytes += 8;
    return emitter->frame_bytes;
}

/* Several slots next to each other, for when C code goes through them. */
static int alloc_slots_contiguous(Emitter *emitter, int count) {
    if (count <= 0) return 0;
    emitter->frame_bytes += count * 8;
    return emitter->frame_bytes;
}

/* The slot of a variable, or -1. The newest one is found first. */
static int find_local(const Emitter *emitter, const char *name) {
    for (int i = emitter->local_count - 1; i >= 0; i--) {
        if (strcmp(emitter->locals[i].name, name) == 0) return emitter->locals[i].frame_offset;
    }
    return -1;
}

/* The slot kept for a variable that code which may not run (an if, a while, ...) is going to set. */
static int find_waiting(const Emitter *emitter, const char *name) {
    for (int i = emitter->waiting_count - 1; i >= emitter->waiting_base; i--) {
        if (strcmp(emitter->waiting[i].name, name) == 0) return emitter->waiting[i].frame_offset;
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
    emitter->locals[emitter->local_count].frame_offset = slot;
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

/* ---------- Building blocks ---------- */

/* x17 = x29 - offset, for slots too far for ldur/stur */
static void slot_address(Emitter *e, int reg, int offset) {
    if (offset < 4096) {
        emit_word(e, arm64_sub_immediate(reg, ARM64_FP, (uint32_t)offset, false), "sub x%d, x29, #%d", reg, offset);
    } else {
        emit_word(e, arm64_sub_immediate(reg, ARM64_FP, (uint32_t)offset >> 12, true), "sub x%d, x29, #%d, lsl #12", reg, offset >> 12);
        emit_word(e, arm64_sub_immediate(reg, reg, (uint32_t)offset & 0xfffu, false), "sub x%d, x%d, #%d", reg, reg, offset & 0xfff);
    }
}

/* Puts a register into a slot. An instruction has room for a distance of up to 256; for more, the address is worked out in x17 first. */
static void store_slot(Emitter *e, int offset, int reg) {
    if (offset <= 256) {
        emit_word(e, arm64_stur(reg, ARM64_FP, -offset), "stur x%d, [x29, #-%d]", reg, offset);
        return;
    }
    slot_address(e, ARM64_X17, offset);
    emit_word(e, arm64_store(8, reg, ARM64_X17), "str x%d, [x17]", reg);
}

/* From a slot into a register. */
static void load_slot(Emitter *e, int reg, int offset) {
    if (offset <= 256) {
        emit_word(e, arm64_ldur(reg, ARM64_FP, -offset), "ldur x%d, [x29, #-%d]", reg, offset);
        return;
    }
    slot_address(e, ARM64_X17, offset);
    emit_word(e, arm64_load(8, reg, ARM64_X17), "ldr x%d, [x17]", reg);
}

/* An instruction of 4 bytes can't hold a 64-bit number. So big numbers are written behind the function, and the code loads them from there. This
 * notes one, to be written at the end. The answer points into the array e->literals: it's only right until the next add_literal, which can
 * move the array. Use it at once, and don't keep it. */
static Literal *add_literal(Emitter *e, size_t load_offset, LiteralKind kind, uint64_t value, const char *note) {
    if (e->literal_count == e->literal_capacity) {
        size_t next = e->literal_capacity ? e->literal_capacity * 2 : 16;
        e->literals = realloc(e->literals, next * sizeof(Literal));
        if (!e->literals) out_of_memory();
        e->literal_capacity = next;
    }
    Literal *literal = &e->literals[e->literal_count++];
    memset(literal, 0, sizeof(*literal));
    literal->load_offset = load_offset;
    literal->kind = kind;
    literal->value = value;
    snprintf(literal->note, sizeof(literal->note), "%s", note ? note : "");
    return literal;
}

/* ldr xREG, =value: the value goes into the literal pool after the code. */
static Literal *load_constant(Emitter *e, int reg, uint64_t value, const char *note) {
    size_t index;
    if (note) index = emit_word(e, arm64_ldr_literal(reg, 0), "ldr x%d, =0x%llx  ; %s", reg, (unsigned long long)value, note);
    else      index = emit_word(e, arm64_ldr_literal(reg, 0), "ldr x%d, =%lld", reg, (long long)value);
    return add_literal(e, e->insns[index].offset, LITERAL_VALUE, value, note);
}

/* load_constant for an address. Every address has to go through here: with load_constant the code would work today, and crash in a program made
 * with --build, which puts the code in a file and fills in other addresses when it starts (image.c). */
static void load_address(Emitter *e, int reg, uint64_t address, const char *note) {
    load_constant(e, reg, address, note)->is_address = true;
}

/* xzr is a register that's always 0. */
static void load_zero(Emitter *e, int reg) {
    emit_word(e, arm64_mov(reg, ARM64_ZERO), "mov x%d, xzr", reg);
}

/* Calls a C function whose address is known now. */
static void call_address(Emitter *e, const void *target, const char *label) {
    load_address(e, ARM64_X16, (uint64_t)(uintptr_t)target, label);
    emit_word(e, ARM64_BLR_X16, "blr x16  ; %s", label);
}

/* The end of a function: gives the stack back, restores the registers of the caller, and returns. */
static void emit_epilogue(Emitter *e) {
    emit_word_tagged(e, ARM64_DROP_FRAME, false, true, "mov sp, x29");
    emit_word_tagged(e, ARM64_POP_FRAME, false, true, "ldp x29, x30, [sp], #16");
    emit_word_tagged(e, ARM64_RET, false, true, "ret");
}

/* Branches are emitted pointing at themselves and aimed later. */
static size_t emit_cbz(Emitter *e, int reg)  { return emit_word(e, arm64_cbz(reg, 0), "cbz x%d, <pending>", reg); }

/* Jumps whose goal isn't known yet; aim_branch fills it in. */
static size_t emit_cbnz(Emitter *e, int reg) { return emit_word(e, arm64_cbnz(reg, 0), "cbnz x%d, <pending>", reg); }
static size_t emit_b_ne(Emitter *e)          { return emit_word(e, arm64_b_condition(ARM64_NE, 0), "b.ne <pending>"); }
static size_t emit_jump(Emitter *e)          { return emit_word(e, arm64_b(0), "b <pending>"); }

/* cbz, cbnz, b.cond and ldr (literal) reach 1 MB either way; b reaches 128 MB. */
#define ARM64_NEAR_REACH (1 << 20)
#define ARM64_FAR_REACH  (1 << 27)

/* Is a distance short enough? ARM64 jumps have room for a limited one. With a sign, for jumps back, and in 64 bits: a distance that's too
 * big has to arrive here as it is. Cut to 32 bits first, it could look small. */
static bool within(int64_t distance, int64_t reach) { return distance >= -reach && distance < reach; }

/* Now the goal of a jump is known: writes the distance into the instruction. */
static void aim_branch(Emitter *e, size_t insn_index, size_t target_offset) {
    InsnInfo *info = &e->insns[insn_index];
    uint8_t *at = e->buffer + info->offset;
    uint32_t word = get_u32(at);   /* the instruction as one number, so that masks can ask which one it is: its highest bits tell */
    int64_t full_distance = (int64_t)target_offset - (int64_t)info->offset;
    bool far = (word & 0xfc000000u) == 0x14000000u;
    if (!within(full_distance, far ? ARM64_FAR_REACH : ARM64_NEAR_REACH)) {
        emit_error(e, "line %d: this function is too big for an ARM64 branch (%lld bytes away)", info->line, (long long)full_distance);
        return;
    }
    int32_t distance = (int32_t)full_distance;
    char text[sizeof(info->nasm)];
    if ((word & 0xfc000000u) == 0x14000000u) {
        word = arm64_b(distance);
        snprintf(text, sizeof(text), "b +0x%zx", target_offset);
    } else if ((word & 0x7e000000u) == 0x34000000u) {
        int reg = (int)(word & 31u);
        bool not_zero = (word & 0x01000000u) != 0;
        word = not_zero ? arm64_cbnz(reg, distance) : arm64_cbz(reg, distance);
        snprintf(text, sizeof(text), "%s x%d, +0x%zx", not_zero ? "cbnz" : "cbz", reg, target_offset);
    } else {
        int condition = (int)(word & 15u);
        word = arm64_b_condition(condition, distance);
        snprintf(text, sizeof(text), "b.%s +0x%zx", condition == ARM64_NE ? "ne" : condition == ARM64_EQ ? "eq" : "cond", target_offset);
    }
    put_u32(at, word);
    snprintf(info->nasm, sizeof(info->nasm), "%s", text);
}

/* ---------- Helpers the machine code calls ---------- */

/* Where a byte of the writable view of code is in the executable view. */
static uint8_t *executable_of(Runtime *rt, uint8_t *writable) {
    for (size_t i = 0; i < rt->code.chunk_count; i++) {
        ArenaChunk *chunk = &rt->code.chunks[i];
        if (writable >= chunk->writable && writable < chunk->writable + chunk->capacity) {
            return chunk->executable + (writable - chunk->writable);
        }
    }
    return NULL;
}

/* @name = value: store the value into every site (the literal slots in machine code,
 * plus the stored value itself), and tell the CPU the code changed. */
int64_t arm64_set_attribute(int64_t value, int64_t **table_address, Runtime *rt) {
    int64_t *table = *table_address;
    int64_t count = table[0];
    for (int64_t site = 1; site <= count; site++) {
        uint8_t *writable = (uint8_t *)(uintptr_t)table[site + 1];   /* the table has words in it: a count, a value, and then addresses */
        uint8_t *executable = executable_of(rt, writable);
        if (!executable) { memcpy(writable, &value, sizeof(value)); continue; }   /* the stored value itself */
        arena_write_begin(rt, &rt->code, executable, sizeof(value));
        memcpy(writable, &value, sizeof(value));
        arena_write_end(rt, &rt->code, executable, sizeof(value));
    }
    return value;
}

/* once: replace one instruction (the branch at the start of the block) and tell the CPU. */
void arm64_patch_word(Runtime *rt, uint8_t *executable, uint32_t word) {
    uint8_t *writable = arena_writable(&rt->code, executable);
    if (!writable) return;
    arena_write_begin(rt, &rt->code, executable, 4);
    put_u32(writable, word);
    arena_write_end(rt, &rt->code, executable, 4);
}

/* ---------- Expressions ---------- */

static void emit_expr(Emitter *e, const Expr *expr, bool tail);
static int emit_bytes_match(Emitter *e, const Expr *pattern, int value_slot, bool must);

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
    /* The size is the index: 1, 2, 4 or 8, so 9 places. The five others are NULL, and find_memory_access never gives those sizes. */
    static const char *const LOAD_TEXT[9]  = { [1] = "ldrb w0, [x0]  ; load_byte", [2] = "ldrh w0, [x0]  ; load_16",
                                               [4] = "ldr w0, [x0]  ; load_32 (clears the top half)", [8] = "ldr x0, [x0]  ; load_word" };
    static const char *const STORE_TEXT[9] = { [1] = "strb w1, [x0]  ; store_byte", [2] = "strh w1, [x0]  ; store_16",
                                               [4] = "str w1, [x0]  ; store_32", [8] = "str x1, [x0]  ; store_word" };
    emit_expr(e, expr->as.call.args.items[0], false);
    if (e->failed) return;
    if (is_load) {
        emit_word(e, arm64_load(access->size, ARM64_X0, ARM64_X0), "%s", LOAD_TEXT[access->size]);
        return;
    }
    int address_slot = alloc_slot(e);
    store_slot(e, address_slot, ARM64_X0);
    emit_expr(e, expr->as.call.args.items[1], false);
    if (e->failed) return;
    emit_word(e, arm64_mov(ARM64_X1, ARM64_X0), "mov x1, x0");
    load_slot(e, ARM64_X0, address_slot);
    emit_word(e, arm64_store(access->size, ARM64_X1, ARM64_X0), "%s", STORE_TEXT[access->size]);
    emit_word(e, arm64_mov(ARM64_X0, ARM64_X1), "mov x0, x1  ; the stored value");
}

/* A call of one of the C functions behind the builtins. All arguments are worked out into slots first, and only then go into the registers,
 * because working out the next one uses those registers too. */
static void emit_c_call(Emitter *e, bool pass_rt, void *function, const char *label, const ExprList *args) {
    size_t argc = args->count;
    int slots[EDIT_MAX_ARGS];
    for (size_t i = 0; i < argc; i++) {
        emit_expr(e, args->items[i], false);
        if (e->failed) return;
        slots[i] = alloc_slot(e);
        store_slot(e, slots[i], ARM64_X0);
    }
    int reg_index = 0;
    if (pass_rt) load_address(e, ARG_REGS[reg_index++], (uint64_t)(uintptr_t)e->rt, "runtime");
    for (size_t i = 0; i < argc; i++) load_slot(e, ARG_REGS[reg_index++], slots[i]);
    call_address(e, function, label);
}

/* A call of a builtin. A few, like load8, become instructions right here. The others are in the table of builtins.c. */
static void emit_builtin_call(Emitter *e, const Expr *expr) {
    const char *name = expr->as.call.callee;
    size_t argc = expr->as.call.args.count;

    if (is_memory_name(name)) { emit_memory_builtin(e, expr); return; }
    if (is_byte_swap_name(name)) {
        if (argc != 1) { emit_argument_count(e, expr); return; }
        emit_expr(e, expr->as.call.args.items[0], false);
        if (e->failed) return;
        if (strcmp(name, "byte_swap") == 0) {
            emit_word(e, arm64_rev(ARM64_X0, ARM64_X0), "rev x0, x0  ; byte_swap");
        } else if (strcmp(name, "byte_swap_32") == 0) {
            emit_word(e, arm64_rev32(ARM64_X0, ARM64_X0), "rev w0, w0  ; byte_swap_32 (clears the top half)");
        } else {
            emit_word(e, arm64_rev16(ARM64_X0, ARM64_X0), "rev16 w0, w0  ; byte_swap_16");
            emit_word(e, arm64_uxth(ARM64_X0, ARM64_X0), "uxth w0, w0");
        }
        return;
    }

    if (is_patch_name(name)) {
        if (argc < 3) { emit_argument_count(e, expr); return; }
        int function_slot = alloc_slot(e);
        int offset_slot = alloc_slot(e);
        emit_expr(e, expr->as.call.args.items[0], false);
        store_slot(e, function_slot, ARM64_X0);
        emit_expr(e, expr->as.call.args.items[1], false);
        store_slot(e, offset_slot, ARM64_X0);
        for (size_t k = 2; k < argc; k++) {
            int value_slot = alloc_slot(e);
            emit_expr(e, expr->as.call.args.items[k], false);
            store_slot(e, value_slot, ARM64_X0);
            load_slot(e, ARM64_X2, offset_slot);
            if (k > 2) {
                load_constant(e, ARM64_X9, (uint64_t)(k - 2), "byte index");
                emit_word(e, arm64_add(ARM64_X2, ARM64_X2, ARM64_X9), "add x2, x2, x9");
            }
            load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
            load_slot(e, ARM64_X1, function_slot);
            load_slot(e, ARM64_X3, value_slot);
            call_address(e, (void *)(uintptr_t)rt_builtin_patch_byte, "rt_builtin_patch_byte");
        }
        return;
    }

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
 * must: 1, 0, or -1 for a function without this parameter. value_slot: 0 for none (the first slot is 8). */
static void emit_list_call(Emitter *e, const ListPattern *pattern, int base, int value_slot, int must, void *function, const char *label) {
    load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
    load_address(e, ARM64_X1, (uint64_t)(uintptr_t)pattern, "[...] as a pattern");
    slot_address(e, ARM64_X2, base);
    if (value_slot) load_slot(e, ARM64_X3, value_slot);
    if (must >= 0) load_constant(e, ARM64_X4, (uint64_t)must, must ? "it has to fit" : "it may not fit");
    call_address(e, function, label);
}

/* A jump that's taken if x0 is 0, which means false. */
static size_t emit_jump_if_zero(Emitter *e) { return emit_cbz(e, ARM64_X0); }

/* The values are in their slots if it fits. The rests aren't made yet: emit_rests_and_guard does that when all the patterns fit. */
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
            load_slot(e, ARM64_X0, slot);
            load_slot(e, ARM64_X1, existing);
            emit_word(e, arm64_cmp(ARM64_X0, ARM64_X1), "cmp x0, x1");
            if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_b_ne(e);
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
        size_t to_drop = emit_cbz(e, ARM64_X0);
        size_t to_body = emit_jump(e);
        aim_branch(e, to_drop, e->length);
        for (int r = 0; r < rest_count; r++) emit_list_call(e, rests[r].pattern, rests[r].base, 0, -1, (void *)(uintptr_t)rt_list_drop_rests, "rt_list_drop_rests");
        load_zero(e, ARM64_X0);
        if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_jump_if_zero(e);
        aim_branch(e, to_body, e->length);
        return;
    }
    if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_jump_if_zero(e);
}

/* Code that compares the value in a slot with a pattern, and jumps to the next clause if it doesn't fit. */
static void emit_pattern_match(Emitter *e, const Expr *pattern, int value_slot, size_t *fail_jumps, size_t *fail_count, size_t max_fails) {
    if (pattern->kind == EXPR_VAR) {
        if (strcmp(pattern->as.var.name, "_") == 0) return;
        int existing = find_local(e, pattern->as.var.name);
        if (existing >= 0) {
            load_slot(e, ARM64_X0, value_slot);
            load_slot(e, ARM64_X1, existing);
            emit_word(e, arm64_cmp(ARM64_X0, ARM64_X1), "cmp x0, x1");
            if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_b_ne(e);
        } else {
            bind_local_to_slot(e, pattern->as.var.name, value_slot);
        }
        return;
    }
    if (pattern->kind == EXPR_INT || pattern->kind == EXPR_FLOAT || pattern->kind == EXPR_ATOM) {
        if (pattern->kind != EXPR_ATOM) load_constant(e, ARM64_X1, (uint64_t)pattern->as.int_value, NULL);
        else load_address(e, ARM64_X1, (uint64_t)rt_intern_string(e->rt, pattern->as.string_value), pattern->as.string_value);
        load_slot(e, ARM64_X0, value_slot);
        emit_word(e, arm64_cmp(ARM64_X0, ARM64_X1), "cmp x0, x1");
        if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_b_ne(e);
        return;
    }
    if (pattern->kind == EXPR_STRING) {
        load_slot(e, ARM64_X0, value_slot);
        load_address(e, ARM64_X1, (uint64_t)rt_intern_string(e->rt, pattern->as.string_value), pattern->as.string_value);
        call_address(e, (void *)(uintptr_t)rt_text_fits, "rt_text_fits");
        if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_cbz(e, ARM64_X0);
        return;
    }
    if (pattern->kind == EXPR_BYTES) {
        int base = emit_bytes_match(e, pattern, value_slot, false);
        if (e->failed) return;
        if (room_for_jump(e, *fail_count, max_fails)) fail_jumps[(*fail_count)++] = emit_cbz(e, ARM64_X0);
        for (size_t i = 0; i < pattern->as.bytes.items.count; i++) {
            const Expr *item = pattern->as.bytes.items.items[i];
            if (item->kind == EXPR_VAR && strcmp(item->as.var.name, "_") != 0) bind_local_to_slot(e, item->as.var.name, base - (int)i * 8);
        }
        return;
    }
    if (pattern->kind == EXPR_LIST) { emit_list_pattern(e, pattern, value_slot, fail_jumps, fail_count, max_fails); return; }
    emit_error(e, "unsupported pattern kind");
}

/* x0 = x0 / x1 (quotient) or x0 % x1 (remainder). ARM's sdiv never faults: dividing by
 * zero gives 0. x86 stops with SIGFPE, and so does edit here, by raising it: the
 * signal arrives at the instruction after the svc, inside this function, so the error
 * names the right function and line. (The smallest integer divided by -1 too.) */
static void emit_division(Emitter *e, bool remainder) {
    size_t to_raise = emit_cbz(e, ARM64_X1);
    emit_word(e, arm64_cmn_immediate(ARM64_X1, 1), "cmn x1, #1  ; dividing by -1?");
    size_t not_minus_one = emit_b_ne(e);
    load_constant(e, ARM64_X9, (uint64_t)INT64_MIN, "the smallest integer");
    emit_word(e, arm64_cmp(ARM64_X0, ARM64_X9), "cmp x0, x9");
    size_t not_smallest = emit_b_ne(e);
    aim_branch(e, to_raise, e->length);
    emit_word(e, arm64_movz(ARM64_X8, ARM64_SYSTEM_CALL_GETPID), "mov x8, #%d  ; getpid", ARM64_SYSTEM_CALL_GETPID);
    emit_word(e, ARM64_SVC, "svc #0");
    emit_word(e, arm64_mov(ARM64_X9, ARM64_X0), "mov x9, x0");
    emit_word(e, arm64_movz(ARM64_X8, ARM64_SYSTEM_CALL_GETTID), "mov x8, #%d  ; gettid", ARM64_SYSTEM_CALL_GETTID);
    emit_word(e, ARM64_SVC, "svc #0");
    emit_word(e, arm64_mov(ARM64_X1, ARM64_X0), "mov x1, x0");
    emit_word(e, arm64_mov(ARM64_X0, ARM64_X9), "mov x0, x9");
    emit_word(e, arm64_movz(ARM64_X2, 8), "mov x2, #8  ; SIGFPE");
    emit_word(e, arm64_movz(ARM64_X8, ARM64_SYSTEM_CALL_TGKILL), "mov x8, #%d  ; tgkill: raise SIGFPE here", ARM64_SYSTEM_CALL_TGKILL);
    emit_word(e, ARM64_SVC, "svc #0");
    aim_branch(e, not_minus_one, e->length);
    aim_branch(e, not_smallest, e->length);
    emit_word(e, arm64_sdiv(ARM64_X9, ARM64_X0, ARM64_X1), "sdiv x9, x0, x1");
    if (remainder) emit_word(e, arm64_msub(ARM64_X0, ARM64_X9, ARM64_X1, ARM64_X0), "msub x0, x9, x1, x0  ; the remainder");
    else           emit_word(e, arm64_mov(ARM64_X0, ARM64_X9), "mov x0, x9");
}

/* Before code that may not run: a variable it's the first to set starts as 0 (nil), the same as
 * a top-level variable. Without this, reading it later would give whatever was on the stack. */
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
    waiting->frame_offset = slot;
    load_zero(e, ARM64_X0);
    store_slot(e, slot, ARM64_X0);
    char *text = e->insns[e->insn_count - 1].nasm;
    size_t used = strlen(text);
    snprintf(text + used, sizeof(e->insns[0].nasm) - used, "  ; %s starts as 0", name);
}

/* name = the value in x0 */
static void store_variable(Emitter *e, const char *name) {
    if (e->top_level && find_local(e, name) < 0) {
        /* a top-level variable: store it at its fixed address, where the next input finds it */
        TopVariable *variable = rt_get_or_create_variable(e->rt, name);
        load_address(e, ARM64_X1, (uint64_t)(uintptr_t)&variable->value, name);
        emit_word(e, arm64_store(8, ARM64_X0, ARM64_X1), "str x0, [x1]  ; %s", name);
        return;
    }
    store_slot(e, get_or_alloc_local(e, name), ARM64_X0);
}

static void emit_expr_inner(Emitter *e, const Expr *expr, bool tail);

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

/* Rewrites the jump in front of a once block, so the block never runs again. Keeps the value in x0. */
static void emit_once_done(Emitter *e, Scope *once) {
    int value_slot = alloc_slot(e);
    store_slot(e, value_slot, ARM64_X0);
    load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
    size_t address_index = emit_word(e, arm64_ldr_literal(ARM64_X1, 0), "ldr x1, =<the once branch>");
    add_literal(e, e->insns[address_index].offset, LITERAL_CODE_ADDRESS, once->jump_offset, "the once branch");
    load_constant(e, ARM64_X2, 0, "the branch past the block");
    add_site(once, e->literal_count - 1);   /* an index: the array can move */
    call_address(e, (void *)(uintptr_t)arm64_patch_word, "arm64_patch_word  ; rewrite the once branch!");
    load_slot(e, ARM64_X0, value_slot);
}

/* The error handler of a try is no longer wanted. Keeps the value in x0. */
static void emit_try_done(Emitter *e) {
    call_address(e, (void *)(uintptr_t)rt_try_end, "rt_try_end  ; no error: gives the value back");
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
    if (goes_on) add_to(&loop->continues, &loop->continue_count, &loop->continue_capacity, emit_jump(e));
    else add_site(loop, emit_jump(e));
}

/* return x. A tail call isn't possible inside a try: the try has to be closed after the call. */
static void emit_return(Emitter *e, const Expr *expr) {
    if (e->top_level) {
        emit_error(e, "line %d: return only works inside a function (exit(code) ends the program)", expr->line);
        return;
    }
    if (expr->as.return_expr.value) emit_expr(e, expr->as.return_expr.value, !inside_once_or_try(e));
    else load_zero(e, ARM64_X0);
    if (e->failed) return;
    for (Scope *scope = e->scope; scope; scope = scope->outer) if (!scope->is_loop) emit_leave(e, scope);
    emit_epilogue(e);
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
        load_address(e, ARM64_X0, (uint64_t)(uintptr_t)cell->trampoline, "a func");
        return;
    }
    int base = alloc_slots_contiguous(e, (int)captures->count);
    for (size_t i = 0; i < captures->count; i++) {
        emit_expr(e, captures->items[i], false);
        if (e->failed) return;
        store_slot(e, base - (int)i * 8, ARM64_X0);
    }
    load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
    load_address(e, ARM64_X1, (uint64_t)(uintptr_t)cell, "a func");
    slot_address(e, ARM64_X2, base);
    call_address(e, (void *)(uintptr_t)rt_func_new, "rt_func_new  ; the func, with the variables it uses");
}

/* Takes the binary in value_slot apart: x0 is 1 if it fits, and then every item has its value in slot base - i * 8.
 * must: an error if it doesn't fit. */
static int emit_bytes_match(Emitter *e, const Expr *pattern, int value_slot, bool must) {
    size_t count = pattern->as.bytes.items.count;
    int base = alloc_slots_contiguous(e, count ? (int)count : 1);
    for (size_t i = 0; i < count; i++) {
        const Expr *size = pattern->as.bytes.sizes[i];
        if (!size || (size->kind == EXPR_VAR && bytes_name_index(pattern, i, size->as.var.name) >= 0)) continue;
        emit_expr(e, size, false);
        if (e->failed) return base;
        store_slot(e, base - (int)i * 8, ARM64_X0);
    }
    load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
    load_address(e, ARM64_X1, (uint64_t)(uintptr_t)rt_make_bytes_pattern(e->rt, pattern), "<<...>> as a pattern");
    slot_address(e, ARM64_X2, base);
    load_slot(e, ARM64_X3, value_slot);
    load_constant(e, ARM64_X4, must, must ? "it has to fit" : "it may not fit");
    call_address(e, (void *)(uintptr_t)rt_bytes_match, "rt_bytes_match");
    return base;
}

/* assert(x == 5): the two sides are worked out first, so that a failed one can show them */
static void emit_assert(Emitter *e, const Expr *condition) {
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
        store_slot(e, left_slot, ARM64_X0);
        emit_expr(e, condition->as.binary.right, false);
        if (e->failed) return;
        store_slot(e, right_slot, ARM64_X0);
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
    size_t to_fail = emit_cbz(e, ARM64_X0);
    size_t to_end = emit_jump(e);
    aim_branch(e, to_fail, e->length);
    char *text = expr_to_text(condition);
    load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
    load_address(e, ARM64_X1, (uint64_t)rt_intern_string(e->rt, text), "what was asserted");
    if (kind == ASSERT_PLAIN) { load_zero(e, ARM64_X2); load_zero(e, ARM64_X3); }
    else { load_slot(e, ARM64_X2, left_slot); load_slot(e, ARM64_X3, right_slot); }
    load_constant(e, ARM64_X4, (uint64_t)kind, "what to show");
    call_address(e, (void *)(uintptr_t)rt_assert_failed, "rt_assert_failed");
    free(text);
    aim_branch(e, to_end, e->length);
}

/* Code for one node of the tree. Afterwards its value is in x0: that's the rule everything here relies on. "tail" means that nothing is left to
 * do after it, so a call can be a jump. Every instruction remembers the source line it came from, for error messages. */
static void emit_expr(Emitter *e, const Expr *expr, bool tail) {
    if (!expr || e->failed) return;
    int saved_line = e->current_line;
    if (expr->line > 0) e->current_line = expr->line;
    emit_expr_inner(e, expr, tail);
    e->current_line = saved_line;
}

/* The words in x0 and x1 as decimals: they go into the registers for those, d0 and d1, and the result comes back to x0.
 * With nan every comparison is 0, and only != is 1: mi and ls are the "less" for decimals that see to that. */
static void emit_float_operator(Emitter *e, OpKind op) {
    emit_word(e, arm64_fmov_from_x(0, ARM64_X0), "fmov d0, x0");
    emit_word(e, arm64_fmov_from_x(1, ARM64_X1), "fmov d1, x1");
    int condition = ARM64_EQ;
    const char *name = "eq";
    switch (op) {
        case OP_FLOAT_PLUS:  emit_word(e, arm64_fadd(0, 0, 1), "fadd d0, d0, d1"); break;
        case OP_FLOAT_MINUS: emit_word(e, arm64_fsub(0, 0, 1), "fsub d0, d0, d1"); break;
        case OP_FLOAT_STAR:  emit_word(e, arm64_fmul(0, 0, 1), "fmul d0, d0, d1"); break;
        case OP_FLOAT_SLASH: emit_word(e, arm64_fdiv(0, 0, 1), "fdiv d0, d0, d1"); break;
        case OP_FLOAT_NEQ:   condition = ARM64_NE; name = "ne"; break;
        case OP_FLOAT_LT:    condition = ARM64_MI; name = "mi"; break;
        case OP_FLOAT_LE:    condition = ARM64_LS; name = "ls"; break;
        case OP_FLOAT_GT:    condition = ARM64_GT; name = "gt"; break;
        case OP_FLOAT_GE:    condition = ARM64_GE; name = "ge"; break;
        default: break;
    }
    if (op <= OP_FLOAT_SLASH) { emit_word(e, arm64_fmov_to_x(ARM64_X0, 0), "fmov x0, d0"); return; }
    emit_word(e, arm64_fcmp(0, 1), "fcmp d0, d1");
    emit_word(e, arm64_cset(ARM64_X0, condition), "cset x0, %s", name);
}

/* One case for each kind of node (ExprKind in edit.h), in the same order as in codegen.c. What changes there has to change here too; the tests
 * run on both. */
static void emit_expr_inner(Emitter *e, const Expr *expr, bool tail) {
    switch (expr->kind) {
        /* 5: a small number is in the instruction, and a big one behind the function (see add_literal). */
        case EXPR_INT:
            load_constant(e, ARM64_X0, (uint64_t)expr->as.int_value, NULL);
            break;

        /* 3.5: the same. A decimal is 64 bits too, and only the operators like +. treat it as one. */
        case EXPR_FLOAT: {
            char text[40];
            float_to_text(float_of(expr->as.int_value), text, sizeof(text));
            load_constant(e, ARM64_X0, (uint64_t)expr->as.int_value, text);
            break;
        }

        /* "text" and :name: the value is the address of the text, which stays in memory as long as edit runs. */
        case EXPR_ATOM:
        case EXPR_STRING:
            load_address(e, ARM64_X0, (uint64_t)rt_intern_string(e->rt, expr->as.string_value), expr->as.string_value);
            break;

        /* x: one of the special names, or a variable of this function (on the stack), or a top-level one (at a fixed address). */
        case EXPR_VAR: {
            if (is_special_name(expr->as.var.name)) {
                const ExprList none = { 0 };
                const char *special = expr->as.var.name;
                if (strcmp(special, "__pwd__") == 0) emit_c_call(e, true, (void *)(uintptr_t)rt_current_folder, "__pwd__", &none);
                else if (strcmp(special, "__builtins__") == 0) emit_c_call(e, true, (void *)(uintptr_t)rt_builtins_text, "__builtins__", &none);
                else if (strcmp(special, "__debug__") == 0) emit_c_call(e, true, (void *)(uintptr_t)rt_debug_text, "__debug__", &none);
                else if (strcmp(special, "__debug__length__") == 0) {
                    load_address(e, ARM64_X0, (uint64_t)(uintptr_t)&e->rt->debug_length, special);
                    emit_word(e, arm64_load(8, ARM64_X0, ARM64_X0), "ldr x0, [x0]  ; __debug__length__");
                } else {   /* __line__ and __loaded__ are numbers, and the others are texts */
                    int64_t value = rt_special_value(e->rt, special, e->path, e->function, expr->line);
                    if (rt_is_text(value)) load_address(e, ARM64_X0, (uint64_t)value, special);
                    else load_constant(e, ARM64_X0, (uint64_t)value, special);
                }
                break;
            }
            int offset = find_local(e, expr->as.var.name);
            if (offset >= 0) { load_slot(e, ARM64_X0, offset); break; }
            TopVariable *variable = e->top_level ? rt_find_variable(e->rt, expr->as.var.name) : NULL;
            if (!variable) {
                char hint[256];
                hint_for_variable(e->rt, expr->as.var.name, e->top_level, hint, sizeof(hint));
                emit_error(e, "line %d: undefined variable '%s'%s", expr->line, expr->as.var.name, hint);
                return;
            }
            /* a top-level variable: load it from its fixed address */
            load_address(e, ARM64_X0, (uint64_t)(uintptr_t)&variable->value, expr->as.var.name);
            emit_word(e, arm64_load(8, ARM64_X0, ARM64_X0), "ldr x0, [x0]  ; %s", expr->as.var.name);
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
            store_slot(e, value_slot, ARM64_X0);
            if (pattern->kind == EXPR_LIST) {
                const ListPattern *made = rt_make_list_pattern(e->rt, pattern);
                size_t count = rt_list_pattern_count(made);
                int slots = alloc_slots_contiguous(e, count ? (int)count : 1);
                emit_list_call(e, made, slots, value_slot, 1, (void *)(uintptr_t)rt_list_match, "rt_list_match");
                emit_list_call(e, made, slots, value_slot, -1, (void *)(uintptr_t)rt_list_rests, "rt_list_rests");
                for (size_t i = 0; i < count; i++) {
                    bool is_rest;
                    load_slot(e, ARM64_X0, slots - (int)i * 8);
                    store_variable(e, rt_list_pattern_name(made, i, &is_rest));
                }
                load_slot(e, ARM64_X0, value_slot);
                break;
            }
            int base = emit_bytes_match(e, pattern, value_slot, true);
            if (e->failed) return;
            for (size_t i = 0; i < pattern->as.bytes.items.count; i++) {
                const Expr *item = pattern->as.bytes.items.items[i];
                if (item->kind != EXPR_VAR || strcmp(item->as.var.name, "_") == 0) continue;
                load_slot(e, ARM64_X0, base - (int)i * 8);
                store_variable(e, item->as.var.name);
            }
            load_slot(e, ARM64_X0, value_slot);
            break;
        }

        /* "a #{x} b": start a text, add each part, finish it. */
        case EXPR_JOIN: {
            call_address(e, (void *)(uintptr_t)rt_text_start, "rt_text_start  ; \"");
            int builder_slot = alloc_slot(e), value_slot = alloc_slot(e);
            store_slot(e, builder_slot, ARM64_X0);
            for (size_t i = 0; i < expr->as.collection.items.count; i++) {
                emit_expr(e, expr->as.collection.items.items[i], false);
                if (e->failed) return;
                store_slot(e, value_slot, ARM64_X0);
                load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
                load_slot(e, ARM64_X1, builder_slot);
                load_slot(e, ARM64_X2, value_slot);
                call_address(e, (void *)(uintptr_t)rt_text_add, "rt_text_add");
            }
            load_slot(e, ARM64_X0, builder_slot);
            call_address(e, (void *)(uintptr_t)rt_text_end, "rt_text_end  ; \"");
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
            store_slot(e, target_slot, ARM64_X0);
            int arg_slots[EDIT_MAX_ARGS];
            for (size_t i = 0; i < argc; i++) {
                emit_expr(e, expr->as.call_address.args.items[i], false);
                if (e->failed) return;
                arg_slots[i] = alloc_slot(e);
                store_slot(e, arg_slots[i], ARM64_X0);
            }
            for (size_t i = 0; i < argc; i++) load_slot(e, ARG_REGS[i], arg_slots[i]);
            load_slot(e, ARM64_X16, target_slot);
            if (tail) {
                emit_word_tagged(e, ARM64_DROP_FRAME, false, true, "mov sp, x29");
                emit_word_tagged(e, ARM64_POP_FRAME, false, true, "ldp x29, x30, [sp], #16");
                emit_word_tagged(e, arm64_br(ARM64_X16), false, true, "br x16  ; tail call to an address");
            } else {
                emit_word(e, ARM64_BLR_X16, "blr x16  ; an address");
            }
            break;
        }

        /* <<a, b::16>>: start a binary, add each part with its format, finish it. */
        case EXPR_BYTES: {
            call_address(e, (void *)(uintptr_t)rt_bytes_start, "rt_bytes_start  ; <<");
            int builder_slot = alloc_slot(e), value_slot = alloc_slot(e);
            store_slot(e, builder_slot, ARM64_X0);
            for (size_t i = 0; i < expr->as.bytes.items.count; i++) {
                emit_expr(e, expr->as.bytes.items.items[i], false);
                if (e->failed) return;
                store_slot(e, value_slot, ARM64_X0);
                load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
                load_slot(e, ARM64_X1, builder_slot);
                load_slot(e, ARM64_X2, value_slot);
                load_constant(e, ARM64_X3, expr->as.bytes.formats[i], expr->as.bytes.formats[i] & BYTES_BINARY ? "::binary" : "its size in bits");
                call_address(e, (void *)(uintptr_t)rt_bytes_add, "rt_bytes_add");
            }
            load_slot(e, ARM64_X0, builder_slot);
            call_address(e, (void *)(uintptr_t)rt_bytes_end, "rt_bytes_end  ; >>");
            break;
        }

        /* @name: the value is behind the function, and the code loads it from there. Where that is gets noted (a "fixup"), so that @name = x
         * can find and change it. */
        case EXPR_ATTR: {
            AttrEntry *entry = rt_get_or_create_attr(e->rt, expr->as.string_value);
            char label[EDIT_MAX_NAME + 4];
            snprintf(label, sizeof(label), "@%s", expr->as.string_value);
            Literal *literal = load_constant(e, ARM64_X0, (uint64_t)entry->table[1], label);
            literal->attr = entry;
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
            load_address(e, ARM64_X1, (uint64_t)(uintptr_t)&entry->table, label);
            load_address(e, ARM64_X2, (uint64_t)(uintptr_t)e->rt, "runtime");
            call_address(e, (void *)(uintptr_t)arm64_set_attribute, "arm64_set_attribute  ; patch every site in code!");
            break;
        }

        /* once do ... end: starts with a jump that goes nowhere, to the next instruction. When the body is done, that jump is rewritten so
         * that it goes past the body, forever. */
        case EXPR_ONCE: {
            expr_visit_assigns(expr->as.once_expr.body, start_at_zero, e);
            /* b +4 falls into the block; after the first run it becomes a branch past it */
            size_t branch_index = emit_word(e, arm64_b(4), "b +4  ; once (self-patching)");
            size_t branch_offset = e->insns[branch_index].offset;
            Scope scope = { .jump_offset = branch_offset, .outer = e->scope };
            e->scope = &scope;
            emit_expr(e, expr->as.once_expr.body, false);
            e->scope = scope.outer;
            if (e->failed) { free(scope.sites); return; }
            emit_once_done(e, &scope);
            size_t jump_done = emit_jump(e);
            size_t skip_offset = e->length;
            for (size_t i = 0; i < scope.site_count; i++) e->literals[scope.sites[i]].value = arm64_b((int32_t)(skip_offset - branch_offset));
            free(scope.sites);
            load_zero(e, ARM64_X0);
            aim_branch(e, jump_done, e->length);
            break;
        }

        /* [a, b] and %{k => v}: make an empty one, then add each item. The slots keep the values safe during the calls. */
        case EXPR_LIST:
        case EXPR_MAP: {
            bool map = expr->kind == EXPR_MAP;
            const ExprList none = { 0 };
            emit_c_call(e, false, map ? (void *)(uintptr_t)rt_map_new : (void *)(uintptr_t)rt_list_new, map ? "rt_map_new" : "rt_list_new", &none);
            int slots[3] = { alloc_slot(e), alloc_slot(e), alloc_slot(e) };   /* the list or map, and one or two values */
            store_slot(e, slots[0], ARM64_X0);
            size_t parts = map ? 2 : 1;
            for (size_t i = 0; i < expr->as.collection.items.count; i += parts) {
                for (size_t part = 0; part < parts; part++) {
                    emit_expr(e, expr->as.collection.items.items[i + part], false);
                    if (e->failed) return;
                    store_slot(e, slots[1 + part], ARM64_X0);
                }
                load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
                for (size_t part = 0; part <= parts; part++) load_slot(e, ARG_REGS[1 + part], slots[part]);
                if (map) call_address(e, (void *)(uintptr_t)rt_builtin_map_set, "rt_builtin_map_set");
                else     call_address(e, (void *)(uintptr_t)rt_builtin_list_add, "rt_builtin_list_add");
            }
            load_slot(e, ARM64_X0, slots[0]);
            break;
        }

        /* setjmp gives 0 the first time. An error in the body jumps back to it, and then it gives 1 or 2. */
        case EXPR_TRY: {
            expr_visit_assigns(expr, start_at_zero, e);
            const ExprList none = { 0 };
            emit_c_call(e, true, (void *)(uintptr_t)rt_try_begin, "rt_try_begin", &none);
            call_address(e, (void *)(uintptr_t)_setjmp, "setjmp  ; an error in the try comes back here");
            emit_word(e, arm64_uxth(ARM64_X0, ARM64_X0), "uxth w0, w0  ; it's an int");
            size_t to_rescue = emit_cbnz(e, ARM64_X0);
            Scope scope = { .is_try = true, .outer = e->scope };
            e->scope = &scope;
            emit_expr(e, expr->as.try_expr.body, false);
            e->scope = scope.outer;
            if (e->failed) return;
            emit_try_done(e);
            size_t to_end = emit_jump(e);
            aim_branch(e, to_rescue, e->length);
            emit_word(e, arm64_mov(ARM64_X1, ARM64_X0), "mov x1, x0");
            emit_c_call(e, true, (void *)(uintptr_t)rt_try_caught, "rt_try_caught  ; gives the message", &none);
            if (expr->as.try_expr.name) store_variable(e, expr->as.try_expr.name);
            emit_expr(e, expr->as.try_expr.rescue, false);
            aim_branch(e, to_end, e->length);
            break;
        }

        /* x = value. The value stays where it is, so "x = 5" has a value too. */
        case EXPR_ASSIGN: {
            emit_expr(e, expr->as.assign.value, false);
            if (e->failed) return;
            if (is_settable_special_name(expr->as.assign.name)) {
                int slot = alloc_slot(e);
                store_slot(e, slot, ARM64_X0);
                load_slot(e, ARM64_X1, slot);
                load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
                call_address(e, (void *)(uintptr_t)rt_set_debug_length, "rt_set_debug_length");
                break;
            }
            store_variable(e, expr->as.assign.name);
            break;
        }

        /* -x, -.x and not x. */
        case EXPR_UNARY:
            emit_expr(e, expr->as.unary.operand, false);
            if (e->failed) return;
            if (expr->as.unary.op == OP_MINUS) {
                emit_word(e, arm64_neg(ARM64_X0, ARM64_X0), "neg x0, x0");
            } else if (expr->as.unary.op == OP_FLOAT_MINUS) {
                emit_word(e, arm64_flip_sign(ARM64_X0, ARM64_X0), "eor x0, x0, #0x8000000000000000  ; turns the sign of a decimal around");
            } else if (expr->as.unary.op == OP_NOT) {
                emit_word(e, arm64_cmp_immediate(ARM64_X0, 0), "cmp x0, #0");
                emit_word(e, arm64_cset(ARM64_X0, ARM64_EQ), "cset x0, eq");
            }
            break;

        /* a + b and the others. "and" and "or" are special: if the left side already decides, the right one isn't run at all. For all the
         * rest: work out the left side, keep it in a slot, work out the right side, then do the operation with both. */
        case EXPR_BINARY: {
            if (expr->as.binary.op == OP_CONCAT) {
                emit_expr(e, expr->as.binary.left, false);
                if (e->failed) return;
                int left_slot = alloc_slot(e);
                store_slot(e, left_slot, ARM64_X0);
                emit_expr(e, expr->as.binary.right, false);
                if (e->failed) return;
                emit_word(e, arm64_mov(ARM64_X1, ARM64_X0), "mov x1, x0");
                load_slot(e, ARM64_X0, left_slot);
                call_address(e, (void *)(uintptr_t)rt_builtin_string_concat, "rt_builtin_string_concat  ; <> (words are addresses of text)");
                break;
            }
            if (expr->as.binary.op == OP_AND || expr->as.binary.op == OP_OR) {
                expr_visit_assigns(expr->as.binary.right, start_at_zero, e);
                emit_expr(e, expr->as.binary.left, false);
                if (e->failed) return;
                size_t done = expr->as.binary.op == OP_AND ? emit_cbz(e, ARM64_X0) : emit_cbnz(e, ARM64_X0);
                emit_expr(e, expr->as.binary.right, tail);
                aim_branch(e, done, e->length);
                break;
            }

            emit_expr(e, expr->as.binary.left, false);
            if (e->failed) return;
            int left_slot = alloc_slot(e);
            store_slot(e, left_slot, ARM64_X0);
            emit_expr(e, expr->as.binary.right, false);
            if (e->failed) return;
            emit_word(e, arm64_mov(ARM64_X1, ARM64_X0), "mov x1, x0");
            load_slot(e, ARM64_X0, left_slot);

            if (op_is_float(expr->as.binary.op)) { emit_float_operator(e, expr->as.binary.op); break; }

            switch (expr->as.binary.op) {
                case OP_PLUS:    emit_word(e, arm64_add(0, 0, 1), "add x0, x0, x1"); break;
                case OP_MINUS:   emit_word(e, arm64_sub(0, 0, 1), "sub x0, x0, x1"); break;
                case OP_STAR:    emit_word(e, arm64_mul(0, 0, 1), "mul x0, x0, x1"); break;
                case OP_SLASH:   emit_division(e, false); break;
                case OP_PERCENT: emit_division(e, true); break;
                case OP_AMP:     emit_word(e, arm64_and(0, 0, 1), "and x0, x0, x1"); break;
                case OP_BAR:     emit_word(e, arm64_orr(0, 0, 1), "orr x0, x0, x1"); break;
                case OP_CARET:   emit_word(e, arm64_eor(0, 0, 1), "eor x0, x0, x1"); break;
                case OP_SHL:     emit_word(e, arm64_lsl(0, 0, 1), "lsl x0, x0, x1"); break;
                case OP_SHR:     emit_word(e, arm64_asr(0, 0, 1), "asr x0, x0, x1"); break;
                case OP_USHR:    emit_word(e, arm64_lsr(0, 0, 1), "lsr x0, x0, x1"); break;
                case OP_EQ: case OP_NEQ: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                    int condition = ARM64_EQ;
                    const char *name = "eq";
                    switch (expr->as.binary.op) {
                        case OP_EQ:  condition = ARM64_EQ; name = "eq"; break;
                        case OP_NEQ: condition = ARM64_NE; name = "ne"; break;
                        case OP_LT:  condition = ARM64_LT; name = "lt"; break;
                        case OP_LE:  condition = ARM64_LE; name = "le"; break;
                        case OP_GT:  condition = ARM64_GT; name = "gt"; break;
                        case OP_GE:  condition = ARM64_GE; name = "ge"; break;
                        default: break;
                    }
                    emit_word(e, arm64_cmp(ARM64_X0, ARM64_X1), "cmp x0, x1");
                    emit_word(e, arm64_cset(ARM64_X0, condition), "cset x0, %s", name);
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
            if (is_builtin_name(expr->as.call.callee)) { emit_builtin_call(e, expr); break; }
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
                store_slot(e, arg_slots[i], ARM64_X0);
            }
            for (size_t i = 0; i < argc; i++) load_slot(e, ARG_REGS[i], arg_slots[i]);
            CodeCell *target = rt_get_or_create_cell(e->rt, expr->as.call.callee, (int)argc);
            if (target && find_local(e, target->name) >= 0) target->named_like_variable = true;
            if (!target) { emit_error(e, "cannot map memory for %s/%zu", expr->as.call.callee, argc); return; }
            if (tail) {
                load_address(e, ARM64_X16, (uint64_t)(uintptr_t)target->trampoline, target->name);
                emit_word_tagged(e, ARM64_DROP_FRAME, false, true, "mov sp, x29");
                emit_word_tagged(e, ARM64_POP_FRAME, false, true, "ldp x29, x30, [sp], #16");
                emit_word_tagged(e, arm64_br(ARM64_X16), false, true, "br x16  ; tail call %s", target->name);
            } else {
                call_address(e, target->trampoline, target->name);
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
            size_t to_else = emit_cbz(e, ARM64_X0);
            emit_expr(e, expr->as.if_expr.then_branch, tail);
            if (e->failed) return;
            size_t to_end = emit_jump(e);
            aim_branch(e, to_else, e->length);
            if (expr->as.if_expr.else_branch) emit_expr(e, expr->as.if_expr.else_branch, tail);
            else load_zero(e, ARM64_X0);
            aim_branch(e, to_end, e->length);
            break;
        }

        /* cond: like if, else if, else if ... Each test that fails jumps to the next one. What an arm defines is forgotten after it. */
        case EXPR_COND: {
            for (size_t i = 1; i < expr->as.cond_expr.count; i++) expr_visit_assigns(expr->as.cond_expr.clauses[i].test, start_at_zero, e);
            size_t *done_jumps = calloc(expr->as.cond_expr.count + 1, sizeof(size_t));
            if (!done_jumps) out_of_memory();
            size_t done_count = 0;
            for (size_t i = 0; i < expr->as.cond_expr.count; i++) {
                emit_expr(e, expr->as.cond_expr.clauses[i].test, false);
                if (e->failed) { free(done_jumps); return; }
                size_t to_next = emit_cbz(e, ARM64_X0);
                int saved = e->local_count, saved_waiting = e->waiting_count, saved_base = e->waiting_base;
                e->waiting_base = e->waiting_count;
                emit_expr(e, expr->as.cond_expr.clauses[i].body, tail);
                e->local_count = saved; e->waiting_count = saved_waiting; e->waiting_base = saved_base;
                if (e->failed) { free(done_jumps); return; }
                done_jumps[done_count++] = emit_jump(e);
                aim_branch(e, to_next, e->length);
            }
            load_zero(e, ARM64_X0);
            for (size_t i = 0; i < done_count; i++) aim_branch(e, done_jumps[i], e->length);
            free(done_jumps);
            break;
        }

        /* case: the value is kept in a slot, and one pattern after the other is tried on it. If nothing fits, the result is 0. */
        case EXPR_CASE: {
            emit_expr(e, expr->as.case_expr.subject, false);
            if (e->failed) return;
            int subject_slot = alloc_slot(e);
            store_slot(e, subject_slot, ARM64_X0);
            size_t *done_jumps = calloc(expr->as.case_expr.count + 1, sizeof(size_t));
            if (!done_jumps) out_of_memory();
            size_t done_count = 0;
            for (size_t i = 0; i < expr->as.case_expr.count; i++) {
                int saved = e->local_count, saved_waiting = e->waiting_count, saved_base = e->waiting_base;
                e->waiting_base = e->waiting_count;
                size_t fail_jumps[MAX_FAILS];
                size_t fail_count = 0;
                emit_pattern_match(e, expr->as.case_expr.clauses[i].pattern, subject_slot, fail_jumps, &fail_count, MAX_FAILS);
                emit_rests_and_guard(e, expr->as.case_expr.clauses[i].guard, fail_jumps, &fail_count, MAX_FAILS);
                if (e->failed) { free(done_jumps); return; }
                emit_expr(e, expr->as.case_expr.clauses[i].body, tail);
                e->local_count = saved; e->waiting_count = saved_waiting; e->waiting_base = saved_base;
                if (e->failed) { free(done_jumps); return; }
                done_jumps[done_count++] = emit_jump(e);
                for (size_t f = 0; f < fail_count; f++) aim_branch(e, fail_jumps[f], e->length);
            }
            load_zero(e, ARM64_X0);
            for (size_t i = 0; i < done_count; i++) aim_branch(e, done_jumps[i], e->length);
            free(done_jumps);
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
                if (bounds == 1) load_zero(e, ARM64_X0);
                else emit_expr(e, arguments[0], false);
                store_slot(e, at, ARM64_X0);
                emit_expr(e, arguments[bounds == 1 ? 0 : 1], false);
                store_slot(e, end, ARM64_X0);
                if (steps) {
                    emit_expr(e, arguments[2], false);
                    store_slot(e, step, ARM64_X0);
                    load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
                    load_slot(e, ARM64_X1, at);
                    load_slot(e, ARM64_X2, end);
                    load_slot(e, ARM64_X3, step);
                    call_address(e, (void *)(uintptr_t)rt_range_count, "rt_range_count  ; how many rounds");
                    store_slot(e, end, ARM64_X0);
                }
            } else {
                emit_expr(e, list, false);
                store_slot(e, end, ARM64_X0);
                load_zero(e, ARM64_X0);
                store_slot(e, at, ARM64_X0);
            }
            if (e->failed) return;
            expr_visit_assigns(expr, start_at_zero, e);
            size_t loop_start = e->length, to_done;
            if (steps) {
                load_slot(e, ARM64_X0, end);
                to_done = emit_cbz(e, ARM64_X0);
                load_slot(e, ARM64_X0, at);
            } else if (counts) {
                load_slot(e, ARM64_X0, at);
                load_slot(e, ARM64_X1, end);
                emit_word(e, arm64_cmp(ARM64_X0, ARM64_X1), "cmp x0, x1");
                emit_word(e, arm64_cset(ARM64_X1, ARM64_LT), "cset x1, lt");
                to_done = emit_cbz(e, ARM64_X1);
            } else {
                load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
                load_slot(e, ARM64_X1, end);
                slot_address(e, ARM64_X2, at);
                if (value_name) call_address(e, (void *)(uintptr_t)rt_for_pair, "rt_for_pair  ; the next key and value; 0: no more");
                else call_address(e, (void *)(uintptr_t)rt_for_item, "rt_for_item  ; where the item is, or 0");
                to_done = emit_cbz(e, ARM64_X0);
                if (value_name && strcmp(value_name, "_") != 0) {
                    load_slot(e, ARM64_X0, at - 16);
                    store_variable(e, value_name);
                }
                if (value_name) load_slot(e, ARM64_X0, at - 8);
                else emit_word(e, arm64_load(8, ARM64_X0, ARM64_X0), "ldr x0, [x0]");
            }
            if (strcmp(expr->as.for_expr.name, "_") != 0) store_variable(e, expr->as.for_expr.name);
            Scope scope = { .is_loop = true, .outer = e->scope };
            e->scope = &scope;
            emit_expr(e, expr->as.for_expr.body, false);
            e->scope = scope.outer;
            if (e->failed) { free_scope(&scope); return; }
            for (size_t i = 0; i < scope.continue_count; i++) aim_branch(e, scope.continues[i], e->length);
            load_slot(e, ARM64_X0, at);
            if (steps) {
                load_slot(e, ARM64_X1, step);
                emit_word(e, arm64_add(ARM64_X0, ARM64_X0, ARM64_X1), "add x0, x0, x1");
                store_slot(e, at, ARM64_X0);
                load_slot(e, ARM64_X0, end);
                emit_word(e, arm64_sub_immediate(ARM64_X0, ARM64_X0, 1, false), "sub x0, x0, #1");
                store_slot(e, end, ARM64_X0);
            } else {
                emit_word(e, arm64_add_immediate(ARM64_X0, ARM64_X0, 1, false), "add x0, x0, #1");
                store_slot(e, at, ARM64_X0);
            }
            size_t back = emit_jump(e);
            aim_branch(e, back, loop_start);
            aim_branch(e, to_done, e->length);
            for (size_t i = 0; i < scope.site_count; i++) aim_branch(e, scope.sites[i], e->length);
            free_scope(&scope);
            load_zero(e, ARM64_X0);
            break;
        }
        /* while: test, jump out if it's 0, body, jump back to the test. "scope" collects the break and continue in it, whose jumps are filled
         * in at the end. */
        case EXPR_WHILE: {
            expr_visit_assigns(expr->as.while_expr.body, start_at_zero, e);
            size_t loop_start = e->length;
            emit_expr(e, expr->as.while_expr.cond, false);
            if (e->failed) return;
            size_t to_done = emit_cbz(e, ARM64_X0);
            Scope scope = { .is_loop = true, .outer = e->scope };
            e->scope = &scope;
            emit_expr(e, expr->as.while_expr.body, false);
            e->scope = scope.outer;
            if (e->failed) { free_scope(&scope); return; }
            size_t back = emit_jump(e);
            aim_branch(e, back, loop_start);
            for (size_t i = 0; i < scope.continue_count; i++) aim_branch(e, scope.continues[i], loop_start);
            aim_branch(e, to_done, e->length);
            for (size_t i = 0; i < scope.site_count; i++) aim_branch(e, scope.sites[i], e->length);
            free_scope(&scope);
            load_zero(e, ARM64_X0);
            break;
        }

        /* Several lines: each is worked out, and the last one's value is that of the block. */
        case EXPR_BLOCK:
            if (expr->as.block.stmts.count == 0) { load_zero(e, ARM64_X0); break; }
            for (size_t i = 0; i < expr->as.block.stmts.count; i++) {
                bool is_last = (i + 1 == expr->as.block.stmts.count);
                emit_expr(e, expr->as.block.stmts.items[i], tail && is_last);
                if (e->failed) return;
            }
            break;

        /* alter f(x) do ... end: keeps the new function as a template (a tree, not code). When this runs, the bake(...) values are worked out
         * into slots, and rt_builtin_alter_apply in runtime.c compiles the template with them. */
        case EXPR_ALTER:
        case EXPR_CLAUSE_PREPEND: {
            FnDef *template_function = calloc(1, sizeof(FnDef));
            if (!template_function) out_of_memory();
            template_function->name = copy_string(expr->as.alter_expr.target_name);
            template_function->file = e->file;
            template_function->path = e->path;
            template_function->is_cell = true;
            template_function->param_count = expr->as.alter_expr.param_count;
            template_function->clause_count = 1;
            template_function->clause_capacity = 1;
            template_function->clauses = calloc(1, sizeof(FnClause));
            if (!template_function->clauses) out_of_memory();
            FnClause *clause = &template_function->clauses[0];
            clause->param_count = template_function->param_count;
            for (int i = 0; i < template_function->param_count; i++) clause->patterns[i] = expr_clone(expr->as.alter_expr.patterns[i]);
            clause->guard = expr_clone(expr->as.alter_expr.guard);
            clause->body = expr_clone(expr->as.alter_expr.body);

            /* Collect bake(...) expressions across patterns, guard, and body in pre-order */
            int total_bakes = 0;
            for (int i = 0; i < template_function->param_count; i++) total_bakes += expr_count_bakes(clause->patterns[i]);
            total_bakes += expr_count_bakes(clause->guard) + expr_count_bakes(clause->body);
            if (total_bakes > EDIT_MAX_BAKES) {
                emit_error(e, "line %d: alter %s uses %d bake values (at most %d)",
                           expr->line, template_function->name, total_bakes, EDIT_MAX_BAKES);
                fndef_free(template_function);
                return;
            }
            Expr *bake_exprs[EDIT_MAX_BAKES];
            int bake_count = 0;
            for (int i = 0; i < template_function->param_count; i++) expr_collect_bakes(clause->patterns[i], bake_exprs, &bake_count, EDIT_MAX_BAKES);
            expr_collect_bakes(clause->guard, bake_exprs, &bake_count, EDIT_MAX_BAKES);
            expr_collect_bakes(clause->body, bake_exprs, &bake_count, EDIT_MAX_BAKES);

            int64_t template_id = rt_register_template(e->rt, template_function);
            int base_offset = 0;
            if (bake_count > 0) {
                base_offset = alloc_slots_contiguous(e, bake_count);
                for (int i = 0; i < bake_count; i++) {
                    emit_expr(e, bake_exprs[i], false);
                    if (e->failed) return;
                    store_slot(e, base_offset - i * 8, ARM64_X0);
                }
            }
            int64_t mode = (expr->kind == EXPR_CLAUSE_PREPEND) ? 1 : 0;
            load_address(e, ARM64_X0, (uint64_t)(uintptr_t)e->rt, "runtime");
            load_constant(e, ARM64_X1, (uint64_t)template_id, template_function->name);
            if (bake_count > 0) slot_address(e, ARM64_X2, base_offset);
            else load_zero(e, ARM64_X2);
            load_constant(e, ARM64_X3, (uint64_t)bake_count, "bake_count");
            load_constant(e, ARM64_X4, (uint64_t)mode, mode ? "prepend" : "replace");
            call_address(e, (void *)(uintptr_t)rt_builtin_alter_apply, "rt_builtin_alter_apply");
            break;
        }

        case EXPR_BAKE:
            emit_error(e, "line %d: bake(...) only works inside an alter", expr->line);
            break;
    }
}

/* ---------- Placing code in executable memory ---------- */

/* The prologue's two "sub sp" words get the frame size; the literal pool goes after the
 * code (8-byte aligned); every ldr is aimed at its slot; then it's all copied in. */
static bool finalize_to_arena(Runtime *rt, Emitter *e, size_t frame_index, const uint8_t **code_out, size_t *length_out,
                              InsnInfo **insns_out, size_t *insn_count_out, char *error, size_t error_size) {
    /* From here on it's part of two instructions, so it has no sign. Each has 12 bits for a number, together 24: that's the limit. */
    uint32_t frame = (uint32_t)((e->frame_bytes + 15) & ~15);
    if (frame >= (1u << 24)) { snprintf(error, error_size, "function needs too much stack (%u bytes)", frame); return false; }
    InsnInfo *high = &e->insns[frame_index], *low = &e->insns[frame_index + 1];
    put_u32(e->buffer + high->offset, arm64_sub_immediate(ARM64_SP, ARM64_SP, frame >> 12, true));
    snprintf(high->nasm, sizeof(high->nasm), "sub sp, sp, #%u, lsl #12", frame >> 12);
    put_u32(e->buffer + low->offset, arm64_sub_immediate(ARM64_SP, ARM64_SP, frame & 0xfffu, false));
    snprintf(low->nasm, sizeof(low->nasm), "sub sp, sp, #%u  ; frame: %u bytes", frame & 0xfffu, frame);

    if (e->length % 8) emit_word(e, ARM64_NOP, "nop  ; (the literals start 8-byte aligned)");
    size_t pool_start = e->length;
    size_t total = pool_start + e->literal_count * 8;
    if (e->literal_count > 0 && !within((int64_t)total - (int64_t)e->literals[0].load_offset, ARM64_NEAR_REACH)) {
        snprintf(error, error_size, "%s", "this function is too big for ARM64 literal loads (over 1 MB)");
        return false;
    }

    const uint8_t *executable = NULL;
    uint8_t *writable = NULL;
    if (!arena_take(rt, &rt->code, total, &executable, &writable)) {
        snprintf(error, error_size, "cannot map more executable memory");
        return false;
    }

    for (size_t i = 0; i < e->literal_count; i++) {
        Literal *literal = &e->literals[i];
        size_t slot = pool_start + i * 8;
        uint64_t value = literal->kind == LITERAL_CODE_ADDRESS ? (uint64_t)(uintptr_t)(executable + literal->value) : literal->value;
        uint8_t bytes[8];
        put_u64(bytes, value);
        int saved_line = e->current_line;   /* the slot belongs to the line of its ldr */
        for (size_t k = 0; k < e->insn_count; k++) {
            if (e->insns[k].offset == literal->load_offset) { e->current_line = e->insns[k].line; break; }
        }
        emit_data(e, bytes, 8, ".quad 0x%llx  ; for the ldr at +0x%zx%s%s", (unsigned long long)value,
                  literal->load_offset, literal->note[0] ? ": " : "", literal->note);
        e->current_line = saved_line;
        /* aim the ldr at it */
        int32_t distance = (int32_t)((int64_t)slot - (int64_t)literal->load_offset);   /* it fits: "within" checked the longest one above */
        uint32_t load = get_u32(e->buffer + literal->load_offset);
        put_u32(e->buffer + literal->load_offset, arm64_ldr_literal((int)(load & 31u), distance));
    }

    arena_write_begin(rt, &rt->code, executable, total);
    memcpy(writable, e->buffer, total);
    for (size_t i = 0; i < e->literal_count; i++) {
        if (e->literals[i].attr) rt_register_attr_site(rt, e->literals[i].attr, writable + pool_start + i * 8);
    }
    arena_write_end(rt, &rt->code, executable, total);

    /* --build: this code has to go into the program that's being made, with a note about each slot that's only right in this run. */
    if (rt->image) {
        CodeLink *links = malloc((e->literal_count + 1) * sizeof(CodeLink));
        if (!links) out_of_memory();
        size_t count = 0;
        for (size_t i = 0; i < e->literal_count; i++) {
            const Literal *literal = &e->literals[i];
            CodeLink link = { .kind = LINK_ADDRESS, .offset = pool_start + i * 8, .value = literal->value };
            if (literal->attr) { link.kind = LINK_ATTRIBUTE; link.value = (uint64_t)(uintptr_t)literal->attr; }
            else if (literal->kind == LITERAL_CODE_ADDRESS) link.kind = LINK_CODE;
            else if (!literal->is_address) continue;
            links[count++] = link;
        }
        image_add_code(rt, &(MadeCode){ .cell = e->cell, .bytes = e->buffer, .executable = executable, .length = total, .insns = e->insns, .insn_count = e->insn_count,
                                        .pool_start = pool_start, .links = links, .link_count = count });
        free(links);
    }

    *code_out = executable;
    *length_out = total;
    if (insns_out && insn_count_out) {
        *insns_out = e->insns;
        *insn_count_out = e->insn_count;
        e->insns = NULL;
    }
    return true;
}

/* Has the function one clause, without a guard, and with only names as parameters? Then nothing has to be compared. */
static bool is_simple_single_clause(const FnDef *function) {
    if (function->clause_count != 1) return false;
    if (function->clauses[0].guard != NULL) return false;
    for (int i = 0; i < function->clauses[0].param_count; i++) {
        if (function->clauses[0].patterns[i]->kind != EXPR_VAR) return false;
        if (strcmp(function->clauses[0].patterns[i]->as.var.name, "_") == 0) return false;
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

/* A trampoline: ldr x16, [pc + 8]; br x16; then the 8-byte target address. */
static void arm64_write_stub(Runtime *rt, const uint8_t *stub, uint8_t *writable, uint64_t word, const void *target, bool as_argument) {
    uint8_t code[EDIT_FUNC_STUB_SIZE];
    put_u32(code + 0, arm64_ldr_literal(as_argument ? ARM64_X0 : ARM64_X9, 16));
    put_u32(code + 4, arm64_ldr_literal(ARM64_X16, 20));
    put_u32(code + 8, arm64_br(ARM64_X16));
    put_u32(code + 12, ARM64_NOP);
    put_u64(code + 16, word);
    put_u64(code + 24, (uint64_t)(uintptr_t)target);
    arena_write_begin(rt, &rt->trampolines, stub, sizeof(code));
    memcpy(writable, code, sizeof(code));
    arena_write_end(rt, &rt->trampolines, stub, sizeof(code));
}

/* The code between edit and a C function with decimals, for library_function(m, "double pow(double x, double y)"). Edit
 * puts every value in the ordinary registers. C wants its decimals in d0, d1, ..., and the rest in the ordinary ones,
 * without gaps. Gives the length. */
static size_t arm64_make_c_stub(uint8_t *code, const CType *types, int count, CType result, const void *target) {
    size_t n = 0;
    int words = 0, floats = 0;
#define PUT(word) do { put_u32(code + n, word); n += 4; } while (0)
    PUT(ARM64_PUSH_FRAME);
    PUT(ARM64_SET_FRAME);
    for (int i = 0; i < count; i++) {
        if (types[i] == C_DOUBLE || types[i] == C_FLOAT) {
            PUT(arm64_fmov_from_x(floats, i));
            if (types[i] == C_FLOAT) PUT(arm64_fcvt_to_32(floats, floats));
            floats++;
        } else {
            if (words != i) PUT(arm64_mov(words, i));
            words++;
        }
    }
    size_t load = n;
    PUT(0);                                                   /* ldr x16, target: below, when its place is known */
    PUT(ARM64_BLR_X16);
    if (result == C_FLOAT) PUT(arm64_fcvt_to_64(0, 0));
    if (result == C_FLOAT || result == C_DOUBLE) PUT(arm64_fmov_to_x(ARM64_X0, 0));
    else if (result == C_INT) PUT(arm64_sxtw(ARM64_X0, ARM64_X0));
    else if (result == C_UNSIGNED) PUT(arm64_uxtw(ARM64_X0, ARM64_X0));
    else if (result == C_SHORT) PUT(arm64_sxth(ARM64_X0, ARM64_X0));
    else if (result == C_UNSIGNED_SHORT) PUT(arm64_uxth(ARM64_X0, ARM64_X0));
    else if (result == C_SIGNED_CHAR) PUT(arm64_sxtb(ARM64_X0, ARM64_X0));
    else if (result == C_UNSIGNED_CHAR) PUT(arm64_uxtb(ARM64_X0, ARM64_X0));
    else if (result == C_VOID) PUT(arm64_movz(ARM64_X0, 0));
    PUT(ARM64_POP_FRAME);
    PUT(ARM64_RET);
    if (n % 8 != 0) PUT(ARM64_NOP);
    put_u32(code + load, arm64_ldr_literal(ARM64_X16, (int32_t)(n - load)));
    put_u64(code + n, (uint64_t)(uintptr_t)target);
#undef PUT
    return n + 8;
}

/* A func starts with the address of its captures in x9: each one goes into a slot, and is a variable from then on. */
static void emit_load_captures(Emitter *e, const FnDef *fn, int *slots) {
    for (size_t i = 0; i < fn->captures.count; i++) {
        slots[i] = alloc_slot(e);
        emit_word(e, arm64_load(8, ARM64_X16, ARM64_X9), "ldr x16, [x9]  ; %s", fn->captures.items[i]->as.var.name);
        store_slot(e, slots[i], ARM64_X16);
        if (i + 1 < fn->captures.count) emit_word(e, arm64_add_immediate(ARM64_X9, ARM64_X9, 8, false), "add x9, x9, #8");
    }
}

/* Inside a func, the copied outside variables are ordinary ones. */
static void bind_captures(Emitter *e, const FnDef *fn, const int *slots) {
    for (size_t i = 0; i < fn->captures.count; i++) bind_local_to_slot(e, fn->captures.items[i]->as.var.name, slots[i]);
}

/* Every call of a function goes through its trampoline, which only jumps to the newest code. Changing where it jumps changes the function for
 * every caller at once. Here it's two instructions and the address behind them. */
static void arm64_patch_trampoline(Runtime *rt, CodeCell *cell, const uint8_t *target) {
    if (cell->traced && target != cell->undefined_stub) target = cell->trace_stub;
    uint8_t stub[EDIT_TRAMPOLINE_SIZE];
    put_u32(stub, arm64_ldr_literal(ARM64_X16, 8));
    put_u32(stub + 4, arm64_br(ARM64_X16));
    put_u64(stub + 8, (uint64_t)(uintptr_t)target);
    arena_write_begin(rt, &rt->trampolines, cell->trampoline, EDIT_TRAMPOLINE_SIZE);
    memcpy(cell->trampoline_writable, stub, EDIT_TRAMPOLINE_SIZE);
    arena_write_end(rt, &rt->trampolines, cell->trampoline, EDIT_TRAMPOLINE_SIZE);
}

/* A function that is called before it exists lands here: the stub passes the
 * runtime, the function, and the caller's return address (still in x30, because the
 * trampoline jumped with br) to a C handler that reports "undefined function f/2,
 * called from ..." and stops the program. */
static bool arm64_install_undefined_stub(Runtime *rt, CodeCell *cell) {
    uint8_t stub[48];
    put_u32(stub + 0,  arm64_ldr_literal(ARM64_X0, 24));    /* ldr x0, runtime */
    put_u32(stub + 4,  arm64_ldr_literal(ARM64_X1, 28));    /* ldr x1, cell */
    put_u32(stub + 8,  arm64_mov(ARM64_X2, ARM64_LR));      /* mov x2, x30: the caller */
    put_u32(stub + 12, arm64_ldr_literal(ARM64_X16, 28));   /* ldr x16, handler */
    put_u32(stub + 16, ARM64_BLR_X16);                      /* blr x16 */
    put_u32(stub + 20, arm64_brk(0));                       /* brk #0 (never reached) */
    put_u64(stub + 24, (uint64_t)(uintptr_t)rt);
    put_u64(stub + 32, (uint64_t)(uintptr_t)cell);
    put_u64(stub + 40, (uint64_t)(uintptr_t)rt_builtin_undefined_function);

    const uint8_t *executable = NULL;
    uint8_t *writable = NULL;
    if (!arena_take(rt, &rt->code, sizeof(stub), &executable, &writable)) return false;
    arena_write_begin(rt, &rt->code, executable, sizeof(stub));
    memcpy(writable, stub, sizeof(stub));
    arena_write_end(rt, &rt->code, executable, sizeof(stub));
    cell->undefined_stub = executable;
    arm64_patch_trampoline(rt, cell, executable);
    return true;
}

/* rt_traced_call(the 6 values, the function): the values are where they were, and the 7th goes into x6. */
static bool arm64_install_trace_stub(Runtime *rt, CodeCell *cell) {
    uint8_t stub[48];
    put_u32(stub + 0,  ARM64_PUSH_FRAME);
    put_u32(stub + 4,  ARM64_SET_FRAME);
    put_u32(stub + 8,  arm64_ldr_literal(6, 24));             /* ldr x6, cell */
    put_u32(stub + 12, arm64_ldr_literal(ARM64_X16, 28));     /* ldr x16, rt_traced_call */
    put_u32(stub + 16, ARM64_BLR_X16);
    put_u32(stub + 20, ARM64_POP_FRAME);
    put_u32(stub + 24, ARM64_RET);
    put_u32(stub + 28, ARM64_NOP);
    put_u64(stub + 32, (uint64_t)(uintptr_t)cell);
    put_u64(stub + 40, (uint64_t)(uintptr_t)rt_traced_call);

    const uint8_t *executable = NULL;
    uint8_t *writable = NULL;
    if (!arena_take(rt, &rt->code, sizeof(stub), &executable, &writable)) return false;
    arena_write_begin(rt, &rt->code, executable, sizeof(stub));
    memcpy(writable, stub, sizeof(stub));
    arena_write_end(rt, &rt->code, executable, sizeof(stub));
    cell->trace_stub = executable;
    return true;
}

/* stp x29, x30, [sp, #-16]!; mov x29, sp; then two sub sp words for the frame size,
 * filled in once it's known. Returns the index of the first sub. */
static size_t emit_prologue(Emitter *e) {
    emit_word_tagged(e, ARM64_PUSH_FRAME, true, false, "stp x29, x30, [sp, #-16]!");
    emit_word_tagged(e, ARM64_SET_FRAME, true, false, "mov x29, sp");
    size_t index = emit_word_tagged(e, arm64_sub_immediate(ARM64_SP, ARM64_SP, 0, true), true, false, "sub sp, sp, #0, lsl #12");
    emit_word_tagged(e, arm64_sub_immediate(ARM64_SP, ARM64_SP, 0, false), true, false, "sub sp, sp, #0");
    return index;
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
    free(e->literals);
    free(e);
}

/* Compiles cell->ast into new machine code and points the trampoline at it.
 * The replaced code is handed back in *previous_out (the caller keeps or frees it). */
static bool arm64_compile_cell(Runtime *rt, CodeCell *cell, CodeVersion *previous_out, char *error, size_t error_size) {
    memset(previous_out, 0, sizeof(*previous_out));
    Emitter *e = new_emitter();
    e->rt = rt;
    e->cell = cell;
    e->error = error;
    e->error_size = error_size;

    const FnDef *function = cell->ast;
    e->file = function->file;
    e->path = function->path;
    e->function = function->name;
    if (function->clause_count > 0 && function->clauses[0].body) e->current_line = function->clauses[0].body->line;
    size_t frame_index = emit_prologue(e);
    int capture_slots[EDIT_MAX_LOCALS];
    if (function->captures.count > EDIT_MAX_LOCALS) emit_error(e, "too many local variables (max %d)", EDIT_MAX_LOCALS);
    else emit_load_captures(e, function, capture_slots);

    if (e->failed) {
    } else if (is_simple_single_clause(function)) {
        bind_captures(e, function, capture_slots);
        const FnClause *clause = &function->clauses[0];
        for (int i = 0; i < clause->param_count; i++) {
            int offset = get_or_alloc_local(e, clause->patterns[i]->as.var.name);
            store_slot(e, offset, ARG_REGS[i]);
        }
        emit_expr(e, clause->body, true);
        if (!e->failed && !block_ends_with_return(clause->body)) emit_epilogue(e);
    } else {
        /* Several clauses, or patterns: the arguments go into slots first. Then for each clause: compare, and if something doesn't fit jump to
         * the next clause. After the last one comes the error "no clause matched". */
        int param_slots[EDIT_MAX_PARAMS];
        for (int i = 0; i < function->param_count; i++) {
            param_slots[i] = alloc_slot(e);
            store_slot(e, param_slots[i], ARG_REGS[i]);
        }
        for (size_t c = 0; c < function->clause_count && !e->failed; c++) {
            const FnClause *clause = &function->clauses[c];
            e->local_count = e->waiting_count = e->waiting_base = 0;
            bind_captures(e, function, capture_slots);
            size_t fail_jumps[MAX_FAILS];
            size_t fail_count = 0;
            for (int i = 0; i < clause->param_count; i++) {
                emit_pattern_match(e, clause->patterns[i], param_slots[i], fail_jumps, &fail_count, MAX_FAILS);
            }
            emit_rests_and_guard(e, clause->guard, fail_jumps, &fail_count, MAX_FAILS);
            emit_expr(e, clause->body, true);
            if (!e->failed && !block_ends_with_return(clause->body)) emit_epilogue(e);
            for (size_t f = 0; f < fail_count; f++) aim_branch(e, fail_jumps[f], e->length);
        }
        if (!e->failed) {
            char who[EDIT_MAX_NAME + 80];
            fndef_describe(function, who, sizeof(who));
            int64_t name_address = rt_intern_string(rt, who);
            load_address(e, ARM64_X0, (uint64_t)(uintptr_t)rt, "runtime");
            load_address(e, ARM64_X1, (uint64_t)name_address, who);
            load_constant(e, ARM64_X2, (uint64_t)(function->clause_count ? function->clauses[0].body->line : 0), "line");
            call_address(e, (void *)(uintptr_t)rt_builtin_no_match_error, "rt_builtin_no_match_error");
            emit_epilogue(e);
        }
    }

    bool ok = false;
    const uint8_t *code = NULL;
    size_t code_length = 0;
    InsnInfo *insns = NULL;
    size_t insn_count = 0;
    if (!e->failed) ok = finalize_to_arena(rt, e, frame_index, &code, &code_length, &insns, &insn_count, error, error_size);
    free_emitter(e);
    if (!ok) return false;

    rt_set_cell_code(rt, cell, code, code_length, insns, insn_count, previous_out);
    return true;
}

/* The same for the code outside any function. It has no trampoline: it runs once, right after this. */
static bool arm64_compile_thunk(Runtime *rt, Expr *body, const uint8_t **code_out, size_t *length_out,
                           InsnInfo **insns_out, size_t *insn_count_out, char *error, size_t error_size) {
    Emitter *e = new_emitter();
    e->rt = rt;
    e->error = error;
    e->error_size = error_size;
    e->top_level = true;
    e->file = rt->source ? rt->source->shown : NULL;
    e->path = rt->source ? rt->source->full : NULL;
    size_t variables_before = rt->variable_count;

    size_t frame_index = emit_prologue(e);
    emit_expr(e, body, false);
    if (!e->failed && !block_ends_with_return(body)) emit_epilogue(e);

    bool ok = false;
    if (!e->failed) ok = finalize_to_arena(rt, e, frame_index, code_out, length_out, insns_out, insn_count_out, error, error_size);
    free_emitter(e);
    /* code that never runs must not leave new variables behind */
    if (!ok) rt_drop_variables_after(rt, variables_before);
    return ok;
}

const Backend BACKEND_ARM64 = {
    .machine = "ARM64",
    .compile_cell = arm64_compile_cell,
    .compile_thunk = arm64_compile_thunk,
    .write_stub = arm64_write_stub,
    .make_c_stub = arm64_make_c_stub,
    .patch_trampoline = arm64_patch_trampoline,
    .install_undefined_stub = arm64_install_undefined_stub,
    .install_trace_stub = arm64_install_trace_stub,
};
