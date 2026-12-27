/* The machine code of a whole program, in a form that can lie in a file. The first half makes it, for edit_lang --build. The second half
 * runs it, in the program that --build made.
 *
 * Why this is more than copying the bytes: machine code is full of addresses. "print(x)" has the address of the C function
 * rt_builtin_print in it, "hello" the address of a text, and f(1) that of f's trampoline. They're only right in this run of edit. In the next
 * one, Linux puts everything somewhere else. So --build writes a 0 there, and a note beside it: "here goes the address of rt_builtin_print".
 * When the program starts, it copies the code into its memory, goes through the notes, and fills in the addresses of that day. The dynamic
 * linker does the same for programs in C, and calls the notes relocations. Here they're links.
 *
 * An image has two parts:
 *
 *   code     the machine code of every function, one after the other, and that of the lines outside the functions
 *   tables   everything else, as one long row of numbers and texts:
 *              the texts, and the names of the C functions, the variables and the @names that the code uses
 *              patterns, and the new bodies of "alter": edit needs the tree of those while the program runs
 *              for each piece of code: whose it is, its lines (for error messages), and its links
 *              for each file: which functions it defines, in which order, and which code runs then
 *
 * The source isn't in there. What stays of a function is what error messages show: its name, its parameters, its lines. Only a program that
 * uses source, rename, revert or the like brings the trees of its functions along, because it asks for them.
 *
 * Both halves go through the tables with the same functions, pass_number, pass_text, pass_expr and so on. "Pass" is writing or reading, and
 * the Stream knows which. That way the two can't disagree about what comes after what.
 *
 * This file, image.c, is used by arm64.c, build.c, codegen.c, library.c, packages.c and runtime.c. What they use is declared in
 * image.h. */
#include "image.h"
#include "backend.h"
#include "builtins.h"
#include "arm64.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

/* realloc that never gives NULL. */
static void *more(void *memory, size_t size) {
    void *grown = realloc(memory, size ? size : 1);
    if (!grown) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    return grown;
}

/* ---------- Which C functions the code calls ---------- */

/* The builtins have a table of their own (builtins.c). These are the other C functions that codegen.c and arm64.c call. One that isn't here
 * makes --build stop with an error that says so.
 * They take different values, so each has another type. A table can only hold one type: AnyFunction (builtins.h). It isn't void *, because
 * in C that's only for the addresses of data. Nothing is called through this table. Only the addresses are compared, and written into
 * machine code. */
#define HELPER(function) { #function, (AnyFunction)function }
static const struct { const char *name; AnyFunction function; } HELPERS[] = {
    HELPER(rt_text_start), HELPER(rt_text_add), HELPER(rt_text_end), HELPER(rt_text_fits),
    HELPER(rt_bytes_start), HELPER(rt_bytes_add), HELPER(rt_bytes_end), HELPER(rt_bytes_match),
    HELPER(rt_list_new), HELPER(rt_list_match), HELPER(rt_list_rests), HELPER(rt_list_drop_rests), HELPER(rt_map_new),
    HELPER(rt_range_count), HELPER(rt_for_item), HELPER(rt_for_pair),
    HELPER(rt_try_begin), HELPER(rt_try_end), HELPER(rt_try_caught), { "setjmp", (AnyFunction)_setjmp },
    HELPER(rt_func_new), HELPER(rt_assert_failed), HELPER(rt_set_debug_length),
    HELPER(rt_current_folder), HELPER(rt_builtins_text), HELPER(rt_debug_text),
    HELPER(rt_builtin_alter_apply), HELPER(rt_builtin_no_match_error), HELPER(rt_builtin_patch_byte),
    HELPER(arm64_set_attribute), HELPER(arm64_patch_word),
};
#define HELPER_COUNT (sizeof(HELPERS) / sizeof(HELPERS[0]))

/* The name of the C function at this address, or NULL. */
static const char *c_function_name(uint64_t address) {
    for (size_t i = 0; i < HELPER_COUNT; i++) if ((uint64_t)(uintptr_t)HELPERS[i].function == address) return HELPERS[i].name;
    const Builtin *builtin;
    for (size_t i = 0; (builtin = builtin_at(i)); i++) if ((uint64_t)(uintptr_t)builtin->function == address) return builtin->label;
    return NULL;
}

/* And back: the address that this C function has in this program, or 0. */
static uint64_t c_function_address(const char *name) {
    for (size_t i = 0; i < HELPER_COUNT; i++) if (strcmp(HELPERS[i].name, name) == 0) return (uint64_t)(uintptr_t)HELPERS[i].function;
    const Builtin *builtin = find_builtin_label(name);
    return builtin ? (uint64_t)(uintptr_t)builtin->function : 0;
}

/* ---------- Numbers, texts and trees in a row of bytes ---------- */

typedef struct { uint8_t *bytes; size_t length, capacity; } Bytes;

/* Writing needs the address of the Bytes and not that of a byte: when it grows, realloc can put the bytes somewhere else. Reading needs
 * only two addresses, and that makes a Stream easy to copy: the copy reads on from the same place, and the first one stays where it was. */
typedef struct {
    Bytes         *to;         /* writing: this grows. Reading: NULL */
    const uint8_t *at, *end;   /* reading: the next byte, and where they stop */
    bool           bad;        /* reading: they stopped too early, or make no sense. What was read is 0 or "" then */
    struct ImageWriter *writer;
} Stream;

static void add_bytes(Bytes *to, const void *bytes, size_t count) {
    if (to->length + count > to->capacity) {
        to->capacity = (to->length + count) * 2 + 64;
        to->bytes = more(to->bytes, to->capacity);
    }
    if (count) memcpy(to->bytes + to->length, bytes, count);
    to->length += count;
}

/* A number takes as few bytes as it needs: 7 bits in each, and the highest bit says that another byte follows. Most numbers here are small.
 *
 * Why uint64_t * and not uint64_t: reading has to put the number somewhere. Writing only looks at it, and could do without the address, but
 * both go through the same function. That's so for every pass_ function below, and why none of them can say const. */
static void pass_number(Stream *s, uint64_t *number) {
    if (s->to) {
        uint64_t left = *number;
        do {
            uint8_t byte = (uint8_t)((left & 0x7f) | (left > 0x7f ? 0x80 : 0));
            add_bytes(s->to, &byte, 1);
            left >>= 7;
        } while (left);
        return;
    }
    *number = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        if (s->at >= s->end) break;
        uint8_t byte = *s->at++;
        /* C calculates with a uint8_t as an int, which has 32 bits. shift goes up to 63, so the byte has to be 64 bits wide first */
        *number |= (uint64_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) return;
    }
    s->bad = true;
    *number = 0;
}

