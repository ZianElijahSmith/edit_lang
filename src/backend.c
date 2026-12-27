/* Which code generator makes the machine code? Both are in every edit_lang: codegen.c for x86-64 and arm64.c for ARM64.
 *
 * Normally it's the one for this computer, because the code has to run right away. With --build --target=ARM64 it's the one for the
 * other kind: then the code only goes into a file, and never runs here. rt->backend says which one it is.
 *
 * The rest of edit doesn't have to know about this. It calls codegen_compile_cell and so on, and those are the short functions below.
 *
 * This file, backend.c, is used by build.c, functions.c and runtime.c. What they use is declared in backend.h and edit.h. */
#include "backend.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* This edit_lang was compiled for one of the two, and the C compiler says which. */
const Backend *backend_here(void) {
#if defined(__aarch64__)
    return &BACKEND_ARM64;
#else
    return &BACKEND_X86_64;
#endif
}

/* The same processor has several names: Linux says aarch64 where Apple says arm64, and Debian says amd64 where Intel says x86-64. */
const Backend *backend_find(const char *name) {
    static const struct { const char *name; const Backend *backend; } NAMES[] = {
        { "ARM64",  &BACKEND_ARM64 },  { "aarch64", &BACKEND_ARM64 },
        { "x86-64", &BACKEND_X86_64 }, { "x86_64",  &BACKEND_X86_64 }, { "amd64", &BACKEND_X86_64 }, { "x64", &BACKEND_X86_64 },
    };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) if (strcasecmp(name, NAMES[i].name) == 0) return NAMES[i].backend;
    return NULL;
}

/* ---------- What the rest of edit calls ---------- */

bool codegen_compile_cell(Runtime *rt, CodeCell *cell, CodeVersion *previous_out, char *error, size_t error_size) {
    return rt->backend->compile_cell(rt, cell, previous_out, error, error_size);
}

bool codegen_compile_thunk(Runtime *rt, Expr *body, const uint8_t **code_out, size_t *length_out,
                           InsnInfo **insns_out, size_t *insn_count_out, char *error, size_t error_size) {
    return rt->backend->compile_thunk(rt, body, code_out, length_out, insns_out, insn_count_out, error, error_size);
}

void codegen_write_stub(Runtime *rt, const uint8_t *stub, uint8_t *writable, uint64_t word, const void *target, bool as_argument) {
    rt->backend->write_stub(rt, stub, writable, word, target, as_argument);
}

/* Only made while a program runs, so always for this computer. */
size_t codegen_make_c_stub(uint8_t *code, const CType *types, int count, CType result, const void *target) {
    return backend_here()->make_c_stub(code, types, count, result, target);
}

void codegen_patch_trampoline(Runtime *rt, CodeCell *cell, const uint8_t *target) { rt->backend->patch_trampoline(rt, cell, target); }
bool codegen_install_undefined_stub(Runtime *rt, CodeCell *cell) { return rt->backend->install_undefined_stub(rt, cell); }
bool codegen_install_trace_stub(Runtime *rt, CodeCell *cell) { return rt->backend->install_trace_stub(rt, cell); }

/* ---------- The same for every processor ---------- */

/* patch_hex and patch_bit: writes these bytes over the machine code of a function, and remembers what was there. arena_write_end tells the
 * processor that the code changed. */
bool codegen_patch_bytes(
    Runtime *rt,
    CodeCell *cell,
    size_t offset,
    const uint8_t *bytes,
    size_t count,
    const char *note,
    char *error,
    size_t error_size
) {
    if (!cell || !cell->code) {
        snprintf(error, error_size, "function has no machine code");
        return false;
    }
    if (offset + count > cell->code_length) {
        snprintf(error, error_size, "patch at byte %zu (+%zu) is outside %s/%d (%zu bytes)",
                 offset, count, cell->name, cell->arity, cell->code_length);
        return false;
    }

    /* Warnings, never refusals: edit lets you break things on purpose. */
    for (size_t i = 0; i < cell->insn_count; i++) {
        const InsnInfo *insn = &cell->insns[i];
        if (offset < insn->offset + insn->length && offset + count > insn->offset) {
            if (insn->is_prologue) {
                fprintf(stderr, "edit: warning: raw patch at +0x%zx changes the setup code of %s/%d (%s)\n",
                        offset, cell->name, cell->arity, insn->nasm);
            } else if (insn->is_epilogue) {
                fprintf(stderr, "edit: warning: raw patch at +0x%zx changes the exit code of %s/%d (%s)\n",
                        offset, cell->name, cell->arity, insn->nasm);
            }
        }
    }

    /* Before the first raw patch, keep the clean version so revert(:f) can go back. */
    if (!cell->raw_patched) {
        const uint8_t *backup = NULL;
        uint8_t *backup_writable = NULL;
        if (arena_take(rt, &rt->code, cell->code_length, &backup, &backup_writable)) {
            arena_write_begin(rt, &rt->code, backup, cell->code_length);
            memcpy(backup_writable, cell->code, cell->code_length);
            arena_write_end(rt, &rt->code, backup, cell->code_length);
            InsnInfo *insns_copy = NULL;
            if (cell->insn_count > 0) {
                insns_copy = malloc(cell->insn_count * sizeof(InsnInfo));
                if (!insns_copy) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
                memcpy(insns_copy, cell->insns, cell->insn_count * sizeof(InsnInfo));
            }
            rt_push_history(cell, (CodeVersion){
                .version = cell->version,
                .ast = fndef_clone(cell->ast),
                .code = backup,
                .code_length = cell->code_length,
                .insns = insns_copy,
                .insn_count = cell->insn_count
            });
        }
    }

    uint8_t *writable = arena_writable(&rt->code, cell->code);
    if (!writable) {
        snprintf(error, error_size, "cannot find the writable mapping of %s/%d", cell->name, cell->arity);
        return false;
    }
    arena_write_begin(rt, &rt->code, cell->code + offset, count);
    for (size_t i = 0; i < count; i++) {
        uint8_t old_byte = writable[offset + i];
        writable[offset + i] = bytes[i];

        if (cell->patch_count == cell->patch_capacity) {
            size_t next = cell->patch_capacity ? cell->patch_capacity * 2 : 8;
            cell->patches = realloc(cell->patches, next * sizeof(RawPatch));
            if (!cell->patches) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
            cell->patch_capacity = next;
        }
        RawPatch *raw_patch = &cell->patches[cell->patch_count++];
        raw_patch->offset = offset + i;
        raw_patch->old_byte = old_byte;
        raw_patch->new_byte = bytes[i];
        snprintf(raw_patch->note, sizeof(raw_patch->note), "%s", note ? note : "raw");
    }
    arena_write_end(rt, &rt->code, cell->code + offset, count);

    cell->raw_patched = true;
    cell->version++;
    return true;
}
