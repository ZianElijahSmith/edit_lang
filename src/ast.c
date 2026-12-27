/* The tree: what a program looks like inside edit.
 *
 * Reading a program goes in three steps: letters become tokens, tokens become a tree (syntax_elixir.c does both), and the tree
 * becomes machine code (codegen.c or arm64.c). For "x + 2 * 3" the tree is a node "+" with the children "x" and "2 * 3".
 * The struct Expr in edit.h is one node, and ExprKind lists all kinds there are.
 *
 * This file has what's done with trees: making, copying and freeing them, finding names in them, and putting values into them
 * for "alter". Nearly every function here is one big switch over the kinds, and calls itself for the children.
 *
 * A new kind of node needs a line in every one of those switches. The compiler complains about one that's missing, but not where
 * the switch has a "default". So look for "default:" too, and think about whether it's right for the new kind.
 *
 * This file, ast.c, is used by arm64.c, backend.c, build.c, codegen.c, complete.c, decimals.c, elf.c, forensics.c, functions.c,
 * help.c, history.c, image.c, json.c, library.c, line_editor.c, main.c, prompt.c, runtime.c, sandbox/src/check.c, syntax_elixir.c,
 * table.c and web.c. What they use is declared in edit.h. */
#include "edit.h"

#include <ctype.h>
#include <float.h>
#include <stdlib.h>
#include <string.h>

/* The names that edit gives a value itself: number 0, 1, 2, ... of them, then those of the hardware (locations.c). NULL after the last one, so a
 * loop can go through them all. */
const char *special_name(size_t index) {
    /* const twice: the letters don't change, and neither do the addresses in the table. static: the table is there once, and isn't put on
     * the stack again for each call. */
    static const char *const NAMES[] = { "__file__", "__line__", "__function__", "__loaded__", "__pwd__",
                                         "__version__", "__machine__",
                                         "__builtins__", "__debug__", "__debug__length__" };
    const size_t count = sizeof(NAMES) / sizeof(NAMES[0]);
    if (index < count) return NAMES[index];
    const Location *location = location_at(index - count);
    return location ? location->name : NULL;
}

/* Is this one of those names? A program can't use them for a variable of its own. */
bool is_special_name(const char *name) {
    for (size_t i = 0; special_name(i); i++) if (strcmp(special_name(i), name) == 0) return true;
    return false;
}

/* The one special name you may assign to: it sets how many lines __debug__ keeps. */
bool is_settable_special_name(const char *name) {
    return strcmp(name, "__debug__length__") == 0;
}

/* A copy of a text in memory of its own. Whoever gets it has to free it. Like strdup, but it stops the program if there's no memory left, so
 * nobody has to check for NULL. */
char *copy_string(const char *source) {
    size_t length = strlen(source);
    char *copy = malloc(length + 1);
    if (!copy) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    memcpy(copy, source, length + 1);
    return copy;
}

/* The same for the first "length" bytes of a text. It adds the 0 that ends a text in C. */
char *copy_string_part(const char *source, size_t length) {
    char *copy = malloc(length + 1);
    if (!copy) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    memcpy(copy, source, length);
    copy[length] = '\0';
    return copy;
}

/* Makes an empty node of the tree. calloc fills it with zeros, so every pointer in it starts as NULL. The line is kept for error messages. */
Expr *expr_new(ExprKind kind, int line) {
    Expr *expr = calloc(1, sizeof(Expr));
    if (!expr) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    expr->kind = kind;
    expr->line = line;
    return expr;
}

/* Adds a node at the end of a list. When the list is full its room is doubled: that way a long list is only moved a few times. */
void expr_list_push(ExprList *list, Expr *item) {
    if (list->count == list->capacity) {
        size_t next = list->capacity ? list->capacity * 2 : 8;
        /* Expr **: the list holds the addresses of nodes, not the nodes. So when realloc moves the list, every node stays where it is, and
         * other pointers to it stay right. */
        Expr **grown = realloc(list->items, next * sizeof(Expr *));
        if (!grown) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        list->items = grown;
        list->capacity = next;
    }
    list->items[list->count++] = item;
}

/* Adds a node at the start: push makes room at the end, then everything moves up one place. The pipe |> uses it, which puts a value in front of
 * the other arguments. */
void expr_list_prepend(ExprList *list, Expr *item) {
    expr_list_push(list, NULL);
    for (size_t index = list->count - 1; index > 0; index--) {
        list->items[index] = list->items[index - 1];
    }
    list->items[0] = item;
}

/* Adds one part to <<...>>: the value, its format (how many bits, little or big: see edit.h) and its size, if that is worked out while the
 * program runs. The three lists always have the same length. */
void expr_bytes_push(Expr *bytes, Expr *item, uint16_t format, Expr *size) {
    size_t count = bytes->as.bytes.items.count;
    bytes->as.bytes.formats = realloc(bytes->as.bytes.formats, (count + 1) * sizeof(uint16_t));
    bytes->as.bytes.sizes = realloc(bytes->as.bytes.sizes, (count + 1) * sizeof(Expr *));
    if (!bytes->as.bytes.formats || !bytes->as.bytes.sizes) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    bytes->as.bytes.formats[count] = format;
    bytes->as.bytes.sizes[count] = size;
    expr_list_push(&bytes->as.bytes.items, item);
}

/* In a pattern like <<length, body::binary-size(length)>>: which earlier part has this name? -1 if none has. */
int bytes_name_index(const Expr *pattern, size_t before, const char *name) {
    for (size_t i = 0; i < before; i++) {
        const Expr *item = pattern->as.bytes.items.items[i];
        if (item->kind == EXPR_VAR && strcmp(item->as.var.name, "_") != 0 && strcmp(item->as.var.name, name) == 0) return (int)i;
    }
    return -1;
}

/* Does this always make a text? Only what can be seen in the code counts. A variable may hold a text, but nobody knows that before the program
 * runs. */
bool expr_is_text(const Expr *expr) {
    return expr->kind == EXPR_STRING || expr->kind == EXPR_BYTES || expr->kind == EXPR_JOIN || (expr->kind == EXPR_BINARY && expr->as.binary.op == OP_CONCAT);
}

/* Frees a node and everything below it. It calls itself for each child, as most functions here do: a tree is a node with smaller trees in it. A
 * new kind of node (ExprKind in edit.h) needs a line here, and in expr_clone, expr_each_child and the other switches in this file. */
void expr_free(Expr *expr) {
    if (!expr) return;
    switch (expr->kind) {
        case EXPR_INT:
        case EXPR_FLOAT:
            break;
        /* These have a text of their own, and nothing below them. */
        case EXPR_ATOM:
        case EXPR_STRING:
        case EXPR_ATTR:
            free(expr->as.string_value);
            break;
        case EXPR_VAR:
            free(expr->as.var.name);
            break;
        case EXPR_UNARY:
            expr_free(expr->as.unary.operand);
            break;
        /* From here on: the children, one after the other. */
        case EXPR_BINARY:
            expr_free(expr->as.binary.left);
            expr_free(expr->as.binary.right);
            break;
        case EXPR_CALL:
            free(expr->as.call.callee);
            for (size_t index = 0; index < expr->as.call.args.count; index++) {
                expr_free(expr->as.call.args.items[index]);
            }
            free(expr->as.call.args.items);
            break;
        case EXPR_CALL_ADDRESS:
            expr_free(expr->as.call_address.target);
            for (size_t index = 0; index < expr->as.call_address.args.count; index++) {
                expr_free(expr->as.call_address.args.items[index]);
            }
            free(expr->as.call_address.args.items);
            break;
        case EXPR_BYTES:
            for (size_t index = 0; index < expr->as.bytes.items.count; index++) {
                expr_free(expr->as.bytes.items.items[index]);
                expr_free(expr->as.bytes.sizes[index]);
            }
            free(expr->as.bytes.items.items);
            free(expr->as.bytes.formats);
            free(expr->as.bytes.sizes);
            break;
        case EXPR_BREAK:
        case EXPR_CONTINUE:
            break;
        case EXPR_MATCH:
            expr_free(expr->as.match.pattern);
            expr_free(expr->as.match.value);
            break;
        case EXPR_RETURN:
            expr_free(expr->as.return_expr.value);
            break;
        case EXPR_IF:
            expr_free(expr->as.if_expr.cond);
            expr_free(expr->as.if_expr.then_branch);
            expr_free(expr->as.if_expr.else_branch);
            break;
        case EXPR_COND:
            for (size_t index = 0; index < expr->as.cond_expr.count; index++) {
                expr_free(expr->as.cond_expr.clauses[index].test);
                expr_free(expr->as.cond_expr.clauses[index].body);
            }
            free(expr->as.cond_expr.clauses);
            break;
        case EXPR_CASE:
            expr_free(expr->as.case_expr.subject);
            for (size_t index = 0; index < expr->as.case_expr.count; index++) {
                expr_free(expr->as.case_expr.clauses[index].pattern);
                expr_free(expr->as.case_expr.clauses[index].guard);
                expr_free(expr->as.case_expr.clauses[index].body);
            }
            free(expr->as.case_expr.clauses);
            break;
        case EXPR_FOR:
            free(expr->as.for_expr.name);
            free(expr->as.for_expr.value_name);
            expr_free(expr->as.for_expr.list);
            expr_free(expr->as.for_expr.body);
            break;
        case EXPR_WHILE:
            expr_free(expr->as.while_expr.cond);
            expr_free(expr->as.while_expr.body);
            break;
        case EXPR_ONCE:
            expr_free(expr->as.once_expr.body);
            break;
        case EXPR_LIST:
        case EXPR_MAP:
        case EXPR_JOIN:
            for (size_t index = 0; index < expr->as.collection.items.count; index++) expr_free(expr->as.collection.items.items[index]);
            free(expr->as.collection.items.items);
            break;
        case EXPR_TRY:
            expr_free(expr->as.try_expr.body);
            free(expr->as.try_expr.name);
            expr_free(expr->as.try_expr.rescue);
            break;
        case EXPR_ATTR_SET:
            free(expr->as.attr_set.name);
            expr_free(expr->as.attr_set.value);
            break;
        case EXPR_ASSIGN:
            free(expr->as.assign.name);
            expr_free(expr->as.assign.value);
            break;
        case EXPR_BLOCK:
            for (size_t index = 0; index < expr->as.block.stmts.count; index++) {
                expr_free(expr->as.block.stmts.items[index]);
            }
            free(expr->as.block.stmts.items);
            break;
        case EXPR_ALTER:
        case EXPR_CLAUSE_PREPEND:
        case EXPR_FUNC:
            free(expr->as.alter_expr.target_name);
            for (int index = 0; index < expr->as.alter_expr.param_count; index++) {
                expr_free(expr->as.alter_expr.patterns[index]);
            }
            expr_free(expr->as.alter_expr.guard);
            expr_free(expr->as.alter_expr.body);
            break;
        case EXPR_BAKE:
            expr_free(expr->as.bake_expr.inner);
            break;
    }
    free(expr);
}