/* Numbers that can be below 0. -1 would need ten bytes, so the sign goes into the lowest bit: 0, -1, 1, -2, 2 become 0, 1, 2, 3, 4.
 * The shifts are done as uint64_t, because C doesn't define << for a number below 0. */
static void pass_signed(Stream *s, int64_t *number) {
    uint64_t folded = s->to ? (uint64_t)*number << 1 ^ (*number < 0 ? ~0ull : 0) : 0;
    pass_number(s, &folded);
    *number = (int64_t)(folded >> 1 ^ (folded & 1 ? ~0ull : 0));
}

/* While reading, the place that gets the number may hold anything so far. So its old value is only looked at while writing.
 * Each goes through a variable of 64 bits ("wide"): the address of an int can't be used as that of an int64_t, or 8 bytes would be written
 * where there's room for 4. */
static void pass_int(Stream *s, int *number) { int64_t wide = s->to ? *number : 0; pass_signed(s, &wide); *number = (int)wide; }
static void pass_size(Stream *s, size_t *number) { uint64_t wide = s->to ? *number : 0; pass_number(s, &wide); *number = (size_t)wide; }
static void pass_flag(Stream *s, bool *flag) { uint64_t wide = s->to ? *flag : 0; pass_number(s, &wide); *flag = wide != 0; }

/* An operator, which the caller keeps as an int for the moment: an enum is as wide as the compiler likes. */
static void pass_operator(Stream *s, int *op) {
    pass_int(s, op);
    if (*op < OP_NONE || *op > OP_REST) { s->bad = true; *op = OP_NONE; }   /* the file is damaged */
}

/* How many of something come next. Each of them has at least one byte, so a count that's more than the bytes that are left is wrong. */
static void pass_count(Stream *s, size_t *count) {
    pass_size(s, count);
    if (!s->to && *count > (size_t)(s->end - s->at)) { s->bad = true; *count = 0; }
}

/* A text, or NULL. When it's read it's new memory, for whoever reads it. */
static void pass_text(Stream *s, char **text) {
    size_t length = s->to && *text ? strlen(*text) + 1 : 0;   /* 0: NULL, 1: "" */
    pass_size(s, &length);
    if (s->to) { if (length) add_bytes(s->to, *text, length - 1); return; }
    *text = NULL;
    if (!length || s->bad) return;
    if (length - 1 > (size_t)(s->end - s->at)) { s->bad = true; return; }
    *text = copy_string_part((const char *)s->at, length - 1);
    s->at += length - 1;
}

/* A text that every tree node of that kind has. Not NULL, even if the bytes are bad. */
static void pass_name(Stream *s, char **text) {
    pass_text(s, text);
    if (!*text) { s->bad = true; *text = copy_string(""); }
}

static void pass_expr(Stream *s, Expr **place);

static void pass_list(Stream *s, ExprList *list) {
    size_t count = list->count;
    pass_count(s, &count);
    for (size_t i = 0; i < count; i++) {
        Expr *item = s->to ? list->items[i] : NULL;
        pass_expr(s, &item);
        if (!s->to) expr_list_push(list, item);
    }
}

/* One node of a tree, with everything below it. A new kind of node (ExprKind in edit.h) needs a line here, as in expr_clone in ast.c. */
static void pass_expr(Stream *s, Expr **place) {
    size_t kind = s->to && *place ? (size_t)(*place)->kind + 1 : 0;   /* 0: there's no node */
    pass_size(s, &kind);
    if (!s->to) *place = NULL;
    if (kind > EXPR_BAKE + 1) s->bad = true;
    if (kind == 0 || s->bad) return;
    if (!s->to) *place = expr_new((ExprKind)(kind - 1), 0);
    Expr *e = *place;
    pass_int(s, &e->line);
    /* an enum is as wide as the compiler likes, so pass_int can't get the address of one: its value goes through this int */
    int op;
    size_t count;
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: pass_signed(s, &e->as.int_value); break;
        case EXPR_ATOM: case EXPR_STRING: case EXPR_ATTR: pass_name(s, &e->as.string_value); break;
        case EXPR_VAR: pass_name(s, &e->as.var.name); pass_flag(s, &e->as.var.is_alterable); break;
        case EXPR_UNARY:
            op = (int)e->as.unary.op; pass_operator(s, &op); e->as.unary.op = (OpKind)op;
            pass_expr(s, &e->as.unary.operand);
            break;
        case EXPR_BINARY:
            op = (int)e->as.binary.op; pass_operator(s, &op); e->as.binary.op = (OpKind)op;
            pass_expr(s, &e->as.binary.left);
            pass_expr(s, &e->as.binary.right);
            break;
        case EXPR_CALL: pass_name(s, &e->as.call.callee); pass_list(s, &e->as.call.args); break;
        case EXPR_CALL_ADDRESS: pass_expr(s, &e->as.call_address.target); pass_list(s, &e->as.call_address.args); break;
        case EXPR_BYTES:
            count = e->as.bytes.items.count;
            pass_count(s, &count);
            for (size_t i = 0; i < count; i++) {
                Expr *item = s->to ? e->as.bytes.items.items[i] : NULL, *size = s->to ? e->as.bytes.sizes[i] : NULL;
                size_t format = s->to ? e->as.bytes.formats[i] : 0;
                pass_expr(s, &item);
                pass_size(s, &format);
                pass_expr(s, &size);
                if (!s->to) expr_bytes_push(e, item, (uint16_t)format, size);
            }
            break;
        case EXPR_LIST: case EXPR_MAP: case EXPR_JOIN: pass_list(s, &e->as.collection.items); break;
        case EXPR_MATCH: pass_expr(s, &e->as.match.pattern); pass_expr(s, &e->as.match.value); break;
        case EXPR_TRY: pass_expr(s, &e->as.try_expr.body); pass_text(s, &e->as.try_expr.name); pass_expr(s, &e->as.try_expr.rescue); break;
        case EXPR_RETURN: pass_expr(s, &e->as.return_expr.value); break;
        case EXPR_BREAK: case EXPR_CONTINUE: break;
        case EXPR_IF: pass_expr(s, &e->as.if_expr.cond); pass_expr(s, &e->as.if_expr.then_branch); pass_expr(s, &e->as.if_expr.else_branch); break;
        case EXPR_COND:
            pass_count(s, &e->as.cond_expr.count);
            if (!s->to) { e->as.cond_expr.clauses = more(NULL, e->as.cond_expr.count * sizeof(CondClause)); }
            for (size_t i = 0; i < e->as.cond_expr.count; i++) {
                pass_expr(s, &e->as.cond_expr.clauses[i].test);
                pass_expr(s, &e->as.cond_expr.clauses[i].body);
            }
            break;
        case EXPR_CASE:
            pass_expr(s, &e->as.case_expr.subject);
            pass_count(s, &e->as.case_expr.count);
            if (!s->to) { e->as.case_expr.clauses = more(NULL, e->as.case_expr.count * sizeof(CaseClause)); }
            for (size_t i = 0; i < e->as.case_expr.count; i++) {
                pass_expr(s, &e->as.case_expr.clauses[i].pattern);
                pass_expr(s, &e->as.case_expr.clauses[i].guard);
                pass_expr(s, &e->as.case_expr.clauses[i].body);
            }
            break;
        case EXPR_WHILE: pass_expr(s, &e->as.while_expr.cond); pass_expr(s, &e->as.while_expr.body); break;
        case EXPR_FOR:
            pass_name(s, &e->as.for_expr.name);
            pass_text(s, &e->as.for_expr.value_name);
            pass_expr(s, &e->as.for_expr.list);
            pass_expr(s, &e->as.for_expr.body);
            break;
        case EXPR_ONCE: pass_expr(s, &e->as.once_expr.body); break;
        case EXPR_ATTR_SET: pass_name(s, &e->as.attr_set.name); pass_expr(s, &e->as.attr_set.value); break;
        case EXPR_ASSIGN: pass_name(s, &e->as.assign.name); pass_flag(s, &e->as.assign.is_alterable); pass_expr(s, &e->as.assign.value); break;
        case EXPR_BLOCK: pass_list(s, &e->as.block.stmts); break;
        case EXPR_ALTER: case EXPR_CLAUSE_PREPEND: case EXPR_FUNC:
            pass_name(s, &e->as.alter_expr.target_name);
            pass_int(s, &e->as.alter_expr.param_count);
            if (e->as.alter_expr.param_count < 0 || e->as.alter_expr.param_count > EDIT_MAX_PARAMS) { s->bad = true; e->as.alter_expr.param_count = 0; }
            for (int i = 0; i < e->as.alter_expr.param_count; i++) pass_expr(s, &e->as.alter_expr.patterns[i]);
            pass_expr(s, &e->as.alter_expr.guard);
            pass_expr(s, &e->as.alter_expr.body);
            break;
        case EXPR_BAKE: pass_expr(s, &e->as.bake_expr.inner); break;
    }
}

