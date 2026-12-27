/* Functions as values: func x -> x * 2 end, and the functions of C libraries.
 *
 * This file, functions.c, is used by arm64.c, builtins.c, codegen.c, image.c, library.c, own_code.c, patterns.c, prompt.c and
 * runtime.c. What they use is declared in edit.h. */
#include "edit.h"
#include "builtins.h"
#include "colors.h"

#include <ctype.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

#define CALLER __builtin_return_address(0)

/* ---------- func and lambda ---------- */

/* A func is compiled once, where it's written. When it uses no variables from outside, its value is simply the address
 * of that code. When it does, every time the program comes past it makes a FuncValue: a copy of those variables, and
 * a stub, a few instructions that put the address of the copy in a register and jump to the code. The stub's address
 * is the value then, so C code can call it too. free(f) gives the stub and the copy back.
 *
 * The program never sees the address of a FuncValue, only that of the code. The table of what was handed out (runtime.c) leads from one to
 * the other: it keeps the address of the FuncValue in its "length", which a func doesn't need: (size_t)(uintptr_t)value. */
struct FuncValue {
    const uint8_t *stub;              /* where it runs, and where it can be written: the same memory at two addresses */
    uint8_t  *stub_writable;          /* NULL: the value is the code itself, which stays */
    CodeCell *cell;
    int64_t  *values;                 /* of cell->ast->captures */
};

#define STUBS_RESTING 64   /* a stub isn't used again right away, so calling a func after free gives an error for a while */

/* A func gets a cell like any other function, but in a list of its own: it has no name that anyone could look for. This makes the cell, still
 * without code. */
CodeCell *rt_new_func_cell(Runtime *rt, FnDef *fn, char *error, size_t error_size) {
    CodeCell *cell = calloc(1, sizeof(CodeCell));
    if (!cell) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    snprintf(cell->name, EDIT_MAX_NAME, "%s", fn->name);
    cell->arity = fn->param_count;
    cell->ast = fn;
    if (arena_take(rt, &rt->trampolines, EDIT_TRAMPOLINE_SIZE, &cell->trampoline, &cell->trampoline_writable)) return cell;
    snprintf(error, error_size, "cannot map memory for a func");
    free(cell);
    return NULL;
}

/* And when its code is there too, the cell goes on the list. */
void rt_func_cell_ready(Runtime *rt, CodeCell *cell) {
    if (rt->func_count == rt->func_capacity) {
        rt->func_capacity = rt->func_capacity ? rt->func_capacity * 2 : 16;
        rt->funcs = realloc(rt->funcs, rt->func_capacity * sizeof(CodeCell *));
        if (!rt->funcs) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    }
    rt->funcs[rt->func_count++] = cell;
    if (cell->ast->captures.count > 0) return;
    FuncValue *value = calloc(1, sizeof(FuncValue));
    if (!value) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    value->cell = cell;
    rt_hand_out((void *)(uintptr_t)cell->trampoline, HANDED_FUNCTION, (size_t)(uintptr_t)value);
}

