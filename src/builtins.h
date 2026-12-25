/* The builtin table, shared by every machine code backend. */
#ifndef EDIT_BUILTINS_H
#define EDIT_BUILTINS_H

#include "edit.h"

typedef void (*AnyFunction)(void);

typedef struct {
    const char *name;
    size_t      arity;
    bool        pass_rt;   /* the runtime goes in as a hidden first argument */
    AnyFunction function;
    const char *label;
} Builtin;

/* Loads and stores that compile to one instruction. size is in bytes. */
typedef struct { const char *name; bool is_load; int size; } MemoryAccess;

const Builtin      *find_builtin(const char *name);
const MemoryAccess *find_memory_access(const char *name);
bool                is_patch_name(const char *name);       /* patch_hex, patch_byte, poke */
bool                is_memory_name(const char *name);      /* load_* / store_* */
bool                is_byte_swap_name(const char *name);   /* byte_swap, byte_swap_32, byte_swap_16 */
bool                is_builtin_name(const char *name);

#endif