/* A text from the table of texts (or NULL), by its number.
 * const char ** here and char ** in pass_text: this text stays in the table, and that one is new memory for the reader. */
static void pass_known_text(Stream *s, const char **text);

/* A function: its name, its parameters, and only with its source also what it does. */
static void pass_function(Stream *s, FnDef *fn, bool source) {
    pass_flag(s, &source);
    pass_name(s, &fn->name);
    pass_known_text(s, &fn->file);
    pass_known_text(s, &fn->path);
    pass_flag(s, &fn->is_cell);
    pass_flag(s, &fn->is_func);
    pass_int(s, &fn->param_count);
    if (fn->param_count < 0 || fn->param_count > EDIT_MAX_PARAMS) { s->bad = true; fn->param_count = 0; }
    pass_list(s, &fn->captures);
    pass_count(s, &fn->clause_count);
    if (!s->to) {
        fn->clauses = more(NULL, fn->clause_count * sizeof(FnClause));
        memset(fn->clauses, 0, fn->clause_count * sizeof(FnClause));
        fn->clause_capacity = fn->clause_count;
        fn->source_missing = !source;
    }
    for (size_t i = 0; i < fn->clause_count; i++) {
        FnClause *clause = &fn->clauses[i];
        pass_int(s, &clause->param_count);
        if (clause->param_count < 0 || clause->param_count > EDIT_MAX_PARAMS) { s->bad = true; clause->param_count = 0; }
        for (int k = 0; k < clause->param_count; k++) pass_expr(s, &clause->patterns[k]);
        if (!source) continue;
        pass_expr(s, &clause->guard);
        pass_expr(s, &clause->body);
    }
}

/* ---------- Making an image ---------- */

/* What a link leads to, and "number" says which one of them. The order is part of the image. */
typedef enum {
    TO_RUNTIME, TO_DEBUG_LENGTH,             /* there's one of each */
    TO_C_FUNCTION, TO_TEXT, TO_VARIABLE,     /* number: in the table of these */
    TO_ATTRIBUTE, TO_ATTRIBUTE_TABLE,        /* the value of an @name; the list of the places that hold it */
    TO_FUNCTION,                             /* the trampoline of a function with a name; number: in the table of cells */
    TO_FUNC, TO_FUNC_CELL,                   /* a func: its trampoline, or its CodeCell; number: which piece of code */
    TO_BYTES_PATTERN, TO_LIST_PATTERN,
    TO_CODE, TO_WRITABLE                     /* an address in this piece itself; number: how far from its start */
} Goal;

typedef struct { size_t offset; Goal goal; size_t number; uint64_t shown; } WrittenLink;   /* shown: the address in the listing, or 0 */

typedef struct {
    const CodeCell *cell;            /* NULL: top-level code */
    size_t          cell_number;     /* a function with a name: in the table of cells */
    size_t          offset, length, pool_start;
    Bytes           whole, bare;     /* the function with its source, and without */
    InsnInfo       *insns;
    size_t          insn_count;
    WrittenLink    *links;
    size_t          link_count;
} WrittenCode;

typedef struct {
    const char *name;
    char       *module_main;         /* our own copy, or NULL */
    size_t     *defined;             /* the pieces of code of its functions, in their order */
    size_t      defined_count;
    size_t      top;                 /* the piece with its top-level code, + 1; 0: there's none */
} WrittenFile;

/* A list of addresses. void, because the same list does for texts, cells, variables and trees. const, because most of them belong to the
 * runtime. Only the patterns are copies of our own, and free_writer takes the const away to free them. */
typedef struct { const void **items; size_t count; } PointerList;

struct ImageWriter {
    PointerList  texts, c_functions, variables, attributes, cells, patterns;
    WrittenCode *codes;
    size_t       code_count;
    WrittenFile *files;
    size_t       file_count, file;   /* file: the one that's compiled now */
    Bytes        code;
    char         error[300];         /* the first thing that went wrong, or "" */
};

/* The number of a pointer in a list. If it isn't in there yet, it's added. */
static size_t number_of(PointerList *list, const void *item) {
    for (size_t i = list->count; i > 0; i--) if (list->items[i - 1] == item) return i - 1;
    list->items = more(list->items, (list->count + 1) * sizeof(void *));
    list->items[list->count] = item;
    return list->count++;
}

void image_start(Runtime *rt) {
    rt->image = more(NULL, sizeof(ImageWriter));
    memset(rt->image, 0, sizeof(ImageWriter));
}