/* A complete copy of a node and everything below it, so that the copy can be changed or freed without touching the first one. */
Expr *expr_clone(const Expr *expr) {
    if (!expr) return NULL;
    Expr *copy = expr_new(expr->kind, expr->line);
    switch (expr->kind) {
        case EXPR_INT:
        case EXPR_FLOAT:
            copy->as.int_value = expr->as.int_value;
            break;
        case EXPR_ATOM:
        case EXPR_STRING:
        case EXPR_ATTR:
            copy->as.string_value = copy_string(expr->as.string_value);
            break;
        /* Texts are copied too. Two trees never share one, or freeing the first would break the second. */
        case EXPR_VAR:
            copy->as.var.name = copy_string(expr->as.var.name);
            copy->as.var.is_alterable = expr->as.var.is_alterable;
            break;
        case EXPR_UNARY:
            copy->as.unary.op = expr->as.unary.op;
            copy->as.unary.operand = expr_clone(expr->as.unary.operand);
            break;
        /* From here on: the children, one after the other. */
        case EXPR_BINARY:
            copy->as.binary.op = expr->as.binary.op;
            copy->as.binary.left = expr_clone(expr->as.binary.left);
            copy->as.binary.right = expr_clone(expr->as.binary.right);
            break;
        case EXPR_CALL:
            copy->as.call.callee = copy_string(expr->as.call.callee);
            for (size_t index = 0; index < expr->as.call.args.count; index++) {
                expr_list_push(&copy->as.call.args, expr_clone(expr->as.call.args.items[index]));
            }
            break;
        case EXPR_CALL_ADDRESS:
            copy->as.call_address.target = expr_clone(expr->as.call_address.target);
            for (size_t index = 0; index < expr->as.call_address.args.count; index++) {
                expr_list_push(&copy->as.call_address.args, expr_clone(expr->as.call_address.args.items[index]));
            }
            break;
        case EXPR_BYTES:
            for (size_t index = 0; index < expr->as.bytes.items.count; index++) {
                expr_bytes_push(copy, expr_clone(expr->as.bytes.items.items[index]), expr->as.bytes.formats[index], expr_clone(expr->as.bytes.sizes[index]));
            }
            break;
        case EXPR_BREAK:
        case EXPR_CONTINUE:
            break;
        case EXPR_MATCH:
            copy->as.match.pattern = expr_clone(expr->as.match.pattern);
            copy->as.match.value = expr_clone(expr->as.match.value);
            break;
        case EXPR_RETURN:
            copy->as.return_expr.value = expr_clone(expr->as.return_expr.value);
            break;
        case EXPR_IF:
            copy->as.if_expr.cond = expr_clone(expr->as.if_expr.cond);
            copy->as.if_expr.then_branch = expr_clone(expr->as.if_expr.then_branch);
            copy->as.if_expr.else_branch = expr_clone(expr->as.if_expr.else_branch);
            break;
        case EXPR_COND:
            copy->as.cond_expr.count = expr->as.cond_expr.count;
            copy->as.cond_expr.clauses = calloc(copy->as.cond_expr.count, sizeof(CondClause));
            for (size_t index = 0; index < copy->as.cond_expr.count; index++) {
                copy->as.cond_expr.clauses[index].test = expr_clone(expr->as.cond_expr.clauses[index].test);
                copy->as.cond_expr.clauses[index].body = expr_clone(expr->as.cond_expr.clauses[index].body);
            }
            break;
        case EXPR_CASE:
            copy->as.case_expr.subject = expr_clone(expr->as.case_expr.subject);
            copy->as.case_expr.count = expr->as.case_expr.count;
            copy->as.case_expr.clauses = calloc(copy->as.case_expr.count, sizeof(CaseClause));
            for (size_t index = 0; index < copy->as.case_expr.count; index++) {
                copy->as.case_expr.clauses[index].pattern = expr_clone(expr->as.case_expr.clauses[index].pattern);
                copy->as.case_expr.clauses[index].guard = expr_clone(expr->as.case_expr.clauses[index].guard);
                copy->as.case_expr.clauses[index].body = expr_clone(expr->as.case_expr.clauses[index].body);
            }
            break;
        case EXPR_FOR:
            copy->as.for_expr.name = copy_string(expr->as.for_expr.name);
            if (expr->as.for_expr.value_name) copy->as.for_expr.value_name = copy_string(expr->as.for_expr.value_name);
            copy->as.for_expr.list = expr_clone(expr->as.for_expr.list);
            copy->as.for_expr.body = expr_clone(expr->as.for_expr.body);
            break;
        case EXPR_WHILE:
            copy->as.while_expr.cond = expr_clone(expr->as.while_expr.cond);
            copy->as.while_expr.body = expr_clone(expr->as.while_expr.body);
            break;
        case EXPR_ONCE:
            copy->as.once_expr.body = expr_clone(expr->as.once_expr.body);
            break;
        case EXPR_LIST:
        case EXPR_MAP:
        case EXPR_JOIN:
            for (size_t index = 0; index < expr->as.collection.items.count; index++) expr_list_push(&copy->as.collection.items, expr_clone(expr->as.collection.items.items[index]));
            break;
        case EXPR_TRY:
            copy->as.try_expr.body = expr_clone(expr->as.try_expr.body);
            copy->as.try_expr.name = expr->as.try_expr.name ? copy_string(expr->as.try_expr.name) : NULL;
            copy->as.try_expr.rescue = expr_clone(expr->as.try_expr.rescue);
            break;
        case EXPR_ATTR_SET:
            copy->as.attr_set.name = copy_string(expr->as.attr_set.name);
            copy->as.attr_set.value = expr_clone(expr->as.attr_set.value);
            break;
        case EXPR_ASSIGN:
            copy->as.assign.name = copy_string(expr->as.assign.name);
            copy->as.assign.is_alterable = expr->as.assign.is_alterable;
            copy->as.assign.value = expr_clone(expr->as.assign.value);
            break;
        case EXPR_BLOCK:
            for (size_t index = 0; index < expr->as.block.stmts.count; index++) {
                expr_list_push(&copy->as.block.stmts, expr_clone(expr->as.block.stmts.items[index]));
            }
            break;
        case EXPR_ALTER:
        case EXPR_CLAUSE_PREPEND:
        case EXPR_FUNC:
            copy->as.alter_expr.target_name = copy_string(expr->as.alter_expr.target_name);
            copy->as.alter_expr.param_count = expr->as.alter_expr.param_count;
            for (int index = 0; index < expr->as.alter_expr.param_count; index++) {
                copy->as.alter_expr.patterns[index] = expr_clone(expr->as.alter_expr.patterns[index]);
            }
            copy->as.alter_expr.guard = expr_clone(expr->as.alter_expr.guard);
            copy->as.alter_expr.body = expr_clone(expr->as.alter_expr.body);
            break;
        case EXPR_BAKE:
            copy->as.bake_expr.inner = expr_clone(expr->as.bake_expr.inner);
            break;
    }
    return copy;
}