/* Compiles a func. It takes fn, also when it fails. */
CodeCell *rt_compile_func(Runtime *rt, FnDef *fn, char *error, size_t error_size) {
    CodeCell *cell = rt_new_func_cell(rt, fn, error, error_size);
    CodeVersion previous;
    if (cell && codegen_compile_cell(rt, cell, &previous, error, error_size)) {
        rt_func_cell_ready(rt, cell);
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
    return rt_hand_out((void *)(uintptr_t)value->stub, HANDED_FUNCTION, (size_t)(uintptr_t)value);
}

/* The stub of a freed func leads here, so that calling it is an error with a line and not a crash. */
static int64_t called_after_free(Runtime *rt) {
    rt_error(rt, CALLER, "this func was freed, so it can't be called anymore");
    return 0;
}

/* free(f). The stub isn't used for a new func right away, but rests for a while: so a call by mistake finds the error above, and not some other
 * function. */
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

/* Frees the memory behind a func value, at the very end. */
void rt_func_forget(FuncValue *value) {
    free(value->values);
    free(value);
}

/* The function behind a func value, or NULL. */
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

static bool is_c_stub(int64_t word);

/* Someone gave :maximum, one of edit's own functions, where a func is needed. " (edit's own maximum needs a func around it: func a, b ->
 * maximum(a, b) end)", with as many values as the func will get. If the builtin can't take that many, it says how many it takes. */
static void hint_for_own_function(const char *name, int arguments, char *buffer, size_t size) {
    bool in_memory = is_memory_name(name) || is_byte_swap_name(name);   /* load_byte and the like are instructions, and not in the table */
    bool fits = in_memory ? arguments == (strncmp(name, "store", 5) == 0 ? 2 : 1) : find_builtin_call(name, (size_t)arguments) != NULL;
    if (!fits && !in_memory) {
        char takes[160];
        describe_argument_count(name, (size_t)arguments, takes, sizeof(takes));
        snprintf(buffer, size, " (it's one of edit's own, but %s)", takes);
        return;
    }
    if (!fits) { snprintf(buffer, size, " (%s is one of edit's own, and doesn't take %d value%s)", name, arguments, arguments == 1 ? "" : "s"); return; }
    static const char *const NAMES[] = { "a", "a, b", "a, b, c", "a, b, c, d", "a, b, c, d, e", "a, b, c, d, e, f" };
    const char *names = arguments == 0 ? "" : arguments == 1 ? "x" : NAMES[arguments - 1];
    snprintf(buffer, size, " (edit's own %s needs a func around it: func %s%s-> %s(%s) end)", name, names, *names ? " " : "", name, names);
}

/* The code that "word" stands for: a func, :name, code_address(:name), or a C function. NULL after an error. */
const void *rt_need_function(Runtime *rt, void *caller, const char *who, int64_t word, int arguments) {
    const CodeCell *cell = rt_func_cell(word);
    if (!cell && rt_is_text(word)) {
        const char *name = (const char *)(uintptr_t)word;
        cell = rt_find_cell(rt, name, arguments);
        if (cell && cell->ast) return cell->trampoline;
        cell = rt_find_cell_by_name(rt, name);
        if (!cell || !cell->ast) {
            char hint[260];
            if (is_builtin_name(name)) hint_for_own_function(name, arguments, hint, sizeof(hint));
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
    if (is_c_stub(word)) return (void *)(uintptr_t)word;
    Dl_info information;
    if (rt_kind_of(word) == HANDED_NONE && word > 4096 && dladdr((void *)(uintptr_t)word, &information) && information.dli_saddr) return (void *)(uintptr_t)word;
    rt_error(rt, caller, "%s: this isn't a function (func x -> x * 2 end makes one, and :name is one of yours)", who);
    return NULL;
}

/* ---------- C libraries ---------- */

/* A list of what dlopen gave. That's a void *, because what's there is the C library's own business: only dlsym and dlclose may look. */
static void **g_libraries = NULL;   /* the open ones, so that a wrong number gives an error and not a crash */
static size_t g_library_count = 0;

/* The place of an open library in the list. If it isn't there: the count. */
static size_t find_library(void *library) {
    size_t i = 0;
    while (i < g_library_count && g_libraries[i] != library) i++;
    return i;
}

/* An address that isn't an open library would crash inside dlsym. This makes an error of it. */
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

/* ---------- library_function(m, "double pow(double x, double y)") ---------- */

/* Edit puts every value in the ordinary registers, and C wants its decimals in others. A word doesn't say what it is, so
 * the line from the C manual has to. Every line that needs it gets a few instructions in between, one time.
 *
 * The types are an array and not a pointer: there are at most 6, and "CStub made = *stub" then copies them too. */
typedef struct { const void *target; CType types[EDIT_MAX_ARGS], result; int count; const uint8_t *stub; } CStub;
static CStub *g_stubs = NULL;
static size_t g_stub_count = 0;

/* Is this word a function that library_function gave? */
static bool is_c_stub(int64_t word) {
    for (size_t i = 0; i < g_stub_count; i++) if ((int64_t)(uintptr_t)g_stubs[i].stub == word) return true;
    return false;
}

static const struct { const char *name; CType type; } C_TYPES[] = {   /* the ones of one word */
    { "size_t", C_WORD }, { "ssize_t", C_WORD }, { "ptrdiff_t", C_WORD }, { "intptr_t", C_WORD }, { "uintptr_t", C_WORD },
    { "int64_t", C_WORD }, { "uint64_t", C_WORD }, { "time_t", C_WORD }, { "off_t", C_WORD }, { "clock_t", C_WORD },
    { "int32_t", C_INT }, { "uint32_t", C_UNSIGNED }, { "pid_t", C_INT }, { "uid_t", C_UNSIGNED }, { "gid_t", C_UNSIGNED },
    { "mode_t", C_UNSIGNED }, { "socklen_t", C_UNSIGNED }, { "int16_t", C_SHORT }, { "uint16_t", C_UNSIGNED_SHORT },
    { "int8_t", C_SIGNED_CHAR }, { "uint8_t", C_UNSIGNED_CHAR }, { "bool", C_UNSIGNED_CHAR }, { "_Bool", C_UNSIGNED_CHAR },
    { "void", C_VOID }, { "float", C_FLOAT },
};

/* The next name in "text", or NULL. Goes past it. */
static const char *next_word(const char **text, const char *end, size_t *length) {
    while (*text < end && !isalnum((unsigned char)**text) && **text != '_') (*text)++;
    const char *word = *text;
    while (*text < end && (isalnum((unsigned char)**text) || **text == '_')) (*text)++;
    *length = (size_t)(*text - word);
    return *length > 0 ? word : NULL;
}

/* "const char *text" or "unsigned int": the type of one parameter, or of what comes back. A name after the type is fine.
 * False when it's none that edit can pass; *unknown is the word then, or NULL if there's no type at all. */
static bool read_c_type(const char *text, const char *end, CType *type, const char **unknown, size_t *unknown_length) {
    static const char *const SAY_NOTHING[] = { "const", "volatile", "restrict", "__restrict", "register", "extern", "static", "inline" };
    size_t size = (size_t)(end - text), length;
    *unknown = NULL;
    *unknown_length = 0;
    if (memchr(text, '*', size) || memchr(text, '[', size) || memchr(text, '(', size)) { *type = C_WORD; return true; }   /* an address */
    /* One bit for each word, because a type can have several: "unsigned long int" is 1 + 4 + 32, in any order. They're in the order of
     * WORDS, so that 1 << i is the bit of WORDS[i]. */
    enum { UNSIGNED = 1, SIGNED = 2, LONG = 4, SHORT = 8, CHAR = 16, INT = 32, DOUBLE = 64, OTHER = 128 };
    static const char *const WORDS[] = { "unsigned", "signed", "long", "short", "char", "int", "double" };
    int found = 0;
    for (const char *word; (word = next_word(&text, end, &length)); ) {
#define IS(name) (strlen(name) == length && memcmp(word, name, length) == 0)
        size_t i = 0;
        while (i < sizeof(SAY_NOTHING) / sizeof(SAY_NOTHING[0]) && !IS(SAY_NOTHING[i])) i++;
        if (i < sizeof(SAY_NOTHING) / sizeof(SAY_NOTHING[0])) continue;
        i = 0;
        while (i < sizeof(WORDS) / sizeof(WORDS[0]) && !IS(WORDS[i])) i++;
        if (i < sizeof(WORDS) / sizeof(WORDS[0])) { found |= 1 << i; continue; }
        if (found) break;   /* the name */
        i = 0;
        while (i < sizeof(C_TYPES) / sizeof(C_TYPES[0]) && !IS(C_TYPES[i].name)) i++;
#undef IS
        if (i == sizeof(C_TYPES) / sizeof(C_TYPES[0])) { *unknown = word; *unknown_length = length; return false; }
        *type = C_TYPES[i].type;
        found = OTHER;
    }
    if (!found || (found & OTHER)) return found != 0;
    if ((found & DOUBLE) && (found & LONG)) { *unknown = "long double"; *unknown_length = strlen(*unknown); return false; }
    bool no_sign = (found & UNSIGNED) || ((found & CHAR) && !(found & SIGNED) && (char)-1 > 0);   /* a char has a sign on x86-64, and none on ARM64 */
    *type = found & DOUBLE ? C_DOUBLE : found & LONG ? C_WORD : found & SHORT ? (no_sign ? C_UNSIGNED_SHORT : C_SHORT) :
            found & CHAR ? (no_sign ? C_UNSIGNED_CHAR : C_SIGNED_CHAR) : no_sign ? C_UNSIGNED : C_INT;
    return true;
}

/* Where the parameter that starts at "text" ends: at its comma, or at the ) of the function. NULL if there's none. */
static const char *parameter_end(const char *text) {
    for (int inside = 0; *text; text++) {
        if (*text == '(') inside++;
        else if (*text == ')' && inside-- == 0) return text;
        else if (*text == ',' && inside == 0) return text;
    }
    return NULL;
}

/* Reads "double pow(double x, double y)" into "stub", and its name. An error stops the program. */
static bool read_c_line(Runtime *rt, void *caller, const char *line, CStub *stub, char *name, size_t name_size) {
    static const char like[] = "like \"double pow(double x, double y)\"";
    const char *open = strchr(line, '('), *name_end = open, *unknown;
    size_t length;
    while (name_end > line && isspace((unsigned char)name_end[-1])) name_end--;
    const char *start = name_end;
    while (start > line && (isalnum((unsigned char)start[-1]) || start[-1] == '_')) start--;
    if (start == name_end) { rt_error(rt, caller, "library_function: the line from C needs the name of the function before its (, %s", like); return false; }
    snprintf(name, name_size, "%.*s", (int)(name_end - start), start);
    bool known = read_c_type(line, start, &stub->result, &unknown, &length);
    const char *at = open + 1;
    if (known) for (;;) {
        const char *end = parameter_end(at);
        if (!end) { rt_error(rt, caller, "library_function: the line from C has no ) at its end, %s", like); return false; }
        while (at < end && isspace((unsigned char)*at)) at++;
        if (at == end && *end == ')' && stub->count == 0) break;   /* f() */
        if (strncmp(at, "...", 3) == 0) {
            rt_error(rt, caller, "library_function: write what you give it, and not ...: \"int printf(const char *format, double x)\"");
            return false;
        }
        CType type = C_WORD;
        known = read_c_type(at, end, &type, &unknown, &length);
        if (!known) break;
        if (type == C_VOID) {
            if (stub->count == 0 && *end == ')') break;   /* f(void) */
            unknown = "void"; length = 4; known = false;
            break;
        }
        if (stub->count >= EDIT_MAX_ARGS) { rt_error(rt, caller, "library_function: %s takes more than %d values, and that's the most edit can give", name, EDIT_MAX_ARGS); return false; }
        stub->types[stub->count++] = type == C_DOUBLE || type == C_FLOAT ? type : C_WORD;
        if (*end == ')') break;
        at = end + 1;
    }
    if (known) return true;
    if (unknown) rt_error(rt, caller, "library_function: edit can't pass the C type \"%.*s\" (it can: int, long, char, double, float, ..., and every pointer)", (int)length, unknown);
    else rt_error(rt, caller, "library_function: the line from C needs a type before every name, %s", like);
    return false;
}

/* The code that calls "stub->target" with its values where C wants them, or the function itself when they are there already */
static int64_t c_stub(Runtime *rt, void *caller, const CStub *stub) {
    bool needed = stub->result != C_WORD;
    for (int i = 0; i < stub->count; i++) if (stub->types[i] != C_WORD) needed = true;
    if (!needed) return (int64_t)(uintptr_t)stub->target;
    for (size_t i = 0; i < g_stub_count; i++) {
        const CStub *old = &g_stubs[i];
        if (old->target == stub->target && old->result == stub->result && old->count == stub->count &&
            memcmp(old->types, stub->types, (size_t)stub->count * sizeof(CType)) == 0) return (int64_t)(uintptr_t)old->stub;
    }
    CStub made = *stub;
    /* Made in an array first: how long it gets is only known afterwards, and the arena has to know it before */
    uint8_t code[EDIT_C_STUB_SIZE], *writable;
    size_t length = codegen_make_c_stub(code, stub->types, stub->count, stub->result, stub->target);
    CStub *next = realloc(g_stubs, (g_stub_count + 1) * sizeof(CStub));
    if (!next) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    g_stubs = next;
    if (!arena_take(rt, &rt->trampolines, length, &made.stub, &writable)) { rt_error(rt, caller, "cannot map memory for a C function"); return 0; }
    arena_write_begin(rt, &rt->trampolines, made.stub, length);
    memcpy(writable, code, length);
    arena_write_end(rt, &rt->trampolines, made.stub, length);
    g_stubs[g_stub_count++] = made;
    return (int64_t)(uintptr_t)made.stub;
}

/* library_function(library, "strlen"): its address, for address.(...). With the whole line from C it can also take and give decimals. */
int64_t rt_builtin_library_function(Runtime *rt, int64_t library, const char *name) {
    if (!need_library(rt, CALLER, "library_function", (void *)(uintptr_t)library)) return 0;
    if (!rt_is_text((int64_t)(uintptr_t)name)) { rt_error(rt, CALLER, "library_function: the name goes in as a text, like \"strlen\""); return 0; }
    CStub stub = { .result = C_WORD };
    char only_name[256];
    bool line = strchr(name, '(') != NULL;
    if (line) {
        if (!read_c_line(rt, CALLER, name, &stub, only_name, sizeof(only_name))) return 0;
        name = only_name;
    }
    dlerror();
    void *function = dlsym((void *)(uintptr_t)library, name);
    if (!function) rt_error(rt, CALLER, "library_function: there's no \"%.100s\" in this library", name);
    stub.target = function;
    return line ? c_stub(rt, CALLER, &stub) : (int64_t)(uintptr_t)function;
}

/* library_close(m). The last one in the list takes its place. */
int64_t rt_builtin_library_close(Runtime *rt, int64_t library) {
    if (!need_library(rt, CALLER, "library_close", (void *)(uintptr_t)library)) return 0;
    g_libraries[find_library((void *)(uintptr_t)library)] = g_libraries[g_library_count - 1];
    g_library_count--;
    dlclose((void *)(uintptr_t)library);
    return 0;
}

/* A C function that gives an int leaves the top half of the word undefined: this makes it a number again. (int32_t) keeps
 * the lowest 32 bits, and going back to int64_t copies their sign into the upper half: 0xffffffff becomes -1. */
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