void image_start_file(Runtime *rt, size_t number, const char *name) {
    ImageWriter *w = rt->image;
    if (number >= w->file_count) {
        w->files = more(w->files, (number + 1) * sizeof(WrittenFile));
        memset(w->files + w->file_count, 0, (number + 1 - w->file_count) * sizeof(WrittenFile));
        w->file_count = number + 1;
    }
    w->files[number].name = name;
    w->file = number;
}

void image_set_main(Runtime *rt, const char *module_main) {
    rt->image->files[rt->image->file].module_main = copy_string(module_main);
}

/* Some texts are only known when the program starts: in which folder it is, or what this computer calls its list of PCI devices. Until then,
 * a text that begins like this stands in for them. No program has such a text by accident. */
#define FILE_TEXT    "\x01" "edit file\x01"
#define SPECIAL_TEXT "\x01" "edit special\x01"

const char *image_file_path(Runtime *rt, const char *name) {
    char *text = more(NULL, sizeof(FILE_TEXT) + strlen(name));
    strcpy(text, FILE_TEXT);
    strcat(text, name);
    const char *kept = (const char *)(uintptr_t)rt_intern_string(rt, text);
    free(text);
    return kept;
}

int64_t image_special_text(Runtime *rt, const char *name) {
    char text[sizeof(SPECIAL_TEXT) + EDIT_MAX_NAME];
    snprintf(text, sizeof(text), SPECIAL_TEXT "%s", name);
    return rt_intern_string(rt, text);
}

void image_add_pattern(Runtime *rt, const Expr *pattern) {
    PointerList *list = &rt->image->patterns;
    list->items = more(list->items, (list->count + 1) * sizeof(void *));
    list->items[list->count++] = expr_clone(pattern);
}

/* What's at this address? The code generators only say that it is an address. Everything that it can be is in one of these lists. */
static bool find_goal(Runtime *rt, uint64_t address, Goal *goal, size_t *number) {
    ImageWriter *w = rt->image;
#define FOUND(what, which) do { *goal = (what); *number = (which); return true; } while (0)
#define IS(pointer) (address == (uint64_t)(uintptr_t)(pointer))
    if (IS(rt)) FOUND(TO_RUNTIME, 0);
    if (IS(&rt->debug_length)) FOUND(TO_DEBUG_LENGTH, 0);
    if (rt_kind_of((int64_t)address) == HANDED_LITERAL) FOUND(TO_TEXT, number_of(&w->texts, (const void *)(uintptr_t)address));
    const char *name = c_function_name(address);
    if (name) FOUND(TO_C_FUNCTION, number_of(&w->c_functions, name));
    for (size_t i = 0; i < rt->cell_count; i++) if (IS(rt->cells[i]->trampoline)) FOUND(TO_FUNCTION, number_of(&w->cells, rt->cells[i]));
    for (size_t i = w->code_count; i > 0; i--) {
        const CodeCell *cell = w->codes[i - 1].cell;
        if (!cell || !cell->ast->is_func) continue;
        if (IS(cell->trampoline)) FOUND(TO_FUNC, i - 1);
        if (IS(cell)) FOUND(TO_FUNC_CELL, i - 1);
    }
    for (size_t i = 0; i < rt->variable_count; i++) if (IS(&rt->variables[i]->value)) FOUND(TO_VARIABLE, number_of(&w->variables, rt->variables[i]));
    for (size_t i = 0; i < rt->attr_count; i++) if (IS(&rt->attrs[i]->table)) FOUND(TO_ATTRIBUTE_TABLE, number_of(&w->attributes, rt->attrs[i]));
    for (size_t i = 0; i < rt->pattern_count; i++) if (IS(rt->patterns[i])) FOUND(TO_BYTES_PATTERN, i);
    for (size_t i = 0; i < rt->list_pattern_count; i++) if (IS(rt->list_patterns[i])) FOUND(TO_LIST_PATTERN, i);
#undef IS
#undef FOUND
    return false;
}

/* The instruction that byte "offset" belongs to; NULL if there's none. */
static const InsnInfo *insn_at(const InsnInfo *insns, size_t count, size_t offset) {
    for (size_t i = 0; i < count; i++) if (offset >= insns[i].offset && offset < insns[i].offset + insns[i].length) return &insns[i];
    return NULL;
}

/* The code generators call this for every piece of code they finish, while rt->image is there. */
void image_add_code(Runtime *rt, const MadeCode *made) {
    ImageWriter *w = rt->image;
    WrittenCode code = { .cell = made->cell, .length = made->length, .pool_start = made->pool_start, .insn_count = made->insn_count, .link_count = made->link_count };

    /* static: C fills it with zeros. 16, because at most 15 are needed to get to a multiple of 16 */
    static const uint8_t ZEROS[16];
    add_bytes(&w->code, ZEROS, (16 - w->code.length % 16) % 16);
    code.offset = w->code.length;
    add_bytes(&w->code, made->bytes, made->length);

    code.insns = more(NULL, made->insn_count * sizeof(InsnInfo));
    memcpy(code.insns, made->insns, made->insn_count * sizeof(InsnInfo));
    code.links = more(NULL, made->link_count * sizeof(WrittenLink));
    for (size_t i = 0; i < made->link_count; i++) {
        const CodeLink *link = &made->links[i];
        WrittenLink *written = &code.links[i];
        *written = (WrittenLink){ .offset = link->offset, .number = (size_t)link->value };
        if (link->kind == LINK_ATTRIBUTE) { written->goal = TO_ATTRIBUTE; written->number = number_of(&w->attributes, (const void *)(uintptr_t)link->value); }
        else if (link->kind == LINK_CODE) { written->goal = TO_CODE; written->shown = (uint64_t)(uintptr_t)made->executable + link->value; }
        else if (link->kind == LINK_WRITABLE) written->goal = TO_WRITABLE;
        else {
            written->shown = link->value;
            if (!find_goal(rt, link->value, &written->goal, &written->number) && !*w->error) {
                const InsnInfo *insn = insn_at(made->insns, made->insn_count, link->offset);
                snprintf(w->error, sizeof(w->error), "this address has no name that a program could find it by: \"%s\" (a C function that machine code calls has to be in HELPERS, in src/image.c)",
                         insn ? insn->nasm : "?");
            }
        }
        memset(w->code.bytes + code.offset + link->offset, 0, 8);   /* an address of today would only be wrong tomorrow */
    }

    size_t number = w->code_count;
    if (made->cell) {
        Stream s = { .to = &code.whole, .writer = w };
        pass_function(&s, made->cell->ast, true);
        s.to = &code.bare;
        pass_function(&s, made->cell->ast, false);
        if (!made->cell->ast->is_func) {
            WrittenFile *file = &w->files[w->file];
            file->defined = more(file->defined, (file->defined_count + 1) * sizeof(size_t));
            file->defined[file->defined_count++] = number;
            code.cell_number = number_of(&w->cells, made->cell);
        }
    } else w->files[w->file].top = number + 1;
    w->codes = more(w->codes, (number + 1) * sizeof(WrittenCode));
    w->codes[w->code_count++] = code;
}