/* Counts every bake(...) the collector would visit, so too many is an error, not a silent drop. */
int expr_count_bakes(const Expr *tmpl) {
    /* The addresses are only counted and then forgotten, so they can go on the stack. A count that stops at 1024 is still far more than the
     * EDIT_MAX_BAKES that are allowed. */
    Expr *scratch[1024];
    int count = 0;
    expr_collect_bakes(tmpl, scratch, &count, 1024);
    return count;
}

/* Lists every bake(...) in a new body for a function, from left to right. Their values are worked out first, and expr_instantiate_bakes then
 * puts them in. Both must go through the tree in the same order, or the values end up in the wrong places. */
void expr_collect_bakes(const Expr *tmpl, Expr **out, int *count, int max_out) {
    if (!tmpl || *count >= max_out) return;
    switch (tmpl->kind) {
        case EXPR_BAKE:
            out[(*count)++] = tmpl->as.bake_expr.inner;
            break;
        case EXPR_UNARY:
            expr_collect_bakes(tmpl->as.unary.operand, out, count, max_out);
            break;
        case EXPR_BINARY:
            expr_collect_bakes(tmpl->as.binary.left, out, count, max_out);
            expr_collect_bakes(tmpl->as.binary.right, out, count, max_out);
            break;
        case EXPR_CALL:
            for (size_t index = 0; index < tmpl->as.call.args.count; index++) {
                expr_collect_bakes(tmpl->as.call.args.items[index], out, count, max_out);
            }
            break;
        case EXPR_CALL_ADDRESS:
            expr_collect_bakes(tmpl->as.call_address.target, out, count, max_out);
            for (size_t index = 0; index < tmpl->as.call_address.args.count; index++) {
                expr_collect_bakes(tmpl->as.call_address.args.items[index], out, count, max_out);
            }
            break;
        case EXPR_BYTES:
            for (size_t index = 0; index < tmpl->as.bytes.items.count; index++) {
                expr_collect_bakes(tmpl->as.bytes.items.items[index], out, count, max_out);
            }
            break;
        case EXPR_MATCH:
            expr_collect_bakes(tmpl->as.match.value, out, count, max_out);
            break;
        case EXPR_FUNC:   /* a func in the new code; an alter in it has bakes of its own */
            expr_collect_bakes(tmpl->as.alter_expr.guard, out, count, max_out);
            expr_collect_bakes(tmpl->as.alter_expr.body, out, count, max_out);
            break;
        case EXPR_RETURN:
            expr_collect_bakes(tmpl->as.return_expr.value, out, count, max_out);
            break;
        case EXPR_IF:
            expr_collect_bakes(tmpl->as.if_expr.cond, out, count, max_out);
            expr_collect_bakes(tmpl->as.if_expr.then_branch, out, count, max_out);
            expr_collect_bakes(tmpl->as.if_expr.else_branch, out, count, max_out);
            break;
        case EXPR_COND:
            for (size_t index = 0; index < tmpl->as.cond_expr.count; index++) {
                expr_collect_bakes(tmpl->as.cond_expr.clauses[index].test, out, count, max_out);
                expr_collect_bakes(tmpl->as.cond_expr.clauses[index].body, out, count, max_out);
            }
            break;
        case EXPR_CASE:
            expr_collect_bakes(tmpl->as.case_expr.subject, out, count, max_out);
            for (size_t index = 0; index < tmpl->as.case_expr.count; index++) {
                expr_collect_bakes(tmpl->as.case_expr.clauses[index].guard, out, count, max_out);
                expr_collect_bakes(tmpl->as.case_expr.clauses[index].body, out, count, max_out);
            }
            break;
        case EXPR_FOR:
            expr_collect_bakes(tmpl->as.for_expr.list, out, count, max_out);
            expr_collect_bakes(tmpl->as.for_expr.body, out, count, max_out);
            break;
        case EXPR_WHILE:
            expr_collect_bakes(tmpl->as.while_expr.cond, out, count, max_out);
            expr_collect_bakes(tmpl->as.while_expr.body, out, count, max_out);
            break;
        case EXPR_ONCE:
            expr_collect_bakes(tmpl->as.once_expr.body, out, count, max_out);
            break;
        case EXPR_LIST:
        case EXPR_MAP:
        case EXPR_JOIN:
            for (size_t index = 0; index < tmpl->as.collection.items.count; index++) expr_collect_bakes(tmpl->as.collection.items.items[index], out, count, max_out);
            break;
        case EXPR_TRY:
            expr_collect_bakes(tmpl->as.try_expr.body, out, count, max_out);
            expr_collect_bakes(tmpl->as.try_expr.rescue, out, count, max_out);
            break;
        case EXPR_ATTR_SET:
            expr_collect_bakes(tmpl->as.attr_set.value, out, count, max_out);
            break;
        case EXPR_ASSIGN:
            expr_collect_bakes(tmpl->as.assign.value, out, count, max_out);
            break;
        case EXPR_BLOCK:
            for (size_t index = 0; index < tmpl->as.block.stmts.count; index++) {
                expr_collect_bakes(tmpl->as.block.stmts.items[index], out, count, max_out);
            }
            break;
        default:
            break;
    }
}

