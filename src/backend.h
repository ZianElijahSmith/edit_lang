/* The two code generators, and which of them is used.
 *
 * This file, backend.h, is used by arm64.c, backend.c, build.c, codegen.c, image.c and runtime.c. */
#ifndef EDIT_BACKEND_H
#define EDIT_BACKEND_H

#include "edit.h"

/* What a code generator can do: a struct of pointers to functions. codegen.c fills in one for x86-64 and arm64.c one for ARM64. A third kind
 * of processor would be one more file like those two, and one more line in backend.c. What each function does is written next to
 * codegen_compile_cell and the others in edit.h.
 *
 * bool (*compile_cell)(...) is a pointer to a function: the ( ) around the * and the name are needed, because bool *compile_cell(...) would
 * be a function that gives a bool *. The compiler checks that codegen.c and arm64.c have functions with exactly these types. */
typedef struct Backend {
    const char *machine;     /* "x86-64": also the name for --target and the value of __machine__ */
    bool   (*compile_cell)(Runtime *rt, CodeCell *cell, CodeVersion *previous_out, char *error, size_t error_size);
    bool   (*compile_thunk)(Runtime *rt, Expr *body, const uint8_t **code_out, size_t *length_out,
                            InsnInfo **insns_out, size_t *insn_count_out, char *error, size_t error_size);
    void   (*write_stub)(Runtime *rt, const uint8_t *stub, uint8_t *writable, uint64_t word, const void *target, bool as_argument);
    size_t (*make_c_stub)(uint8_t *code, const CType *types, int count, CType result, const void *target);
    void   (*patch_trampoline)(Runtime *rt, CodeCell *cell, const uint8_t *target);
    bool   (*install_undefined_stub)(Runtime *rt, CodeCell *cell);
    bool   (*install_trace_stub)(Runtime *rt, CodeCell *cell);
} Backend;

extern const Backend BACKEND_X86_64, BACKEND_ARM64;

/* The address of one of those two, never a copy: "backend == &BACKEND_ARM64" can then tell which one it is */
const Backend *backend_here(void);                    /* the one for this computer */
const Backend *backend_find(const char *name);        /* by a name that people use: "ARM64", "aarch64", "amd64"; NULL if there's none */

#endif