/* A listing says "mov rax, 0x7f51c2a0  ; hello", and that address changes too. In the image it's "mov rax, \2 5 \2  ; hello": here goes what
 * link number 5 gets. */
#define ADDRESS_MARK '\x02'
static void hide_address(char *nasm, size_t size, const WrittenCode *code) {
    char *digits = strstr(nasm, "0x"), *end;
    if (!digits) return;
    uint64_t value = strtoull(digits, &end, 16);
    for (size_t i = 0; i < code->link_count; i++) {
        if (!code->links[i].shown || code->links[i].shown != value) continue;
        char rest[96];
        snprintf(rest, sizeof(rest), "%s", end);
        snprintf(digits, size - (size_t)(digits - nasm), "%c%zu%c%s", ADDRESS_MARK, i, ADDRESS_MARK, rest);
        return;
    }
}

/* Which text of an instruction does the program need, if it never shows its machine code? Error messages look up which builtin a call goes
 * to, and the warnings of patch_hex show what's at the start and the end of a function. */
static bool text_is_needed(const InsnInfo *insn) {
    return insn->is_prologue || insn->is_epilogue || strncmp(insn->nasm, "call", 4) == 0 || strncmp(insn->nasm, "blr", 3) == 0;
}

/* The instructions of one piece of code: how long each is, its line, sometimes its text. Then its links. */
static void write_details(Bytes *to, const WrittenCode *code, bool listings) {
    Stream s = { .to = to };
    size_t count = code->insn_count;
    pass_size(&s, &count);
    int line = 0;
    for (size_t i = 0; i < code->insn_count; i++) {
        InsnInfo insn = code->insns[i];
        bool text = listings || text_is_needed(&insn);
        if (text) hide_address(insn.nasm, sizeof(insn.nasm), code);
        size_t flags = (size_t)insn.is_prologue | (size_t)insn.is_epilogue << 1 | (size_t)text << 2;
        int step = insn.line - line;   /* mostly 0 or 1, and that's one byte */
        line = insn.line;
        pass_size(&s, &insn.length);
        pass_size(&s, &flags);
        pass_int(&s, &step);
        char *nasm = insn.nasm;
        if (text) pass_text(&s, &nasm);
    }
    count = code->link_count;
    pass_size(&s, &count);
    for (size_t i = 0; i < code->link_count; i++) {
        WrittenLink link = code->links[i];
        size_t goal = link.goal;
        pass_size(&s, &link.offset);
        pass_size(&s, &goal);
        pass_size(&s, &link.number);
    }
}

/* A part of the tables with its length before it, so that a reader can come back to it later. */
static void add_part(Bytes *to, const Bytes *part) {
    Stream s = { .to = to };
    size_t length = part->length;
    pass_size(&s, &length);
    add_bytes(to, part->bytes, part->length);
}

/* The name that objdump and gdb show: "area/2", "func_line_7/1", or "top_level:tool.edit". */
static void name_symbol(ImageSymbol *symbol, const ImageWriter *w, size_t number) {
    const WrittenCode *code = &w->codes[number];
    *symbol = (ImageSymbol){ .offset = code->offset, .length = code->length, .pool_start = code->pool_start };
    if (code->cell && !code->cell->ast->is_func) snprintf(symbol->name, sizeof(symbol->name), "%s/%d", code->cell->name, code->cell->arity);
    else if (code->cell) snprintf(symbol->name, sizeof(symbol->name), "%.60s_line_%d/%d", code->cell->name, code->insn_count ? code->insns[0].line : 0, code->cell->arity);
    else for (size_t f = 0; f < w->file_count; f++) if (w->files[f].top == number + 1) snprintf(symbol->name, sizeof(symbol->name), "top_level:%.80s", w->files[f].name);
}

static void free_writer(ImageWriter *w) {
    for (size_t i = 0; i < w->code_count; i++) { free(w->codes[i].insns); free(w->codes[i].links); free(w->codes[i].whole.bytes); free(w->codes[i].bare.bytes); }
    for (size_t i = 0; i < w->file_count; i++) { free(w->files[i].defined); free(w->files[i].module_main); }
    for (size_t i = 0; i < w->patterns.count; i++) expr_free((Expr *)(uintptr_t)w->patterns.items[i]);
    PointerList *lists[] = { &w->texts, &w->c_functions, &w->variables, &w->attributes, &w->cells, &w->patterns };
    for (size_t i = 0; i < sizeof(lists) / sizeof(lists[0]); i++) free(lists[i]->items);
    free(w->codes);
    free(w->files);
    free(w->code.bytes);
    free(w);
}

/* Everything is compiled: puts the two parts together. image_open reads them in the same order. */
bool image_finish(Runtime *rt, bool source, bool listings, Image *out, char *error, size_t error_size) {
    ImageWriter *w = rt->image;
    memset(out, 0, sizeof(*out));
    bool ok = !*w->error;
    if (!ok) snprintf(error, error_size, "%s", w->error);
    else {
        /* Everything but the texts comes first here, because it can still add a text. In the image, the texts are at the start. */
        Bytes rest = { 0 };
        Stream s = { .to = &rest, .writer = w };
/* pass_text takes a char **, because it can also read. Here it writes and leaves the text alone, so taking the const away does no harm. */
#define PASS_NAMES(list, type, field) do { \
        pass_size(&s, &(list).count); \
        for (size_t i = 0; i < (list).count; i++) { char *name = (char *)(uintptr_t)((const type *)(list).items[i])field; pass_text(&s, &name); } \
    } while (0)
        PASS_NAMES(w->variables, TopVariable, ->name);
        PASS_NAMES(w->attributes, AttrEntry, ->name);
        pass_size(&s, &w->cells.count);
        for (size_t i = 0; i < w->cells.count; i++) {
            const CodeCell *cell = w->cells.items[i];
            char *name = (char *)(uintptr_t)cell->name;
            int arity = cell->arity;
            bool named_like_variable = cell->named_like_variable;
            pass_text(&s, &name);
            pass_int(&s, &arity);
            pass_flag(&s, &named_like_variable);
        }
        pass_size(&s, &w->patterns.count);
        for (size_t i = 0; i < w->patterns.count; i++) { Expr *pattern = (Expr *)(uintptr_t)w->patterns.items[i]; pass_expr(&s, &pattern); }
        pass_size(&s, &rt->template_count);
        for (size_t i = 0; i < rt->template_count; i++) pass_function(&s, rt->templates[i], true);

        pass_size(&s, &w->code_count);
        out->symbols = more(NULL, w->code_count * sizeof(ImageSymbol));
        out->symbol_count = w->code_count;
        for (size_t i = 0; i < w->code_count; i++) {
            WrittenCode *code = &w->codes[i];
            pass_size(&s, &code->cell_number);
            pass_size(&s, &code->offset);
            pass_size(&s, &code->length);
            add_part(&rest, source ? &code->whole : &code->bare);   /* 0 bytes: top-level code */
            Bytes details = { 0 };
            write_details(&details, code, listings);
            add_part(&rest, &details);
            free(details.bytes);
            name_symbol(&out->symbols[i], w, i);
        }

        pass_size(&s, &w->file_count);
        for (size_t i = 0; i < w->file_count; i++) {
            WrittenFile *file = &w->files[i];
            char *name = (char *)(uintptr_t)file->name, *module_main = file->module_main;
            pass_text(&s, &name);
            pass_text(&s, &module_main);
            pass_size(&s, &file->defined_count);
            for (size_t k = 0; k < file->defined_count; k++) pass_size(&s, &file->defined[k]);
            pass_size(&s, &file->top);
        }

        Bytes tables = { 0 };
        s.to = &tables;
        PASS_NAMES(w->texts, char, );
        PASS_NAMES(w->c_functions, char, );
#undef PASS_NAMES
        add_bytes(&tables, rest.bytes, rest.length);
        free(rest.bytes);
        out->tables = tables.bytes;
        out->tables_length = tables.length;
        out->code = w->code.bytes;
        out->code_length = w->code.length;
        w->code.bytes = NULL;
    }
    free_writer(w);
    rt->image = NULL;
    return ok;
}