/* Copies a body, and puts a plain number where each bake(...) was: the next of "values". "index" counts how many were used so far. */
Expr *expr_instantiate_bakes(const Expr *tmpl, const int64_t *values, int count, int *index) {
    if (!tmpl) return NULL;
    if (tmpl->kind == EXPR_BAKE) {
        Expr *literal = expr_new(EXPR_INT, tmpl->line);
        literal->as.int_value = (*index < count) ? values[(*index)++] : 0;
        return literal;
    }
    Expr *copy = expr_new(tmpl->kind, tmpl->line);
    switch (tmpl->kind) {
        case EXPR_INT:
        case EXPR_FLOAT:
            copy->as.int_value = tmpl->as.int_value;
            break;
        case EXPR_ATOM:
        case EXPR_STRING:
        case EXPR_ATTR:
            copy->as.string_value = copy_string(tmpl->as.string_value);
            break;
        case EXPR_VAR:
            copy->as.var.name = copy_string(tmpl->as.var.name);
            copy->as.var.is_alterable = tmpl->as.var.is_alterable;
            break;
        case EXPR_UNARY:
            copy->as.unary.op = tmpl->as.unary.op;
            copy->as.unary.operand = expr_instantiate_bakes(tmpl->as.unary.operand, values, count, index);
            break;
        case EXPR_BINARY:
            copy->as.binary.op = tmpl->as.binary.op;
            copy->as.binary.left = expr_instantiate_bakes(tmpl->as.binary.left, values, count, index);
            copy->as.binary.right = expr_instantiate_bakes(tmpl->as.binary.right, values, count, index);
            if (op_is_float(tmpl->as.binary.op)) {   /* x *. bake(rate): source shows it as 1.5 then */
                if (tmpl->as.binary.left->kind == EXPR_BAKE) copy->as.binary.left->kind = EXPR_FLOAT;
                if (tmpl->as.binary.right->kind == EXPR_BAKE) copy->as.binary.right->kind = EXPR_FLOAT;
            }
            break;
        case EXPR_CALL:
            copy->as.call.callee = copy_string(tmpl->as.call.callee);
            for (size_t i = 0; i < tmpl->as.call.args.count; i++) {
                expr_list_push(&copy->as.call.args,
                    expr_instantiate_bakes(tmpl->as.call.args.items[i], values, count, index));
                if (tmpl->as.call.args.items[i]->kind == EXPR_BAKE && number_kind(tmpl->as.call.callee, (int)i) == 'f') copy->as.call.args.items[i]->kind = EXPR_FLOAT;
            }
            break;
        case EXPR_CALL_ADDRESS:
            copy->as.call_address.target = expr_instantiate_bakes(tmpl->as.call_address.target, values, count, index);
            for (size_t i = 0; i < tmpl->as.call_address.args.count; i++) {
                expr_list_push(&copy->as.call_address.args, expr_instantiate_bakes(tmpl->as.call_address.args.items[i], values, count, index));
            }
            break;
        case EXPR_BYTES:
            for (size_t i = 0; i < tmpl->as.bytes.items.count; i++) {
                expr_bytes_push(copy, expr_instantiate_bakes(tmpl->as.bytes.items.items[i], values, count, index), tmpl->as.bytes.formats[i],
                                expr_clone(tmpl->as.bytes.sizes[i]));
            }
            break;
        case EXPR_BREAK:
        case EXPR_CONTINUE:
            break;
        case EXPR_MATCH:
            copy->as.match.pattern = expr_clone(tmpl->as.match.pattern);
            copy->as.match.value = expr_instantiate_bakes(tmpl->as.match.value, values, count, index);
            break;
        case EXPR_FUNC:
            copy->as.alter_expr.target_name = copy_string(tmpl->as.alter_expr.target_name);
            copy->as.alter_expr.param_count = tmpl->as.alter_expr.param_count;
            for (int i = 0; i < tmpl->as.alter_expr.param_count; i++) copy->as.alter_expr.patterns[i] = expr_clone(tmpl->as.alter_expr.patterns[i]);
            copy->as.alter_expr.guard = expr_instantiate_bakes(tmpl->as.alter_expr.guard, values, count, index);
            copy->as.alter_expr.body = expr_instantiate_bakes(tmpl->as.alter_expr.body, values, count, index);
            break;
        case EXPR_RETURN:
            copy->as.return_expr.value = expr_instantiate_bakes(tmpl->as.return_expr.value, values, count, index);
            break;
        case EXPR_IF:
            copy->as.if_expr.cond = expr_instantiate_bakes(tmpl->as.if_expr.cond, values, count, index);
            copy->as.if_expr.then_branch = expr_instantiate_bakes(tmpl->as.if_expr.then_branch, values, count, index);
            copy->as.if_expr.else_branch = expr_instantiate_bakes(tmpl->as.if_expr.else_branch, values, count, index);
            break;
        case EXPR_COND:
            copy->as.cond_expr.count = tmpl->as.cond_expr.count;
            copy->as.cond_expr.clauses = calloc(copy->as.cond_expr.count, sizeof(CondClause));
            for (size_t i = 0; i < copy->as.cond_expr.count; i++) {
                copy->as.cond_expr.clauses[i].test = expr_instantiate_bakes(tmpl->as.cond_expr.clauses[i].test, values, count, index);
                copy->as.cond_expr.clauses[i].body = expr_instantiate_bakes(tmpl->as.cond_expr.clauses[i].body, values, count, index);
            }
            break;
        case EXPR_CASE:
            copy->as.case_expr.subject = expr_instantiate_bakes(tmpl->as.case_expr.subject, values, count, index);
            copy->as.case_expr.count = tmpl->as.case_expr.count;
            copy->as.case_expr.clauses = calloc(copy->as.case_expr.count, sizeof(CaseClause));
            for (size_t i = 0; i < copy->as.case_expr.count; i++) {
                copy->as.case_expr.clauses[i].pattern = expr_clone(tmpl->as.case_expr.clauses[i].pattern);
                copy->as.case_expr.clauses[i].guard = expr_instantiate_bakes(tmpl->as.case_expr.clauses[i].guard, values, count, index);
                copy->as.case_expr.clauses[i].body = expr_instantiate_bakes(tmpl->as.case_expr.clauses[i].body, values, count, index);
            }
            break;
        case EXPR_FOR:
            copy->as.for_expr.name = copy_string(tmpl->as.for_expr.name);
            if (tmpl->as.for_expr.value_name) copy->as.for_expr.value_name = copy_string(tmpl->as.for_expr.value_name);
            copy->as.for_expr.list = expr_instantiate_bakes(tmpl->as.for_expr.list, values, count, index);
            copy->as.for_expr.body = expr_instantiate_bakes(tmpl->as.for_expr.body, values, count, index);
            break;
        case EXPR_WHILE:
            copy->as.while_expr.cond = expr_instantiate_bakes(tmpl->as.while_expr.cond, values, count, index);
            copy->as.while_expr.body = expr_instantiate_bakes(tmpl->as.while_expr.body, values, count, index);
            break;
        case EXPR_ONCE:
            copy->as.once_expr.body = expr_instantiate_bakes(tmpl->as.once_expr.body, values, count, index);
            break;
        case EXPR_LIST:
        case EXPR_MAP:
        case EXPR_JOIN:
            for (size_t i = 0; i < tmpl->as.collection.items.count; i++) {
                expr_list_push(&copy->as.collection.items, expr_instantiate_bakes(tmpl->as.collection.items.items[i], values, count, index));
            }
            break;
        case EXPR_TRY:
            copy->as.try_expr.body = expr_instantiate_bakes(tmpl->as.try_expr.body, values, count, index);
            copy->as.try_expr.name = tmpl->as.try_expr.name ? copy_string(tmpl->as.try_expr.name) : NULL;
            copy->as.try_expr.rescue = expr_instantiate_bakes(tmpl->as.try_expr.rescue, values, count, index);
            break;
        case EXPR_ATTR_SET:
            copy->as.attr_set.name = copy_string(tmpl->as.attr_set.name);
            copy->as.attr_set.value = expr_instantiate_bakes(tmpl->as.attr_set.value, values, count, index);
            break;
        case EXPR_ASSIGN:
            copy->as.assign.name = copy_string(tmpl->as.assign.name);
            copy->as.assign.is_alterable = tmpl->as.assign.is_alterable;
            copy->as.assign.value = expr_instantiate_bakes(tmpl->as.assign.value, values, count, index);
            break;
        case EXPR_BLOCK:
            for (size_t i = 0; i < tmpl->as.block.stmts.count; i++) {
                expr_list_push(&copy->as.block.stmts,
                    expr_instantiate_bakes(tmpl->as.block.stmts.items[i], values, count, index));
            }
            break;
        case EXPR_ALTER:
        case EXPR_CLAUSE_PREPEND:
            copy->as.alter_expr.target_name = copy_string(tmpl->as.alter_expr.target_name);
            copy->as.alter_expr.param_count = tmpl->as.alter_expr.param_count;
            for (int i = 0; i < tmpl->as.alter_expr.param_count; i++) {
                copy->as.alter_expr.patterns[i] = expr_clone(tmpl->as.alter_expr.patterns[i]);
            }
            copy->as.alter_expr.guard = expr_clone(tmpl->as.alter_expr.guard);
            copy->as.alter_expr.body = expr_clone(tmpl->as.alter_expr.body);
            break;
        case EXPR_BAKE:
            break;
    }
    return copy;
}

/* Gives a variable another name everywhere below this node, and says how many places changed. */
int expr_rename_var(Expr *expr, const char *old_name, const char *new_name) {
    if (!expr) return 0;
    int changes = 0;
    switch (expr->kind) {
        /* Where the name is read, and below where it gets a value */
        case EXPR_VAR:
            if (strcmp(expr->as.var.name, old_name) == 0) {
                free(expr->as.var.name);
                expr->as.var.name = copy_string(new_name);
                changes++;
            }
            break;
        case EXPR_ASSIGN:
            if (strcmp(expr->as.assign.name, old_name) == 0) {
                free(expr->as.assign.name);
                expr->as.assign.name = copy_string(new_name);
                changes++;
            }
            changes += expr_rename_var(expr->as.assign.value, old_name, new_name);
            break;
        case EXPR_UNARY:
            changes += expr_rename_var(expr->as.unary.operand, old_name, new_name);
            break;
        /* All other kinds only pass it on to their children, and add up the changes. */
        case EXPR_BINARY:
            changes += expr_rename_var(expr->as.binary.left, old_name, new_name);
            changes += expr_rename_var(expr->as.binary.right, old_name, new_name);
            break;
        case EXPR_CALL:
            for (size_t index = 0; index < expr->as.call.args.count; index++) {
                changes += expr_rename_var(expr->as.call.args.items[index], old_name, new_name);
            }
            break;
        case EXPR_CALL_ADDRESS:
            changes += expr_rename_var(expr->as.call_address.target, old_name, new_name);
            for (size_t index = 0; index < expr->as.call_address.args.count; index++) {
                changes += expr_rename_var(expr->as.call_address.args.items[index], old_name, new_name);
            }
            break;
        case EXPR_BYTES:
            for (size_t index = 0; index < expr->as.bytes.items.count; index++) {
                changes += expr_rename_var(expr->as.bytes.items.items[index], old_name, new_name);
                changes += expr_rename_var(expr->as.bytes.sizes[index], old_name, new_name);
            }
            break;
        case EXPR_MATCH:
            changes += expr_rename_var(expr->as.match.pattern, old_name, new_name);
            changes += expr_rename_var(expr->as.match.value, old_name, new_name);
            break;
        case EXPR_FUNC:
            for (int index = 0; index < expr->as.alter_expr.param_count; index++) changes += expr_rename_var(expr->as.alter_expr.patterns[index], old_name, new_name);
            changes += expr_rename_var(expr->as.alter_expr.guard, old_name, new_name);
            changes += expr_rename_var(expr->as.alter_expr.body, old_name, new_name);
            break;
        case EXPR_RETURN:
            changes += expr_rename_var(expr->as.return_expr.value, old_name, new_name);
            break;
        case EXPR_IF:
            changes += expr_rename_var(expr->as.if_expr.cond, old_name, new_name);
            changes += expr_rename_var(expr->as.if_expr.then_branch, old_name, new_name);
            changes += expr_rename_var(expr->as.if_expr.else_branch, old_name, new_name);
            break;
        case EXPR_COND:
            for (size_t index = 0; index < expr->as.cond_expr.count; index++) {
                changes += expr_rename_var(expr->as.cond_expr.clauses[index].test, old_name, new_name);
                changes += expr_rename_var(expr->as.cond_expr.clauses[index].body, old_name, new_name);
            }
            break;
        case EXPR_CASE:
            changes += expr_rename_var(expr->as.case_expr.subject, old_name, new_name);
            for (size_t index = 0; index < expr->as.case_expr.count; index++) {
                changes += expr_rename_var(expr->as.case_expr.clauses[index].pattern, old_name, new_name);
                changes += expr_rename_var(expr->as.case_expr.clauses[index].guard, old_name, new_name);
                changes += expr_rename_var(expr->as.case_expr.clauses[index].body, old_name, new_name);
            }
            break;
        case EXPR_FOR:
            if (strcmp(expr->as.for_expr.name, old_name) == 0) {
                free(expr->as.for_expr.name);
                expr->as.for_expr.name = copy_string(new_name);
                changes++;
            }
            if (expr->as.for_expr.value_name && strcmp(expr->as.for_expr.value_name, old_name) == 0) {
                free(expr->as.for_expr.value_name);
                expr->as.for_expr.value_name = copy_string(new_name);
                changes++;
            }
            changes += expr_rename_var(expr->as.for_expr.list, old_name, new_name);
            changes += expr_rename_var(expr->as.for_expr.body, old_name, new_name);
            break;
        case EXPR_WHILE:
            changes += expr_rename_var(expr->as.while_expr.cond, old_name, new_name);
            changes += expr_rename_var(expr->as.while_expr.body, old_name, new_name);
            break;
        case EXPR_ONCE:
            changes += expr_rename_var(expr->as.once_expr.body, old_name, new_name);
            break;
        case EXPR_LIST:
        case EXPR_MAP:
        case EXPR_JOIN:
            for (size_t index = 0; index < expr->as.collection.items.count; index++) changes += expr_rename_var(expr->as.collection.items.items[index], old_name, new_name);
            break;
        case EXPR_TRY:
            changes += expr_rename_var(expr->as.try_expr.body, old_name, new_name);
            if (expr->as.try_expr.name && strcmp(expr->as.try_expr.name, old_name) == 0) {
                free(expr->as.try_expr.name);
                expr->as.try_expr.name = copy_string(new_name);
                changes++;
            }
            changes += expr_rename_var(expr->as.try_expr.rescue, old_name, new_name);
            break;
        case EXPR_ATTR_SET:
            changes += expr_rename_var(expr->as.attr_set.value, old_name, new_name);
            break;
        case EXPR_BLOCK:
            for (size_t index = 0; index < expr->as.block.stmts.count; index++) {
                changes += expr_rename_var(expr->as.block.stmts.items[index], old_name, new_name);
            }
            break;
        case EXPR_BAKE:
            changes += expr_rename_var(expr->as.bake_expr.inner, old_name, new_name);
            break;
        default:
            break;
    }
    return changes;
}

