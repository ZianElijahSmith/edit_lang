/* The builtin table, shared by every machine code backend.
 *
 * This file, builtins.h, is used by arm64.c, build.c, builtins.c, codegen.c, complete.c, functions.c, help.c, image.c, main.c,
 * own_code.h, prompt.c and runtime.c. */
#ifndef EDIT_BUILTINS_H
#define EDIT_BUILTINS_H

#include "edit.h"

/* The address of a function, whatever it takes. The builtins have many different types, and a table has one type for a whole column. C
 * allows a cast from any pointer to a function to any other, as long as nobody calls it through the wrong one, and nobody does: the code
 * generators only put the address into machine code. It isn't a void *, because standard C has that for data only. */
typedef void (*AnyFunction)(void);

typedef struct {
    const char *name;
    int         arity;     /* the same type as in CodeCell */
    bool        pass_rt;   /* the runtime goes in as a hidden first argument */
    AnyFunction function;
    const char *label;
} Builtin;

/* Loads and stores that compile to one instruction. size is in bytes. */
typedef struct { const char *name; bool is_load; int size; } MemoryAccess;

const Builtin      *find_builtin(const char *name);
const Builtin      *find_builtin_call(const char *name, size_t argument_count);   /* range(5) and range(0, 5) are two of them */
const Builtin      *find_builtin_label(const char *label);   /* by its name in C: "rt_builtin_print" */
const Builtin      *builtin_at(size_t index);                /* for going through all of them; NULL after the last one */
const MemoryAccess *find_memory_access(const char *name);
bool                is_patch_name(const char *name);       /* patch_hex, patch_byte, poke */
bool                is_memory_name(const char *name);      /* load_* / store_* */
bool                is_byte_swap_name(const char *name);   /* byte_swap, byte_swap_32, byte_swap_16 */
bool                is_builtin_name(const char *name);

/* ---------- Hints for error messages (help.c) ---------- */

/* "wanted" belongs to the caller. "name" is an array, so a copy: the candidate can be a variable that's gone before the hint is written. */
typedef struct { const char *wanted; char name[EDIT_MAX_NAME]; int distance; } Closest;

void closest_offer(Closest *closest, const char *candidate);   /* keeps the candidate that's the closest to "wanted" */
void describe_call(const CodeCell *cell, char *buffer, size_t size);
void describe_argument_count(const char *name, size_t got, char *buffer, size_t size);
void hint_for_variable(Runtime *rt, const char *name, bool top_level, char *buffer, size_t size);
void hint_for_call(Runtime *rt, const char *name, char *buffer, size_t size);
void hint_for_function_name(Runtime *rt, const char *name, char *buffer, size_t size);

/* Does a call of this name with this many arguments go to one of edit's own? */
bool is_builtin_call(const char *name, size_t argument_count);

#endif