/* ---------- Running an image ---------- */

typedef struct {
    size_t      cell_number, offset, length;
    Stream      function, details;   /* where to read them, each time the code is needed */
    CodeCell   *func;                /* a func that was put in memory for the code around it */
} LoadedCode;

typedef struct {
    const char *name, *place;        /* "lib/tools.edit", and where that would be on the disk */
    char       *module_main;
    size_t     *defined, defined_count, top;
} LoadedFile;

typedef struct { char *name; int arity; bool named_like_variable; } LoadedCell;

/* The program that's in this file. There's at most one.
 * texts are const and the names aren't: the texts belong to the runtime (rt_intern_string), the names are new memory from take_names. All
 * of it is needed until the program ends, so nothing of it is freed. */
static struct {
    const uint8_t *code;
    const char   **texts;
    char         **c_functions, **variables, **attributes;
    LoadedCell    *cells;
    LoadedCode    *codes;
    LoadedFile    *files;
    size_t text_count, c_function_count, variable_count, attribute_count, cell_count, code_count, file_count;
} g_image;

/* Writing: the number in the table + 1. Reading: the text with that number. 0 is NULL. */
static void pass_known_text(Stream *s, const char **text) {
    size_t number = s->to && *text ? number_of(&s->writer->texts, *text) + 1 : 0;
    pass_size(s, &number);
    if (s->to) return;
    if (number > g_image.text_count) { s->bad = true; number = 0; }
    *text = number ? g_image.texts[number - 1] : NULL;
}

/* Fills in the texts that are only known now. */
static const char *take_text(Runtime *rt, const char *text, const char *folder) {
    if (strncmp(text, SPECIAL_TEXT, strlen(SPECIAL_TEXT)) == 0) return (const char *)(uintptr_t)rt_special_value(rt, text + strlen(SPECIAL_TEXT), NULL, NULL, 0);
    if (strncmp(text, FILE_TEXT, strlen(FILE_TEXT)) != 0) return (const char *)(uintptr_t)rt_intern_string(rt, text);
    const char *name = text + strlen(FILE_TEXT);
    if (name[0] == '/') return rt_full_path(rt, name);
    char *path = more(NULL, strlen(folder) + strlen(name) + 2);
    sprintf(path, "%s/%s", folder, name);
    const char *full = rt_full_path(rt, path);
    free(path);
    return full;
}

/* A list of names. */
static char **take_names(Stream *s, size_t *count) {
    pass_count(s, count);
    char **names = more(NULL, *count * sizeof(char *));
    for (size_t i = 0; i < *count; i++) pass_name(s, &names[i]);
    return names;
}

/* Notes where a part is, and goes past it. */
static Stream take_part(Stream *s) {
    size_t length = 0;
    pass_count(s, &length);
    Stream part = { .at = s->at, .end = s->at + length };
    s->at += length;
    return part;
}

#define DAMAGED "the program in this file is damaged: build it again"

/* Reads the tables. The code itself stays where it is, until its file runs. The bytes have to stay too. */
bool image_open(Runtime *rt, const uint8_t *tables, size_t tables_length, const uint8_t *code, size_t code_length,
                const char *folder, char *error, size_t error_size) {
    Stream s = { .at = tables, .end = tables + tables_length };
    g_image.code = code;
    char **texts = take_names(&s, &g_image.text_count);
    g_image.texts = more(NULL, g_image.text_count * sizeof(char *));
    for (size_t i = 0; i < g_image.text_count; i++) { g_image.texts[i] = take_text(rt, texts[i], folder); free(texts[i]); }
    free(texts);
    g_image.c_functions = take_names(&s, &g_image.c_function_count);
    g_image.variables = take_names(&s, &g_image.variable_count);
    g_image.attributes = take_names(&s, &g_image.attribute_count);

    pass_count(&s, &g_image.cell_count);
    g_image.cells = more(NULL, g_image.cell_count * sizeof(LoadedCell));
    for (size_t i = 0; i < g_image.cell_count; i++) {
        pass_name(&s, &g_image.cells[i].name);
        pass_int(&s, &g_image.cells[i].arity);
        pass_flag(&s, &g_image.cells[i].named_like_variable);
    }

    /* Patterns and templates get the same numbers here as when they were compiled, because they come in the same order. */
    size_t count = 0;
    pass_count(&s, &count);
    for (size_t i = 0; i < count && !s.bad; i++) {
        Expr *pattern = NULL;
        pass_expr(&s, &pattern);
        if (!pattern || s.bad) s.bad = true;
        else if (pattern->kind == EXPR_BYTES) rt_make_bytes_pattern(rt, pattern);
        else rt_make_list_pattern(rt, pattern);
        expr_free(pattern);
    }
    pass_count(&s, &count);
    for (size_t i = 0; i < count && !s.bad; i++) {
        FnDef *fn = more(NULL, sizeof(FnDef));
        memset(fn, 0, sizeof(FnDef));
        pass_function(&s, fn, true);
        rt_register_template(rt, fn);
    }

    pass_count(&s, &g_image.code_count);
    g_image.codes = more(NULL, g_image.code_count * sizeof(LoadedCode));
    for (size_t i = 0; i < g_image.code_count; i++) {
        LoadedCode *piece = &g_image.codes[i];
        memset(piece, 0, sizeof(*piece));
        pass_size(&s, &piece->cell_number);
        pass_size(&s, &piece->offset);
        pass_size(&s, &piece->length);
        if (piece->offset > code_length || piece->length > code_length - piece->offset) s.bad = true;
        piece->function = take_part(&s);
        piece->details = take_part(&s);
    }

    pass_count(&s, &g_image.file_count);
    g_image.files = more(NULL, g_image.file_count * sizeof(LoadedFile));
    for (size_t i = 0; i < g_image.file_count; i++) {
        LoadedFile *file = &g_image.files[i];
        memset(file, 0, sizeof(*file));
        char *name = NULL;
        pass_name(&s, &name);
        file->name = (const char *)(uintptr_t)rt_intern_string(rt, name);
        char *path = more(NULL, sizeof(FILE_TEXT) + strlen(name));
        sprintf(path, FILE_TEXT "%s", name);
        file->place = take_text(rt, path, folder);
        free(path);
        free(name);
        pass_text(&s, &file->module_main);
        pass_count(&s, &file->defined_count);
        file->defined = more(NULL, file->defined_count * sizeof(size_t));
        for (size_t k = 0; k < file->defined_count; k++) {
            pass_size(&s, &file->defined[k]);
            if (file->defined[k] >= g_image.code_count) { s.bad = true; file->defined[k] = 0; }
        }
        pass_size(&s, &file->top);
        if (file->top > g_image.code_count) s.bad = true;
    }
    if (s.bad || !g_image.file_count || s.at != s.end) { snprintf(error, error_size, DAMAGED); g_image.file_count = 0; return false; }
    return true;
}