/* ---------- Decimals ---------- */

/* A decimal is a word like any other, and nothing in it says what it is. But the code often does, and then a mix-up like
 * 1.5 + 2 can be an error and not a strange number. */

/* A decimal and a whole number are both 64 bits in edit, and nothing in the word says which one it is. float_of reads the same bits as a
 * decimal, and word_of goes the other way. memcpy is the way to do that in C that every compiler understands; it costs nothing.
 * (double)word would be something else: it makes 5.0 of 5, with other bits. And *(double *)&word breaks a rule of C: memory that was
 * written as an int64_t may not be read as a double, and the compiler counts on that when it changes the order of things. */
double float_of(int64_t word) { double number; memcpy(&number, &word, sizeof(number)); return number; }
int64_t word_of(double number) { int64_t word; memcpy(&word, &number, sizeof(word)); return word; }

/* takes and gives are letters, 'f' and 'w', in a char: so the table can be read like a table. takes has room for 2, because no builtin in
 * this table takes more values. The struct has no name of its own: this table is the only one of its kind. */
static const struct { const char *name; char takes[2], gives; } NUMBER_CALLS[] = {
    { "print",             { 'w', 0 },   'w' },
    { "print_float",       { 'f', 0 },   'f' },
    { "float_to_string",   { 'f', 'w' }, 0 },
    { "float_to_integer",  { 'f', 0 },   'w' },
    { "float_round",       { 'f', 'w' }, 'f' },
    { "float_sqrt",        { 'f', 0 },   'f' },
    { "float_absolute",    { 'f', 0 },   'f' },
    { "float_minimum",     { 'f', 'f' }, 'f' },
    { "float_maximum",     { 'f', 'f' }, 'f' },
    { "float_sine",        { 'f', 0 },   'f' },
    { "float_cosine",      { 'f', 0 },   'f' },
    { "float_tangent",     { 'f', 0 },   'f' },
    { "float_angle",       { 'f', 'f' }, 'f' },
    { "float_power",       { 'f', 'f' }, 'f' },
    { "float_exponential", { 'f', 0 },   'f' },
    { "float_logarithm",   { 'f', 'f' }, 'f' },
    { "float_floor",       { 'f', 0 },   'f' },
    { "float_ceiling",     { 'f', 0 },   'f' },
    { "float_remainder",   { 'f', 'f' }, 'f' },
    { "float_pi",          { 0, 0 },     'f' },
    { "integer_power",     { 'w', 'w' }, 'w' },
    { "count_bits",        { 'w', 0 },   'w' },
    { "string_letters",    { 0, 0 },     'w' },
    { "absolute",          { 'w', 0 },   'w' },
    { "minimum",           { 'w', 'w' }, 'w' },
    { "maximum",           { 'w', 'w' }, 'w' },
    { "string_to_float",   { 0, 0 },     'f' },
    { "entropy",           { 0, 0 },     'f' },
    { "integer_to_float",  { 'w', 0 },   'f' },
    { "integer_to_string", { 'w', 0 },   0 },
    { "string_to_integer", { 0, 0 },     'w' },
    { "string_length",     { 0, 0 },     'w' },
    { "list_length",       { 0, 0 },     'w' },
    { "map_length",        { 0, 0 },     'w' },
};

/* What a builtin takes or gives, from the table above: 'f' for a decimal, 'w' for a whole number, 0 if it isn't known. argument -1 asks about
 * the result. */
char number_kind(const char *builtin, int argument) {
    for (size_t i = 0; i < sizeof(NUMBER_CALLS) / sizeof(NUMBER_CALLS[0]); i++) {
        if (strcmp(NUMBER_CALLS[i].name, builtin) == 0) return argument < 0 ? NUMBER_CALLS[i].gives : argument < 2 ? NUMBER_CALLS[i].takes[argument] : 0;
    }
    return 0;
}

bool op_is_float(OpKind op) { return op >= OP_FLOAT_PLUS && op <= OP_FLOAT_GE; }

/* Does this surely give a decimal? The hints for mistakes like 1.5 + 2 need it. When it isn't sure, the answer is no: a wrong hint is worse than
 * none. */
bool expr_is_float(const Expr *expr) {
    switch (expr->kind) {
        case EXPR_FLOAT:  return true;
        case EXPR_UNARY:  return expr->as.unary.op == OP_FLOAT_MINUS;
        case EXPR_BINARY: return expr->as.binary.op >= OP_FLOAT_PLUS && expr->as.binary.op <= OP_FLOAT_SLASH;
        case EXPR_CALL:   return number_kind(expr->as.call.callee, -1) == 'f';
        case EXPR_ASSIGN: return expr_is_float(expr->as.assign.value);
        default:          return false;
    }
}

/* Does this surely give a whole number? If it isn't sure, no. */
bool expr_is_whole(const Expr *expr) {
    switch (expr->kind) {
        case EXPR_INT:    return true;
        case EXPR_UNARY:  return expr->as.unary.op == OP_MINUS && expr_is_whole(expr->as.unary.operand);
        case EXPR_BINARY: return expr->as.binary.op >= OP_PLUS && expr->as.binary.op <= OP_PERCENT;
        case EXPR_CALL:   return number_kind(expr->as.call.callee, -1) == 'w';
        default:          return false;
    }
}

/* A word has no type. But the bits of an everyday decimal are, as a whole number, about 4 600 000 000 000 000 000. */
bool looks_like_float(int64_t value) {
    double size = float_of(value & INT64_MAX);   /* INT64_MAX is every bit but the highest, and that one is the sign, also in a decimal */
    return size >= 1e-9 && size <= 1e15;
}

/* Writes a decimal with as few digits as possible, so that reading them gives exactly the same number again: 0.1, and not 0.1000000000000000055.
 * It tries 15 digits, then 16, then 17, which is always enough. */
void float_to_text(double number, char *buffer, size_t size) {
    if (number != number) { snprintf(buffer, size, "nan"); return; }
    if (number - number != 0) { snprintf(buffer, size, number > 0 ? "infinity" : "-infinity"); return; }
    char digits[40];   /* the longest is like -1.2345678901234567e-308: 24 characters */
    bool tiny = number > -DBL_MIN && number < DBL_MIN;   /* these have fewer digits */
    for (int precision = tiny ? 1 : 15; precision <= 17; precision++) {
        snprintf(digits, sizeof(digits), "%.*g", precision, number);
        if (strtod(digits, NULL) == number) break;
    }
    /* "1e+20" becomes "1.0e20", and "5" becomes "5.0": as they are written in a program */
    size_t before = strcspn(digits, "e");
    const char *exponent = digits + before, *sign = "";
    if (*exponent) {
        exponent++;
        if (*exponent == '-') sign = "-";
        exponent += strspn(exponent, "+-0");
    }
    snprintf(buffer, size, "%.*s%s%s%s%s", (int)before, digits, memchr(digits, '.', before) ? "" : ".0", *exponent ? "e" : "", sign, exponent);
}

