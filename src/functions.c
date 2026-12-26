/* Functions as values: func x -> x * 2 end, and the functions of C libraries. */
#include "edit.h"
#include "builtins.h"
#include "colors.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

#define CALLER __builtin_return_address(0)

/* ---------- func and lambda ---------- */

/* A func is compiled once, where it's written. When it uses no variables from outside, its value is simply the address
 * of that code. When it does, every time the program comes past it makes a FuncValue: a copy of those variables, and
 * a stub, a few instructions that put the address of the copy in a register and jump to the code. The stub's address
 * is the value then, so C code can call it too. free(f) gives the stub and the copy back. */
struct FuncValue {
    uint8_t  *stub, *stub_writable;   /* NULL: the value is the code itself, which stays */
    CodeCell *cell;
    int64_t  *values;                 /* of cell->ast->captures */
};

#define STUBS_RESTING 64   /* a stub isn't used again right away, so calling a func after free gives an error for a while */

CodeCell *rt_compile_func(Runtime *rt, FnDef *fn, char *error, size_t error_size) {
    CodeCell *cell = calloc(1, sizeof(CodeCell));
    if (!cell) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    snprintf(cell->name, EDIT_MAX_NAME, "%s", fn->name);
    cell->arity = fn->param_count;
    cell->ast = fn;
    CodeVersion previous;
    if (!arena_take(rt, &rt->trampolines, EDIT_TRAMPOLINE_SIZE, &cell->trampoline, &cell->trampoline_writable)) {
        snprintf(error, error_size, "cannot map memory for a func");
    } else if (codegen_compile_cell(rt, cell, &previous, error, error_size)) {
        if (rt->func_count == rt->func_capacity) {
            rt->func_capacity = rt->func_capacity ? rt->func_capacity * 2 : 16;
            rt->funcs = realloc(rt->funcs, rt->func_capacity * sizeof(CodeCell *));
            if (!rt->funcs) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        }
        rt->funcs[rt->func_count++] = cell;
        if (fn->captures.count == 0) {
            FuncValue *value = calloc(1, sizeof(FuncValue));
            if (!value) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
            value->cell = cell;
            rt_hand_out(cell->trampoline, HANDED_FUNCTION, (size_t)(uintptr_t)value);
        }
        return cell;
    }
    fndef_free(fn);
    free(cell);
    return NULL;
}

/* The value of a func that uses variables from outside: these ones. */
int64_t rt_func_new(Runtime *rt, CodeCell *cell, const int64_t *values) {
    size_t count = cell->ast->captures.count;
    FuncValue *value = rt_take_memory(sizeof(FuncValue));
    *value = (FuncValue){ .cell = cell };
    value->values = rt_take_memory(count * sizeof(int64_t));
    memcpy(value->values, values, count * sizeof(int64_t));
    if (rt->resting_count > STUBS_RESTING) {
        value->stub = rt->resting[0];
        value->stub_writable = arena_writable(&rt->trampolines, value->stub);
        memmove(rt->resting, rt->resting + 1, --rt->resting_count * sizeof(uint8_t *));
    } else if (!arena_take(rt, &rt->trampolines, EDIT_FUNC_STUB_SIZE, &value->stub, &value->stub_writable)) {
        free(value->values);
        free(value);
        rt_error(rt, CALLER, "cannot map memory for a func");
        return 0;
    }
    codegen_write_stub(rt, value->stub, value->stub_writable, (uint64_t)(uintptr_t)value->values, cell->trampoline, false);
    return rt_hand_out(value->stub, HANDED_FUNCTION, (size_t)(uintptr_t)value);
}

static int64_t called_after_free(Runtime *rt) {
    rt_error(rt, CALLER, "this func was freed, so it can't be called anymore");
    return 0;
}

bool rt_func_release(Runtime *rt, FuncValue *value) {
    if (!value->stub) return false;
    codegen_write_stub(rt, value->stub, value->stub_writable, (uint64_t)(uintptr_t)rt, (const void *)(uintptr_t)called_after_free, true);
    if (rt->resting_count == rt->resting_capacity) {
        rt->resting_capacity = rt->resting_capacity ? rt->resting_capacity * 2 : STUBS_RESTING * 2;
        rt->resting = realloc(rt->resting, rt->resting_capacity * sizeof(uint8_t *));
        if (!rt->resting) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    }
    rt->resting[rt->resting_count++] = value->stub;
    free(value->values);
    free(value);
    return true;
}

void rt_func_forget(FuncValue *value) {
    free(value->values);
    free(value);
}

CodeCell *rt_func_cell(int64_t word) {
    const FuncValue *value = rt_func_value(word);
    return value ? value->cell : NULL;
}

/* "func x -> x + n end", and for each outside variable its value there. If it has several lines, not "whole" shows "func x -> ... end". */
void rt_show_func(int64_t word, bool whole, FILE *out, void (*show_captured)(const char *name, int64_t value, size_t index)) {
    const FuncValue *value = rt_func_value(word);
    char *source = syntax_fndef_to_string(NULL, value->cell->ast);
    size_t length = strlen(source);
    if (length > 0 && source[length - 1] == '\n') source[length - 1] = '\0';
    char *line_end = strchr(source, '\n');
    if (!whole && line_end) snprintf(line_end, (size_t)(source + length - line_end) + 1, " ... end");   /* the "end" and its line are longer */
    show_code(out, source);
    free(source);
    const ExprList *captures = &value->cell->ast->captures;
    for (size_t i = 0; show_captured && i < captures->count; i++) show_captured(captures->items[i]->as.var.name, value->values[i], i);
}