size_t image_find_file(const char *full, const char **shown) {
    for (size_t i = 0; i < g_image.file_count; i++) {
        if (strcmp(g_image.files[i].place, full) != 0) continue;
        if (shown) *shown = g_image.files[i].name;
        return i + 1;
    }
    return 0;
}

const char *image_first_file(void) { return g_image.files[0].place; }
const char *image_module_main(void) { return g_image.files[0].module_main ? g_image.files[0].module_main : ""; }

static bool place_code(Runtime *rt, LoadedCode *piece, const uint8_t **code_out, InsnInfo **insns_out, size_t *insn_count_out, char *error, size_t error_size);

/* The function that a piece of code belongs to, as far as the image knows it. */
static FnDef *take_function(const LoadedCode *piece) {
    Stream s = piece->function;
    FnDef *fn = more(NULL, sizeof(FnDef));
    memset(fn, 0, sizeof(FnDef));
    pass_function(&s, fn, false);
    if (!s.bad) return fn;
    fndef_free(fn);
    return NULL;
}

/* A func: put in memory when the code around it needs its address. */
static CodeCell *need_func(Runtime *rt, size_t number, char *error, size_t error_size) {
    if (number >= g_image.code_count) { snprintf(error, error_size, DAMAGED); return NULL; }
    LoadedCode *piece = &g_image.codes[number];
    if (piece->func) return piece->func;
    FnDef *fn = take_function(piece);
    if (!fn) { snprintf(error, error_size, DAMAGED); return NULL; }
    CodeCell *cell = rt_new_func_cell(rt, fn, error, error_size);
    if (!cell) { fndef_free(fn); return NULL; }
    const uint8_t *code = NULL;
    InsnInfo *insns = NULL;
    size_t insn_count = 0;
    CodeVersion none;
    if (!place_code(rt, piece, &code, &insns, &insn_count, error, error_size)) { fndef_free(fn); free(cell); return NULL; }
    rt_set_cell_code(rt, cell, code, piece->length, insns, insn_count, &none);
    rt_func_cell_ready(rt, cell);
    return piece->func = cell;
}

/* What does this link get, in this run? The opposite of find_goal. */
static bool follow_link(Runtime *rt, Goal goal, size_t number, const uint8_t *executable, const uint8_t *writable, uint64_t *word, char *error, size_t error_size) {
    /* How long the table for each goal is. It holds the addresses of the counts and not the counts: those are only known when the program
     * has been read, and a static table has to be ready before that. A goal without a table gets NULL. The one for TO_WRITABLE is written
     * out because the highest goal says how long the array gets. */
    static const size_t *const COUNTS[] = {
        [TO_C_FUNCTION] = &g_image.c_function_count, [TO_TEXT] = &g_image.text_count, [TO_VARIABLE] = &g_image.variable_count,
        [TO_ATTRIBUTE] = &g_image.attribute_count, [TO_ATTRIBUTE_TABLE] = &g_image.attribute_count, [TO_FUNCTION] = &g_image.cell_count, [TO_WRITABLE] = NULL,
    };
    const void *pointer = NULL;
    CodeCell *cell;
    if (goal > TO_WRITABLE || (COUNTS[goal] && number >= *COUNTS[goal]) || (goal == TO_BYTES_PATTERN && number >= rt->pattern_count) ||
        (goal == TO_LIST_PATTERN && number >= rt->list_pattern_count)) { snprintf(error, error_size, DAMAGED); return false; }
    switch (goal) {
        case TO_RUNTIME:         pointer = rt; break;
        case TO_DEBUG_LENGTH:    pointer = &rt->debug_length; break;
        case TO_TEXT:            pointer = g_image.texts[number]; break;
        case TO_VARIABLE:        pointer = &rt_get_or_create_variable(rt, g_image.variables[number])->value; break;
        case TO_ATTRIBUTE:       *word = (uint64_t)rt_get_or_create_attr(rt, g_image.attributes[number])->table[1]; return true;
        case TO_ATTRIBUTE_TABLE: pointer = &rt_get_or_create_attr(rt, g_image.attributes[number])->table; break;
        case TO_BYTES_PATTERN:   pointer = rt->patterns[number]; break;
        case TO_LIST_PATTERN:    pointer = rt->list_patterns[number]; break;
        case TO_CODE:            pointer = executable + number; break;
        case TO_WRITABLE:        pointer = writable + number; break;
        case TO_C_FUNCTION:
            *word = c_function_address(g_image.c_functions[number]);
            if (!*word) snprintf(error, error_size, "this program needs %s, and the edit_lang in it doesn't have that: build it again", g_image.c_functions[number]);
            return *word != 0;
        case TO_FUNCTION:
            cell = rt_get_or_create_cell(rt, g_image.cells[number].name, g_image.cells[number].arity);
            if (!cell) { snprintf(error, error_size, "cannot map memory for %s", g_image.cells[number].name); return false; }
            if (g_image.cells[number].named_like_variable) cell->named_like_variable = true;
            pointer = cell->trampoline;
            break;
        case TO_FUNC: case TO_FUNC_CELL:
            cell = need_func(rt, number, error, error_size);
            if (!cell) return false;
            pointer = goal == TO_FUNC ? (const void *)cell->trampoline : (const void *)cell;
            break;
    }
    *word = (uint64_t)(uintptr_t)pointer;
    return true;
}