/* range(max), range(min, max) or range(min, max, step), which a for counts through without making the list */
bool expr_is_range(const Expr *expr) {
    return expr->kind == EXPR_CALL && strcmp(expr->as.call.callee, "range") == 0 && expr->as.call.args.count >= 1 && expr->as.call.args.count <= 3;
}

/* ---------- What a func uses from outside ---------- */

/* Calls "visit" for each node of a list. visit is the address of a function, so that one walk through the tree can serve many purposes.
 * context is whatever that function needs to know. Each has something else there, so it's a void *: an address without a type. This
 * function only passes it on, and visit puts it into a pointer of the right type again. */
static void each_of(const ExprList *list, void (*visit)(void *context, const Expr *child), void *context) {
    for (size_t i = 0; i < list->count; i++) visit(context, list->items[i]);
}

/* Visits what's directly inside "expr", in the order it runs. Some of it may be NULL. */
void expr_each_child(const Expr *expr, void (*visit)(void *context, const Expr *child), void *context) {
    switch (expr->kind) {
        case EXPR_UNARY:        visit(context, expr->as.unary.operand); break;
        case EXPR_BINARY:       visit(context, expr->as.binary.left); visit(context, expr->as.binary.right); break;
        case EXPR_CALL:         each_of(&expr->as.call.args, visit, context); break;
        case EXPR_CALL_ADDRESS: visit(context, expr->as.call_address.target); each_of(&expr->as.call_address.args, visit, context); break;
        case EXPR_BYTES:
            for (size_t i = 0; i < expr->as.bytes.items.count; i++) {
                visit(context, expr->as.bytes.sizes[i]);
                visit(context, expr->as.bytes.items.items[i]);
            }
            break;
        case EXPR_MATCH:        visit(context, expr->as.match.value); visit(context, expr->as.match.pattern); break;
        case EXPR_LIST: case EXPR_MAP: case EXPR_JOIN: each_of(&expr->as.collection.items, visit, context); break;
        case EXPR_TRY:          visit(context, expr->as.try_expr.body); visit(context, expr->as.try_expr.rescue); break;
        case EXPR_RETURN:       visit(context, expr->as.return_expr.value); break;
        case EXPR_IF:
            visit(context, expr->as.if_expr.cond);
            visit(context, expr->as.if_expr.then_branch);
            visit(context, expr->as.if_expr.else_branch);
            break;
        case EXPR_COND:
            for (size_t i = 0; i < expr->as.cond_expr.count; i++) {
                visit(context, expr->as.cond_expr.clauses[i].test);
                visit(context, expr->as.cond_expr.clauses[i].body);
            }
            break;
        case EXPR_CASE:
            visit(context, expr->as.case_expr.subject);
            for (size_t i = 0; i < expr->as.case_expr.count; i++) {
                visit(context, expr->as.case_expr.clauses[i].pattern);
                visit(context, expr->as.case_expr.clauses[i].guard);
                visit(context, expr->as.case_expr.clauses[i].body);
            }
            break;
        case EXPR_WHILE:        visit(context, expr->as.while_expr.cond); visit(context, expr->as.while_expr.body); break;
        case EXPR_FOR:          visit(context, expr->as.for_expr.list); visit(context, expr->as.for_expr.body); break;
        case EXPR_ONCE:         visit(context, expr->as.once_expr.body); break;
        case EXPR_ATTR_SET:     visit(context, expr->as.attr_set.value); break;
        case EXPR_ASSIGN:       visit(context, expr->as.assign.value); break;
        case EXPR_BLOCK:        each_of(&expr->as.block.stmts, visit, context); break;
        case EXPR_ALTER: case EXPR_CLAUSE_PREPEND: case EXPR_FUNC:
            for (int i = 0; i < expr->as.alter_expr.param_count; i++) visit(context, expr->as.alter_expr.patterns[i]);
            visit(context, expr->as.alter_expr.guard);
            visit(context, expr->as.alter_expr.body);
            break;
        case EXPR_BAKE:         visit(context, expr->as.bake_expr.inner); break;
        case EXPR_INT: case EXPR_FLOAT: case EXPR_ATOM: case EXPR_STRING: case EXPR_VAR: case EXPR_ATTR: case EXPR_BREAK: case EXPR_CONTINUE: break;
    }
}

/* The names a func has by itself: its parameters, and what the first lines of its body set before anything reads it.
 * A name it reads and may also set later still comes from outside, if there's one there. */
typedef struct OwnNames {
    ExprList own;                        /* EXPR_VAR, not owned */
    const char **assigned;               /* the names themselves are in the tree. A list that grows, and not a fixed array: a func in a func in
                                          * a func has one of these structs on the stack for each */
    size_t assigned_count, assigned_capacity;
    void (*visit)(void *context, const char *name);
    void *context;
} OwnNames;

/* Notes each name in a pattern as one of the function's own. */
static void collect_names(void *context, const Expr *expr) {
    if (!expr) return;
    OwnNames *names = context;
    /* An ExprList holds nodes that may be changed, and this one may not. The cast takes the const away, which is only right because
     * everybody who uses "own" only reads it. By way of uintptr_t, a number, it's clear that it's meant. */
    if (expr->kind == EXPR_VAR) expr_list_push(&names->own, (Expr *)(uintptr_t)expr);
    else if (expr->kind == EXPR_BYTES) each_of(&expr->as.bytes.items, collect_names, context);
    else if (expr->kind == EXPR_LIST || expr->kind == EXPR_BINARY) expr_each_child(expr, collect_names, context);
}

/* Calls "visit" for each name that a pattern gives a value to. _ isn't one of them: it means "anything, I don't need it". */
void pattern_visit_names(const Expr *pattern, void (*visit)(void *context, const char *name, bool is_rest), void *context) {
    if (pattern->kind == EXPR_VAR) {
        if (strcmp(pattern->as.var.name, "_") != 0) visit(context, pattern->as.var.name, false);
    } else if (pattern->kind == EXPR_BYTES) {
        for (size_t i = 0; i < pattern->as.bytes.items.count; i++) pattern_visit_names(pattern->as.bytes.items.items[i], visit, context);
    } else if (pattern->kind == EXPR_LIST) {
        for (size_t i = 0; i < pattern->as.collection.items.count; i++) pattern_visit_names(pattern->as.collection.items.items[i], visit, context);
    } else if (pattern->kind == EXPR_BINARY) {   /* first | rest */
        pattern_visit_names(pattern->as.binary.left, visit, context);
        const char *rest = pattern->as.binary.right->as.var.name;
        if (strcmp(rest, "_") != 0) visit(context, rest, true);
    }
}

/* ---------- Names in modules ---------- */

/* "Shop.Tax.add" is in the module "Shop.Tax": everything before the last point. false if there's no module. */
bool module_of(const char *full_name, char *module, size_t size) {
    const char *dot = strrchr(full_name, '.');
    /* The difference between two addresses has a sign in C, and size has none. The dot is never before the name, so the cast is safe. */
    if (!dot || (size_t)(dot - full_name) >= size) return false;
    memcpy(module, full_name, (size_t)(dot - full_name));
    module[dot - full_name] = '\0';
    return true;
}

/* What resolve_in needs to know. expr_each_child passes on one address (its context), so three things have to be in one struct. */
typedef struct { const char *module; NameExists exists; void *context; } Resolve;

/* Inside a module, add(1) can mean the module's own add. This looks for a name in the module first, then in the one around it, and writes the
 * full name into the tree when there is one. char **name: the address of the pointer in the node, because the node gets another text. */
static void resolve_name(const Resolve *in, char **name, int arity, int line) {
    char module[EDIT_MAX_NAME], full[EDIT_MAX_NAME * 2];
    snprintf(module, sizeof(module), "%s", in->module);
    do {
        snprintf(full, sizeof(full), "%s.%s", module, *name);
        if (strlen(full) >= EDIT_MAX_NAME || !in->exists(in->context, full, *name, arity, line)) continue;
        free(*name);
        *name = copy_string(full);
        return;
    } while (module_of(module, module, sizeof(module)));
}

/* Does that for one node, then for everything below it. */
static void resolve_in(void *context, const Expr *child) {
    if (!child) return;
    const Resolve *in = context;
    /* expr_each_child promises not to change anything, so it hands out const nodes. But this tree came in through expr_resolve_names, as
     * one that may be changed: only because of that it's right to take the const away. */
    Expr *expr = (Expr *)(uintptr_t)child;
    if (expr->kind == EXPR_CALL) resolve_name(in, &expr->as.call.callee, (int)expr->as.call.args.count, expr->line);
    else if (expr->kind == EXPR_ALTER || expr->kind == EXPR_CLAUSE_PREPEND) resolve_name(in, &expr->as.alter_expr.target_name, expr->as.alter_expr.param_count, expr->line);
    else if (expr->kind == EXPR_ATTR) resolve_name(in, &expr->as.string_value, -1, expr->line);
    else if (expr->kind == EXPR_ATTR_SET) resolve_name(in, &expr->as.attr_set.name, -1, expr->line);
    expr_each_child(expr, resolve_in, context);
}