/* The code that "word" stands for: a func, :name, code_address(:name), or a C function. NULL after an error. */
void *rt_need_function(Runtime *rt, void *caller, const char *who, int64_t word, int arguments) {
    const CodeCell *cell = rt_func_cell(word);
    if (!cell && rt_is_text(word)) {
        const char *name = (const char *)(uintptr_t)word;
        cell = rt_find_cell(rt, name, arguments);
        if (cell && cell->ast) return cell->trampoline;
        cell = rt_find_cell_by_name(rt, name);
        if (!cell || !cell->ast) {
            char hint[200];
            if (is_builtin_name(name)) snprintf(hint, sizeof(hint), " (edit's own %s needs a func around it: func x -> %s(x) end)", name, name);
            else hint_for_function_name(rt, name, hint, sizeof(hint));
            rt_error(rt, caller, "%s: there's no function :%.100s of yours%s", who, name, hint);
            return NULL;
        }
    }
    if (!cell) cell = rt_cell_at(rt, (uintptr_t)word);
    if (cell) {
        if (cell->arity == arguments) return (void *)(uintptr_t)(rt_is_text(word) ? (int64_t)(uintptr_t)cell->trampoline : word);
        rt_error(rt, caller, "%s: the function has to take %d value%s, and this one takes %d", who, arguments, arguments == 1 ? "" : "s", cell->arity);
        return NULL;
    }
    Dl_info information;
    if (rt_kind_of(word) == HANDED_NONE && word > 4096 && dladdr((void *)(uintptr_t)word, &information) && information.dli_saddr) return (void *)(uintptr_t)word;
    rt_error(rt, caller, "%s: this isn't a function (func x -> x * 2 end makes one, and :name is one of yours)", who);
    return NULL;
}

/* ---------- C libraries ---------- */

static void **g_libraries = NULL;   /* the open ones, so that a wrong number gives an error and not a crash */
static size_t g_library_count = 0;

static size_t find_library(void *library) {
    size_t i = 0;
    while (i < g_library_count && g_libraries[i] != library) i++;
    return i;
}

static bool need_library(Runtime *rt, void *caller, const char *who, void *library) {
    if (find_library(library) < g_library_count) return true;
    rt_error(rt, caller, "%s: this isn't an open library (library_open(\"libm.so.6\") opens one)", who);
    return false;
}

/* library_open("libm.so.6"): the word that stands for it. "" is edit_lang itself, with the whole C library in it. */
int64_t rt_builtin_library_open(Runtime *rt, const char *path) {
    void *library = dlopen(path && *path ? path : NULL, RTLD_NOW | RTLD_LOCAL);
    if (!library) { rt_error(rt, CALLER, "library_open: %.360s", dlerror()); return 0; }
    void **next = realloc(g_libraries, (g_library_count + 1) * sizeof(void *));
    if (!next) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    g_libraries = next;
    g_libraries[g_library_count++] = library;
    return (int64_t)(uintptr_t)library;
}

/* library_function(library, "pow"): its address, for address.(...) */
int64_t rt_builtin_library_function(Runtime *rt, int64_t library, const char *name) {
    if (!need_library(rt, CALLER, "library_function", (void *)(uintptr_t)library)) return 0;
    if (!rt_is_text((int64_t)(uintptr_t)name)) { rt_error(rt, CALLER, "library_function: the name goes in as a text, like \"strlen\""); return 0; }
    dlerror();
    void *function = dlsym((void *)(uintptr_t)library, name);
    if (!function) rt_error(rt, CALLER, "library_function: there's no \"%.100s\" in this library", name);
    return (int64_t)(uintptr_t)function;
}

int64_t rt_builtin_library_close(Runtime *rt, int64_t library) {
    if (!need_library(rt, CALLER, "library_close", (void *)(uintptr_t)library)) return 0;
    g_libraries[find_library((void *)(uintptr_t)library)] = g_libraries[g_library_count - 1];
    g_library_count--;
    dlclose((void *)(uintptr_t)library);
    return 0;
}

/* A C function that gives an int leaves the top half of the word undefined: this makes it a number again. */
int64_t rt_builtin_signed_32(int64_t value) { return (int64_t)(int32_t)value; }

/* "strlen", or "the C code of libc.so.6": whose this address is. False if it's no library's. */
bool rt_describe_c_address(uintptr_t address, char *buffer, size_t size) {
    Dl_info information;
    if (!dladdr((void *)address, &information) || !information.dli_fname) return false;
    const char *slash = strrchr(information.dli_fname, '/');
    if (information.dli_sname) snprintf(buffer, size, "%.60s", information.dli_sname);
    else snprintf(buffer, size, "the C code of %.60s", slash ? slash + 1 : information.dli_fname);
    return true;
}