typedef struct { size_t offset, number; Goal goal; uint64_t word; } LoadedLink;

/* Puts the address of link number N where "\2 N \2" is in a listing. */
static void show_address(InsnInfo *insn, const char *nasm, const LoadedLink *links, size_t count) {
    const char *mark = strchr(nasm, ADDRESS_MARK), *after = mark ? strchr(mark + 1, ADDRESS_MARK) : NULL;
    size_t number = after ? strtoull(mark + 1, NULL, 10) : count;
    if (number < count) snprintf(insn->nasm, sizeof(insn->nasm), "%.*s0x%llx%s", (int)(mark - nasm), nasm, (unsigned long long)links[number].word, after + 1);
    else snprintf(insn->nasm, sizeof(insn->nasm), "%s", nasm);
}

/* Puts one piece of code in memory, where it can run, and fills in its addresses. */
static bool place_code(Runtime *rt, LoadedCode *piece, const uint8_t **code_out, InsnInfo **insns_out, size_t *insn_count_out, char *error, size_t error_size) {
    const uint8_t *executable = NULL;
    uint8_t *writable = NULL;
    if (!arena_take(rt, &rt->code, piece->length, &executable, &writable)) { snprintf(error, error_size, "cannot map more executable memory"); return false; }

    /* Its instructions. The texts have to wait, because some have an address in them. */
    Stream s = piece->details, texts;
    size_t insn_count = 0, link_count = 0, offset = 0;
    pass_count(&s, &insn_count);
    InsnInfo *insns = more(NULL, insn_count * sizeof(InsnInfo));
    memset(insns, 0, insn_count * sizeof(InsnInfo));
    texts = s;
    int line = 0;
    for (size_t i = 0; i < insn_count; i++) {
        size_t flags = 0;
        int step = 0;
        pass_size(&s, &insns[i].length);
        pass_size(&s, &flags);
        pass_int(&s, &step);
        insns[i].offset = offset;
        offset += insns[i].length;
        insns[i].line = line += step;
        insns[i].is_prologue = flags & 1;
        insns[i].is_epilogue = flags & 2;
        if (flags & 4) { char *nasm = NULL; pass_text(&s, &nasm); free(nasm); }
    }

    /* Its links. A func in here is a new one each time: its "once" can run again, and its @names have their value of now. */
    pass_count(&s, &link_count);
    LoadedLink *links = more(NULL, link_count * sizeof(LoadedLink));
    for (size_t i = 0; i < link_count; i++) {
        size_t goal = 0;
        pass_size(&s, &links[i].offset);
        pass_size(&s, &goal);
        pass_size(&s, &links[i].number);
        links[i].goal = goal > TO_WRITABLE ? TO_WRITABLE : (Goal)goal;
        if (goal > TO_WRITABLE || piece->length < 8 || links[i].offset > piece->length - 8) s.bad = true;
        if ((goal == TO_FUNC || goal == TO_FUNC_CELL) && links[i].number < g_image.code_count) g_image.codes[links[i].number].func = NULL;
    }
    bool ok = !s.bad;
    if (!ok) snprintf(error, error_size, DAMAGED);
    uint8_t *bytes = more(NULL, piece->length);
    memcpy(bytes, g_image.code + piece->offset, piece->length);
    for (size_t i = 0; i < link_count && ok; i++) {
        ok = follow_link(rt, links[i].goal, links[i].number, executable, writable, &links[i].word, error, error_size);
        if (ok) memcpy(bytes + links[i].offset, &links[i].word, 8);   /* both processors have the lowest byte first */
    }
    if (ok) {
        arena_write_begin(rt, &rt->code, executable, piece->length);
        memcpy(writable, bytes, piece->length);
        for (size_t i = 0; i < link_count; i++) {   /* from now on, @name = x changes these too */
            if (links[i].goal == TO_ATTRIBUTE) rt_register_attr_site(rt, rt_get_or_create_attr(rt, g_image.attributes[links[i].number]), writable + links[i].offset);
        }
        arena_write_end(rt, &rt->code, executable, piece->length);

        for (size_t i = 0; i < insn_count; i++) {
            size_t length = 0, flags = 0;
            int step = 0;
            char *nasm = NULL;
            pass_size(&texts, &length);
            pass_size(&texts, &flags);
            pass_int(&texts, &step);
            if (flags & 4) pass_text(&texts, &nasm);
            if (nasm) show_address(&insns[i], nasm, links, link_count);
            free(nasm);
        }
    }
    free(bytes);
    free(links);
    if (!ok) { free(insns); return false; }
    *code_out = executable;
    *insns_out = insns;
    *insn_count_out = insn_count;
    return true;
}

/* Makes the functions of a file, or gives them this file's version if they're there already. That's what rt_define_and_compile does, without
 * the compiling. */
bool image_define_functions(Runtime *rt, size_t number, char *error, size_t error_size) {
    const LoadedFile *file = &g_image.files[number - 1];
    for (size_t i = 0; i < file->defined_count; i++) {
        LoadedCode *piece = &g_image.codes[file->defined[i]];
        FnDef *fn = take_function(piece);
        if (!fn) { snprintf(error, error_size, DAMAGED); return false; }
        CodeCell *cell = rt_get_or_create_cell(rt, fn->name, fn->param_count);
        const uint8_t *code = NULL;
        InsnInfo *insns = NULL;
        size_t insn_count = 0;
        if (!cell) snprintf(error, error_size, "cannot map memory for %s", fn->name);
        if (!cell || !place_code(rt, piece, &code, &insns, &insn_count, error, error_size)) { fndef_free(fn); return false; }
        FnDef *old = cell->ast;
        CodeVersion previous;
        cell->ast = fn;
        rt_set_cell_code(rt, cell, code, piece->length, insns, insn_count, &previous);
        rt_keep_previous(cell, old, previous);
    }
    return true;
}

bool image_top_code(Runtime *rt, size_t number, TopCode *out, char *error, size_t error_size) {
    const LoadedFile *file = &g_image.files[number - 1];
    if (!file->top) return true;
    LoadedCode *piece = &g_image.codes[file->top - 1];
    out->length = piece->length;
    return place_code(rt, piece, &out->code, &out->insns, &out->insn_count, error, error_size);
}