/* Finds out which names in a tree belong to its module. "exists" says whether a full name is there; the caller knows that, the tree doesn't. */
void expr_resolve_names(Expr *expr, const char *module, NameExists exists, void *context) {
    resolve_in(&(Resolve){ module, exists, context }, expr);
}

/* The same for a whole function: each clause, with its guard. */
void fndef_resolve_names(FnDef *fn, NameExists exists, void *context) {
    char module[EDIT_MAX_NAME];
    if (!module_of(fn->name, module, sizeof(module))) return;
    for (size_t i = 0; i < fn->clause_count; i++) {
        expr_resolve_names(fn->clauses[i].guard, module, exists, context);
        expr_resolve_names(fn->clauses[i].body, module, exists, context);
    }
}

/* Calls visit for a name, unless the func gave it a value itself. */
static void outside_name(void *context, const char *name) {
    OwnNames *names = context;
    if (strcmp(name, "_") == 0 || is_special_name(name)) return;
    for (size_t i = 0; i < names->own.count; i++) if (strcmp(names->own.items[i]->as.var.name, name) == 0) return;
    for (size_t i = 0; i < names->assigned_count; i++) if (strcmp(names->assigned[i], name) == 0) return;
    names->visit(names->context, name);
}

/* Goes through what a func reads. A func inside it counts too: what that one needs from outside, this one must have. */
static void visit_names_read(void *context, const Expr *expr) {
    if (!expr) return;
    if (expr->kind == EXPR_VAR) outside_name(context, expr->as.var.name);
    else if (expr->kind == EXPR_FUNC) expr_visit_outside_names(expr, outside_name, context);
    else if (expr->kind == EXPR_ALTER || expr->kind == EXPR_CLAUSE_PREPEND) {   /* only what bake(...) works out runs here */
        Expr *bakes[EDIT_MAX_BAKES];
        int count = 0;
        expr_collect_bakes(expr->as.alter_expr.guard, bakes, &count, EDIT_MAX_BAKES);
        expr_collect_bakes(expr->as.alter_expr.body, bakes, &count, EDIT_MAX_BAKES);
        for (int i = 0; i < count; i++) visit_names_read(context, bakes[i]);
    } else expr_each_child(expr, visit_names_read, context);
}

/* Which variables does a func use that aren't its own? Those are copied into it when it's made (a "closure"). It goes line by line, because a
 * name is the func's own only after the line that gives it a value. */
void expr_visit_outside_names(const Expr *func, void (*visit)(void *context, const char *name), void *context) {
    OwnNames names = { .visit = visit, .context = context };
    for (int i = 0; i < func->as.alter_expr.param_count; i++) collect_names(&names, func->as.alter_expr.patterns[i]);
    visit_names_read(&names, func->as.alter_expr.guard);
    const Expr *body = func->as.alter_expr.body;
    bool block = body->kind == EXPR_BLOCK;
    for (size_t i = 0; i < (block ? body->as.block.stmts.count : 1); i++) {
        const Expr *line = block ? body->as.block.stmts.items[i] : body;
        visit_names_read(&names, line);
        if (line->kind == EXPR_ASSIGN) {
            if (names.assigned_count == names.assigned_capacity) {
                names.assigned_capacity = names.assigned_capacity ? names.assigned_capacity * 2 : 8;
                names.assigned = realloc(names.assigned, names.assigned_capacity * sizeof(*names.assigned));
                if (!names.assigned) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
            }
            names.assigned[names.assigned_count++] = line->as.assign.name;
        } else if (line->kind == EXPR_MATCH) collect_names(&names, line->as.match.pattern);
    }
    free(names.own.items);
    free(names.assigned);
}

/* Makes an ordinary function of a func ... end, so that the code generator needs only one way to make functions. */
FnDef *fndef_from_func(const Expr *func, const char *file, const char *path) {
    FnDef *fn = calloc(1, sizeof(FnDef));
    FnClause *clause = calloc(1, sizeof(FnClause));
    if (!fn || !clause) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    fn->name = copy_string(func->as.alter_expr.target_name);
    fn->file = file;
    fn->path = path;
    fn->is_func = true;
    fn->param_count = clause->param_count = func->as.alter_expr.param_count;
    for (int i = 0; i < clause->param_count; i++) clause->patterns[i] = expr_clone(func->as.alter_expr.patterns[i]);
    clause->guard = expr_clone(func->as.alter_expr.guard);
    clause->body = expr_clone(func->as.alter_expr.body);
    fn->clauses = clause;
    fn->clause_count = fn->clause_capacity = 1;
    return fn;
}

/* A visitor and its context, packed into one, because pattern_visit_names passes on only one address. */
typedef struct { AssignVisitor visit; void *context; } VisitAssigned;
/* Passes a name of a pattern on to a visitor that doesn't want to know whether it's a rest. */
static void visit_assigned(void *context, const char *name, bool is_rest) {
    (void)is_rest;
    const VisitAssigned *to = context;
    to->visit(to->context, name);
}

/* Calls "visit" for each variable that gets a value somewhere below this node. The code generator needs this list to know how much room a
 * function's variables take on the stack. */
void expr_visit_assigns(const Expr *expr, AssignVisitor visit, void *context) {
    if (!expr) return;
    switch (expr->kind) {
        case EXPR_ASSIGN:
            expr_visit_assigns(expr->as.assign.value, visit, context);
            visit(context, expr->as.assign.name);
            break;
        /* The rest have no name of their own to report, only children. */
        case EXPR_UNARY:    expr_visit_assigns(expr->as.unary.operand, visit, context); break;
        case EXPR_BINARY:
            expr_visit_assigns(expr->as.binary.left, visit, context);
            expr_visit_assigns(expr->as.binary.right, visit, context);
            break;
        case EXPR_CALL:
            for (size_t i = 0; i < expr->as.call.args.count; i++) expr_visit_assigns(expr->as.call.args.items[i], visit, context);
            break;
        case EXPR_CALL_ADDRESS:
            expr_visit_assigns(expr->as.call_address.target, visit, context);
            for (size_t i = 0; i < expr->as.call_address.args.count; i++) expr_visit_assigns(expr->as.call_address.args.items[i], visit, context);
            break;
        case EXPR_BYTES:
            for (size_t i = 0; i < expr->as.bytes.items.count; i++) expr_visit_assigns(expr->as.bytes.items.items[i], visit, context);
            break;
        case EXPR_MATCH:
            expr_visit_assigns(expr->as.match.value, visit, context);
            pattern_visit_names(expr->as.match.pattern, visit_assigned, &(VisitAssigned){ visit, context });
            break;
        case EXPR_RETURN:   expr_visit_assigns(expr->as.return_expr.value, visit, context); break;
        case EXPR_IF:
            expr_visit_assigns(expr->as.if_expr.cond, visit, context);
            expr_visit_assigns(expr->as.if_expr.then_branch, visit, context);
            expr_visit_assigns(expr->as.if_expr.else_branch, visit, context);
            break;
        case EXPR_COND:
            for (size_t i = 0; i < expr->as.cond_expr.count; i++) expr_visit_assigns(expr->as.cond_expr.clauses[i].test, visit, context);
            break;
        case EXPR_CASE:     expr_visit_assigns(expr->as.case_expr.subject, visit, context); break;
        case EXPR_FOR:
            expr_visit_assigns(expr->as.for_expr.list, visit, context);
            if (strcmp(expr->as.for_expr.name, "_") != 0) visit(context, expr->as.for_expr.name);
            if (expr->as.for_expr.value_name && strcmp(expr->as.for_expr.value_name, "_") != 0) visit(context, expr->as.for_expr.value_name);
            expr_visit_assigns(expr->as.for_expr.body, visit, context);
            break;
        case EXPR_WHILE:
            expr_visit_assigns(expr->as.while_expr.cond, visit, context);
            expr_visit_assigns(expr->as.while_expr.body, visit, context);
            break;
        case EXPR_ONCE:     expr_visit_assigns(expr->as.once_expr.body, visit, context); break;
        case EXPR_LIST:
        case EXPR_MAP:
        case EXPR_JOIN:
            for (size_t index = 0; index < expr->as.collection.items.count; index++) expr_visit_assigns(expr->as.collection.items.items[index], visit, context);
            break;
        case EXPR_TRY:
            expr_visit_assigns(expr->as.try_expr.body, visit, context);
            if (expr->as.try_expr.name) visit(context, expr->as.try_expr.name);
            expr_visit_assigns(expr->as.try_expr.rescue, visit, context);
            break;
        case EXPR_ATTR_SET: expr_visit_assigns(expr->as.attr_set.value, visit, context); break;
        case EXPR_BLOCK:
            for (size_t i = 0; i < expr->as.block.stmts.count; i++) expr_visit_assigns(expr->as.block.stmts.items[i], visit, context);
            break;
        case EXPR_ALTER:
        case EXPR_CLAUSE_PREPEND: {
            /* the template runs later, as another function; only what bake(...) works out runs here */
            Expr *bakes[EDIT_MAX_BAKES];
            int count = 0;
            for (int i = 0; i < expr->as.alter_expr.param_count; i++) expr_collect_bakes(expr->as.alter_expr.patterns[i], bakes, &count, EDIT_MAX_BAKES);
            expr_collect_bakes(expr->as.alter_expr.guard, bakes, &count, EDIT_MAX_BAKES);
            expr_collect_bakes(expr->as.alter_expr.body, bakes, &count, EDIT_MAX_BAKES);
            for (int i = 0; i < count && i < EDIT_MAX_BAKES; i++) expr_visit_assigns(bakes[i], visit, context);
            break;
        }
        case EXPR_BAKE:     expr_visit_assigns(expr->as.bake_expr.inner, visit, context); break;
        case EXPR_INT: case EXPR_FLOAT: case EXPR_ATOM: case EXPR_STRING: case EXPR_VAR: case EXPR_ATTR: case EXPR_BREAK: case EXPR_CONTINUE: break;
        case EXPR_FUNC: break;   /* runs later, with variables of its own */
    }
}

/* Renames a variable in a whole function, its parameters included, and says how many places changed. "was_alterable_out" (it can be NULL) says
 * whether it's a parameter marked as alterable. */
int fndef_rename_var(FnDef *fn, const char *old_name, const char *new_name, bool *was_alterable_out) {
    if (!fn) return 0;
    bool found_alterable = false;
    int changes = 0;
    for (size_t c = 0; c < fn->clause_count; c++) {
        FnClause *clause = &fn->clauses[c];
        for (int p = 0; p < clause->param_count; p++) {
            if (clause->patterns[p]->kind == EXPR_VAR &&
                strcmp(clause->patterns[p]->as.var.name, old_name) == 0 &&
                clause->patterns[p]->as.var.is_alterable) {
                found_alterable = true;
            }
            changes += expr_rename_var(clause->patterns[p], old_name, new_name);
        }
        changes += expr_rename_var(clause->guard, old_name, new_name);
        changes += expr_rename_var(clause->body, old_name, new_name);
    }
    for (size_t i = 0; i < fn->captures.count; i++) changes += expr_rename_var(fn->captures.items[i], old_name, new_name);
    if (was_alterable_out) *was_alterable_out = found_alterable;
    return changes;
}

/* A short name for messages: "add/2 (money.edit)". 2 is the number of parameters. */
void fndef_describe(const FnDef *fn, char *buffer, size_t size) {
    if (!fn->file) { snprintf(buffer, size, "%s/%d", fn->name, fn->param_count); return; }
    const char *slash = strrchr(fn->file, '/');
    snprintf(buffer, size, "%s/%d (%.60s)", fn->name, fn->param_count, slash ? slash + 1 : fn->file);
}

/* A complete copy of a function. Every change to running code starts with one: the old version stays as it was, so it's still there to go back
 * to. */
FnDef *fndef_clone(const FnDef *fn) {
    if (!fn) return NULL;
    FnDef *copy = calloc(1, sizeof(FnDef));
    if (!copy) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    copy->name = copy_string(fn->name);
    copy->file = fn->file;
    copy->path = fn->path;
    copy->is_cell = fn->is_cell;
    copy->is_func = fn->is_func;
    copy->source_missing = fn->source_missing;
    for (size_t i = 0; i < fn->captures.count; i++) expr_list_push(&copy->captures, expr_clone(fn->captures.items[i]));
    copy->param_count = fn->param_count;
    copy->clause_count = fn->clause_count;
    copy->clause_capacity = fn->clause_count;
    copy->clauses = calloc(copy->clause_count ? copy->clause_count : 1, sizeof(FnClause));
    for (size_t i = 0; i < fn->clause_count; i++) {
        copy->clauses[i].param_count = fn->clauses[i].param_count;
        for (int p = 0; p < fn->clauses[i].param_count; p++) {
            copy->clauses[i].patterns[p] = expr_clone(fn->clauses[i].patterns[p]);
        }
        copy->clauses[i].guard = expr_clone(fn->clauses[i].guard);
        copy->clauses[i].body = expr_clone(fn->clauses[i].body);
    }
    return copy;
}

/* Frees a function and all its trees. "file" and "path" belong to the runtime and stay. */
void fndef_free(FnDef *fn) {
    if (!fn) return;
    free(fn->name);
    for (size_t i = 0; i < fn->clause_count; i++) {
        for (int p = 0; p < fn->clauses[i].param_count; p++) {
            expr_free(fn->clauses[i].patterns[p]);
        }
        expr_free(fn->clauses[i].guard);
        expr_free(fn->clauses[i].body);
    }
    free(fn->clauses);
    for (size_t i = 0; i < fn->captures.count; i++) expr_free(fn->captures.items[i]);
    free(fn->captures.items);
    free(fn);
}

/* Adds "def name(...)" to a program. If the function is there already with as many parameters, this becomes one more clause of it; they're tried
 * from top to bottom when it's called. */
void program_add_clause(Program *program, const char *name, bool is_cell, FnClause clause) {
    FnDef *target = NULL;
    for (size_t index = 0; index < program->def_count; index++) {
        /* functions are keyed by name and arity: f/1 and f/2 are different functions */
        if (strcmp(program->defs[index]->name, name) == 0 && program->defs[index]->param_count == clause.param_count) {
            target = program->defs[index];
            break;
        }
    }
    if (!target) {
        target = calloc(1, sizeof(FnDef));
        if (!target) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        target->name = copy_string(name);
        target->is_cell = is_cell;
        target->param_count = clause.param_count;
        if (program->def_count == program->def_capacity) {
            size_t next = program->def_capacity ? program->def_capacity * 2 : 8;
            program->defs = realloc(program->defs, next * sizeof(FnDef *));
            if (!program->defs) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
            program->def_capacity = next;
        }
        program->defs[program->def_count++] = target;
    } else if (is_cell) {
        target->is_cell = true;
    }

    if (target->clause_count == target->clause_capacity) {
        size_t next = target->clause_capacity ? target->clause_capacity * 2 : 4;
        target->clauses = realloc(target->clauses, next * sizeof(FnClause));
        if (!target->clauses) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        target->clause_capacity = next;
    }
    target->clauses[target->clause_count++] = clause;
}

/* Frees everything that parsing a file made. */
void program_free(Program *program) {
    for (size_t index = 0; index < program->def_count; index++) {
        fndef_free(program->defs[index]);
    }
    free(program->defs);
    for (size_t index = 0; index < program->top_stmts.count; index++) {
        expr_free(program->top_stmts.items[index]);
    }
    free(program->top_stmts.items);
    memset(program, 0, sizeof(*program));
}

/* The sign of an operator, as it's written in a program: for printing code and for messages. */
const char *op_symbol(OpKind op) {
    switch (op) {
        case OP_PLUS:    return "+";
        case OP_MINUS:   return "-";
        case OP_CONCAT:  return "<>";
        case OP_STAR:    return "*";
        case OP_SLASH:   return "/";
        case OP_PERCENT: return "%";
        case OP_AMP:     return "&";
        case OP_BAR:     return "|";
        case OP_CARET:   return "^";
        case OP_SHL:     return "<<";
        case OP_SHR:     return ">>";
        case OP_USHR:    return ">>>";
        case OP_EQ:      return "==";
        case OP_NEQ:     return "!=";
        case OP_LT:      return "<";
        case OP_LE:      return "<=";
        case OP_GT:      return ">";
        case OP_GE:      return ">=";
        case OP_AND:     return "and";
        case OP_OR:      return "or";
        case OP_NOT:     return "not";
        case OP_FLOAT_PLUS:  return "+.";
        case OP_FLOAT_MINUS: return "-.";
        case OP_FLOAT_STAR:  return "*.";
        case OP_FLOAT_SLASH: return "/.";
        case OP_FLOAT_EQ:    return "==.";
        case OP_FLOAT_NEQ:   return "!=.";
        case OP_FLOAT_LT:    return "<.";
        case OP_FLOAT_LE:    return "<=.";
        case OP_FLOAT_GT:    return ">.";
        case OP_FLOAT_GE:    return ">=.";
        case OP_REST:        return "|";
        default:         return "?";
    }
}

/* Turns a function back into text, for source(:name). It prints into memory instead of a file (open_memstream). The caller frees the text. */
char *syntax_fndef_to_string(const SyntaxFrontend *syntax, const FnDef *fn) {
    char *buffer = NULL;
    size_t length = 0;   /* nobody reads it here, but open_memstream wants an address for it */
    FILE *stream = open_memstream(&buffer, &length);   /* both get their last value from fclose: the memory can move until then */
    if (!stream) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    (syntax ? syntax : &SYNTAX_ELIXIR)->print_fndef(stream, fn);
    fclose(stream);
    return buffer;
}
