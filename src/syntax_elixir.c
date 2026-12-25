#include "edit.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Elixir-like syntax frontend for Edit (lexer, parser, and source printer).
 * ============================================================================ */

typedef enum {
    ETOKEN_EOF = 0,
    ETOKEN_NEWLINE,
    ETOKEN_INT,
    ETOKEN_IDENT,
    ETOKEN_ATOM,
    ETOKEN_STRING,
    ETOKEN_INTERP,

    ETOKEN_DEF,
    ETOKEN_DEFMODULE,
    ETOKEN_DO,
    ETOKEN_DO_KW,
    ETOKEN_ELSE_KW,
    ETOKEN_END,
    ETOKEN_IF,
    ETOKEN_UNLESS,
    ETOKEN_ELSE,
    ETOKEN_COND,
    ETOKEN_CASE,
    ETOKEN_WHEN,
    ETOKEN_WHILE,
    ETOKEN_ONCE,
    ETOKEN_ALTER,
    ETOKEN_UNQUOTE,
    ETOKEN_AND,
    ETOKEN_OR,
    ETOKEN_NOT,
    ETOKEN_TRUE,
    ETOKEN_FALSE,
    ETOKEN_NIL,

    ETOKEN_LPAREN,
    ETOKEN_RPAREN,
    ETOKEN_COMMA,
    ETOKEN_AT,
    ETOKEN_ARROW,
    ETOKEN_PIPE,
    ETOKEN_CONCAT,
    ETOKEN_ASSIGN,
    ETOKEN_PLUS,
    ETOKEN_MINUS,
    ETOKEN_STAR,
    ETOKEN_SLASH,
    ETOKEN_PERCENT,
    ETOKEN_AMP,
    ETOKEN_BAR,
    ETOKEN_CARET,
    ETOKEN_SHL,
    ETOKEN_SHR,
    ETOKEN_USHR,
    ETOKEN_EQ,
    ETOKEN_NEQ,
    ETOKEN_LT,
    ETOKEN_LE,
    ETOKEN_GT,
    ETOKEN_GE,
    ETOKEN_BANG
} ExTokenKind;

typedef struct {
    ExTokenKind kind;
    int64_t   int_value;
    char     *text;
    int       line;
    int       column;
} ExToken;

typedef struct {
    ExToken *items;
    size_t count;
    size_t capacity;
} ExTokenList;

static void etoken_push(ExTokenList *list, ExToken token) {
    if (list->count == list->capacity) {
        size_t next = list->capacity ? list->capacity * 2 : 64;
        list->items = realloc(list->items, next * sizeof(ExToken));
        list->capacity = next;
    }
    list->items[list->count++] = token;
}

static void etoken_free(ExTokenList *list) {
    for (size_t i = 0; i < list->count; i++) free(list->items[i].text);
    free(list->items);
    memset(list, 0, sizeof(*list));
}

static bool ex_id_start(char ch) { return isalpha((unsigned char)ch) || ch == '_'; }
static bool ex_id_cont(char ch)  { return isalnum((unsigned char)ch) || ch == '_'; }

static ExTokenKind ex_keyword(const char *word, size_t length) {
    if (length == 3 && memcmp(word, "def", 3) == 0)       return ETOKEN_DEF;
    if (length == 9 && memcmp(word, "defmodule", 9) == 0) return ETOKEN_DEFMODULE;
    if (length == 2 && memcmp(word, "do", 2) == 0)        return ETOKEN_DO;
    if (length == 3 && memcmp(word, "end", 3) == 0)       return ETOKEN_END;
    if (length == 2 && memcmp(word, "if", 2) == 0)        return ETOKEN_IF;
    if (length == 6 && memcmp(word, "unless", 6) == 0)    return ETOKEN_UNLESS;
    if (length == 4 && memcmp(word, "else", 4) == 0)      return ETOKEN_ELSE;
    if (length == 4 && memcmp(word, "cond", 4) == 0)      return ETOKEN_COND;
    if (length == 4 && memcmp(word, "case", 4) == 0)      return ETOKEN_CASE;
    if (length == 4 && memcmp(word, "when", 4) == 0)      return ETOKEN_WHEN;
    if (length == 5 && memcmp(word, "while", 5) == 0)     return ETOKEN_WHILE;
    if (length == 4 && memcmp(word, "once", 4) == 0)      return ETOKEN_ONCE;
    if (length == 5 && memcmp(word, "alter", 5) == 0)     return ETOKEN_ALTER;
    if (length == 7 && memcmp(word, "unquote", 7) == 0)   return ETOKEN_UNQUOTE;
    if (length == 4 && memcmp(word, "bake", 4) == 0)      return ETOKEN_UNQUOTE;
    if (length == 3 && memcmp(word, "and", 3) == 0)       return ETOKEN_AND;
    if (length == 2 && memcmp(word, "or", 2) == 0)        return ETOKEN_OR;
    if (length == 3 && memcmp(word, "not", 3) == 0)       return ETOKEN_NOT;
    if (length == 4 && memcmp(word, "true", 4) == 0)      return ETOKEN_TRUE;
    if (length == 5 && memcmp(word, "false", 5) == 0)     return ETOKEN_FALSE;
    if (length == 3 && memcmp(word, "nil", 3) == 0)       return ETOKEN_NIL;
    return ETOKEN_IDENT;
}

static bool elixir_tokenize(const char *source, ExTokenList *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    int line = 1;
    int column = 1;
    size_t index = 0;

    while (source[index] != '\0') {
        char ch = source[index];
        if (ch == ' ' || ch == '\t' || ch == '\r') { index++; column++; continue; }
        if (ch == '#') {
            while (source[index] != '\0' && source[index] != '\n') { index++; column++; }
            continue;
        }
        if (ch == '\n' || ch == ';') {
            etoken_push(out, (ExToken){ .kind = ETOKEN_NEWLINE, .line = line, .column = column });
            index++;
            if (ch == '\n') { line++; column = 1; } else { column++; }
            continue;
        }
        if (isdigit((unsigned char)ch)) {
            int start_column = column;
            uint64_t value = 0;
            int base = 10;
            if (ch == '0' && (source[index + 1] == 'x' || source[index + 1] == 'X')) { base = 16; index += 2; column += 2; }
            else if (ch == '0' && (source[index + 1] == 'b' || source[index + 1] == 'B')) { base = 2; index += 2; column += 2; }
            bool got = false;
            while (source[index] != '\0') {
                char d = source[index];
                if (d == '_') { index++; column++; continue; }
                int dig = -1;
                if (d >= '0' && d <= '9') dig = d - '0';
                else if (d >= 'a' && d <= 'f') dig = 10 + (d - 'a');
                else if (d >= 'A' && d <= 'F') dig = 10 + (d - 'A');
                if (dig < 0 || dig >= base) break;
                got = true;
                value = value * (uint64_t)base + (uint64_t)dig;
                index++; column++;
            }
            if (!got) {
                snprintf(error, error_size, "line %d:%d: invalid number literal", line, start_column);
                etoken_free(out); return false;
            }
            etoken_push(out, (ExToken){ .kind = ETOKEN_INT, .int_value = (int64_t)value, .line = line, .column = start_column });
            continue;
        }
        if (ch == ':') {
            int start_column = column;
            index++; column++;
            if (!ex_id_start(source[index])) {
                snprintf(error, error_size, "line %d:%d: expected identifier after ':'", line, start_column);
                etoken_free(out); return false;
            }
            size_t start = index;
            while (ex_id_cont(source[index])) { index++; column++; }
            if (source[index] == '?' || source[index] == '!') { index++; column++; }
            /* :f/2 (no spaces) names the f with 2 parameters, for revert, patch_hex, inspect_asm, ... */
            if (source[index] == '/' && isdigit((unsigned char)source[index + 1]) && !ex_id_cont(source[index + 2])) { index += 2; column += 2; }
            etoken_push(out, (ExToken){ .kind = ETOKEN_ATOM, .text = copy_string_part(source + start, index - start), .line = line, .column = start_column });
            continue;
        }
        if (ch == '"') {
            int start_column = column;
            int start_line = line;
            size_t raw_start = index + 1;
            index++; column++;
            bool has_interp = false;
            size_t capacity = 32;
            size_t length = 0;
            char *buffer = malloc(capacity);

            while (source[index] != '\0' && source[index] != '"') {
                if (source[index] == '#' && source[index + 1] == '{') {
                    has_interp = true;
                    int depth = 1;
                    index += 2; column += 2;
                    while (source[index] != '\0' && depth > 0) {
                        if (source[index] == '{') depth++;
                        else if (source[index] == '}') depth--;
                        else if (source[index] == '\n') { line++; column = 0; }
                        index++; column++;
                    }
                    if (depth > 0) {
                        free(buffer);
                        snprintf(error, error_size, "line %d:%d: unterminated '#{' in string", start_line, start_column);
                        etoken_free(out); return false;
                    }
                    continue;
                }
                char current = source[index++];
                column++;
                if (current == '\\' && source[index] != '\0') {
                    char escape = source[index++];
                    column++;
                    switch (escape) {
                        case 'n': current = '\n'; break; case 't': current = '\t'; break;
                        case 'r': current = '\r'; break; case '\\': current = '\\'; break;
                        case '"': current = '"';  break; case '#': current = '#';  break;
                        default:  current = escape;  break;
                    }
                } else if (current == '\n') { line++; column = 1; }
                if (length + 1 >= capacity) { capacity *= 2; buffer = realloc(buffer, capacity); }
                buffer[length++] = current;
            }
            if (source[index] != '"') {
                free(buffer);
                snprintf(error, error_size, "line %d:%d: unterminated string", start_line, start_column);
                etoken_free(out); return false;
            }
            size_t raw_end = index;
            index++; column++;
            if (has_interp) {
                free(buffer);
                etoken_push(out, (ExToken){ .kind = ETOKEN_INTERP, .text = copy_string_part(source + raw_start, raw_end - raw_start), .line = start_line, .column = start_column });
            } else {
                buffer[length] = '\0';
                etoken_push(out, (ExToken){ .kind = ETOKEN_STRING, .text = buffer, .line = start_line, .column = start_column });
            }
            continue;
        }
        if (ex_id_start(ch)) {
            int start_column = column;
            size_t start = index;
            while (ex_id_cont(source[index])) { index++; column++; }
            if (source[index] == '?' || (source[index] == '!' && source[index + 1] != '=')) { index++; column++; }
            size_t length = index - start;
            if (source[index] == ':' && source[index + 1] != ':') {
                if (length == 2 && memcmp(source + start, "do", 2) == 0) {
                    index++; column++;
                    etoken_push(out, (ExToken){ .kind = ETOKEN_DO_KW, .line = line, .column = start_column });
                    continue;
                }
                if (length == 4 && memcmp(source + start, "else", 4) == 0) {
                    index++; column++;
                    etoken_push(out, (ExToken){ .kind = ETOKEN_ELSE_KW, .line = line, .column = start_column });
                    continue;
                }
            }
            ExTokenKind kind = ex_keyword(source + start, length);
            etoken_push(out, (ExToken){ .kind = kind, .text = (kind == ETOKEN_IDENT) ? copy_string_part(source + start, length) : NULL, .line = line, .column = start_column });
            continue;
        }
        int start_column = column;
        char next = source[index + 1];
        if (ch == '|' && next == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_PIPE,   .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '<' && next == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_CONCAT, .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '-' && next == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_ARROW,  .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '&' && next == '&') { etoken_push(out, (ExToken){ .kind = ETOKEN_AND,    .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '|' && next == '|') { etoken_push(out, (ExToken){ .kind = ETOKEN_OR,     .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '=' && next == '=') { etoken_push(out, (ExToken){ .kind = ETOKEN_EQ,     .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '!' && next == '=') { etoken_push(out, (ExToken){ .kind = ETOKEN_NEQ,    .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '<' && next == '=') { etoken_push(out, (ExToken){ .kind = ETOKEN_LE,     .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '>' && next == '=') { etoken_push(out, (ExToken){ .kind = ETOKEN_GE,     .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '<' && next == '<') { etoken_push(out, (ExToken){ .kind = ETOKEN_SHL,    .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '>' && next == '>' && source[index + 2] == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_USHR, .line = line, .column = start_column }); index += 3; column += 3; continue; }
        if (ch == '>' && next == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_SHR,    .line = line, .column = start_column }); index += 2; column += 2; continue; }

        ExTokenKind single = ETOKEN_EOF;
        switch (ch) {
            case '(': single = ETOKEN_LPAREN;  break;
            case ')': single = ETOKEN_RPAREN;  break;
            case ',': single = ETOKEN_COMMA;   break;
            case '@': single = ETOKEN_AT;      break;
            case '=': single = ETOKEN_ASSIGN;  break;
            case '+': single = ETOKEN_PLUS;    break;
            case '-': single = ETOKEN_MINUS;   break;
            case '*': single = ETOKEN_STAR;    break;
            case '/': single = ETOKEN_SLASH;   break;
            case '%': single = ETOKEN_PERCENT; break;
            case '&': single = ETOKEN_AMP;     break;
            case '|': single = ETOKEN_BAR;     break;
            case '^': single = ETOKEN_CARET;   break;
            case '<': single = ETOKEN_LT;      break;
            case '>': single = ETOKEN_GT;      break;
            case '!': single = ETOKEN_BANG;    break;
            default:
                snprintf(error, error_size, "line %d:%d: unexpected character '%c'", line, start_column, ch);
                etoken_free(out); return false;
        }
        etoken_push(out, (ExToken){ .kind = single, .line = line, .column = start_column });
        index++; column++;
    }
    etoken_push(out, (ExToken){ .kind = ETOKEN_EOF, .line = line, .column = column });
    return true;
}

/* ---------- Elixir Plugin Parser ---------- */

typedef struct {
    const ExTokenList *tokens;
    size_t           pos;
    char            *error;
    size_t           error_size;
    bool             failed;
} ExParser;

static const ExToken *epeek(ExParser *p) { return &p->tokens->items[p->pos]; }
static const ExToken *epeek_at(ExParser *p, size_t ahead) {
    size_t index = p->pos + ahead;
    if (index >= p->tokens->count) index = p->tokens->count - 1;
    return &p->tokens->items[index];
}
static const ExToken *eadvance(ExParser *p) {
    const ExToken *t = epeek(p);
    if (t->kind != ETOKEN_EOF) p->pos++;
    return t;
}
static void eskip_nl(ExParser *p) { while (epeek(p)->kind == ETOKEN_NEWLINE) eadvance(p); }
static void efail(ExParser *p, const char *msg) {
    if (p->failed) return;
    const ExToken *t = epeek(p);
    snprintf(p->error, p->error_size, "line %d:%d: %s", t->line, t->column, msg);
    p->failed = true;
}
static bool eexpect(ExParser *p, ExTokenKind kind, const char *msg) {
    if (epeek(p)->kind != kind) { efail(p, msg); return false; }
    eadvance(p); return true;
}

static Expr *eparse_expr(ExParser *p);

static bool eclause_arrow_ahead(ExParser *p) {
    int paren = 0;
    for (size_t k = p->pos; k < p->tokens->count; k++) {
        ExTokenKind token_kind = p->tokens->items[k].kind;
        if (token_kind == ETOKEN_EOF || token_kind == ETOKEN_NEWLINE || token_kind == ETOKEN_END) return false;
        if (token_kind == ETOKEN_LPAREN) paren++;
        else if (token_kind == ETOKEN_RPAREN && paren > 0) paren--;
        else if (token_kind == ETOKEN_ARROW && paren == 0) return true;
    }
    return false;
}

static Expr *eparse_block_until(ExParser *p, ExTokenKind stop1, ExTokenKind stop2, bool stop_on_arrow) {
    Expr *block = expr_new(EXPR_BLOCK, epeek(p)->line);
    eskip_nl(p);
    while (!p->failed && epeek(p)->kind != ETOKEN_EOF && epeek(p)->kind != stop1 && epeek(p)->kind != stop2) {
        if (stop_on_arrow && block->as.block.stmts.count > 0 && eclause_arrow_ahead(p)) break;
        Expr *stmt = eparse_expr(p);
        if (p->failed) { expr_free(block); return NULL; }
        expr_list_push(&block->as.block.stmts, stmt);
        if (epeek(p)->kind == ETOKEN_NEWLINE) eskip_nl(p);
        else if (epeek(p)->kind != stop1 && epeek(p)->kind != stop2 && epeek(p)->kind != ETOKEN_EOF) {
            efail(p, "expected newline or 'end' after expression");
            expr_free(block); return NULL;
        }
    }
    return block;
}

static Expr *eparse_do_body(ExParser *p) {
    if (epeek(p)->kind == ETOKEN_COMMA && epeek_at(p, 1)->kind == ETOKEN_DO_KW) eadvance(p);
    if (epeek(p)->kind == ETOKEN_DO_KW) {
        const ExToken *t = eadvance(p);
        Expr *one = eparse_expr(p);
        if (p->failed) return NULL;
        Expr *block = expr_new(EXPR_BLOCK, t->line);
        expr_list_push(&block->as.block.stmts, one);
        return block;
    }
    if (!eexpect(p, ETOKEN_DO, "expected 'do' or ', do:'")) return NULL;
    Expr *block = eparse_block_until(p, ETOKEN_END, ETOKEN_END, false);
    if (p->failed || !eexpect(p, ETOKEN_END, "expected 'end'")) { expr_free(block); return NULL; }
    return block;
}

static Expr *eparse_pattern(ExParser *p) {
    const ExToken *t = epeek(p);
    if (t->kind == ETOKEN_INT) {
        eadvance(p);
        Expr *e = expr_new(EXPR_INT, t->line);
        e->as.int_value = t->int_value;
        return e;
    }
    if (t->kind == ETOKEN_MINUS && epeek_at(p, 1)->kind == ETOKEN_INT) {
        eadvance(p);
        const ExToken *n = eadvance(p);
        Expr *e = expr_new(EXPR_INT, t->line);
        e->as.int_value = -n->int_value;
        return e;
    }
    if (t->kind == ETOKEN_TRUE || t->kind == ETOKEN_FALSE || t->kind == ETOKEN_NIL) {
        eadvance(p);
        Expr *e = expr_new(EXPR_INT, t->line);
        e->as.int_value = (t->kind == ETOKEN_TRUE) ? 1 : 0;
        return e;
    }
    if (t->kind == ETOKEN_STRING) {
        eadvance(p);
        Expr *e = expr_new(EXPR_STRING, t->line);
        e->as.string_value = copy_string(t->text);
        return e;
    }
    if (t->kind == ETOKEN_ATOM) {
        eadvance(p);
        Expr *e = expr_new(EXPR_ATOM, t->line);
        e->as.string_value = copy_string(t->text);
        return e;
    }
    if (t->kind == ETOKEN_IDENT) {
        eadvance(p);
        Expr *e = expr_new(EXPR_VAR, t->line);
        e->as.var.name = copy_string(t->text);
        e->as.var.is_alterable = false;
        return e;
    }
    efail(p, "expected pattern");
    return NULL;
}

static Expr *eparse_interp_string(ExParser *p, const char *raw, int line) {
    Expr *acc = NULL;
    size_t index = 0;
    size_t length = strlen(raw);
    char *buffer = malloc(length + 1);
    size_t buffer_length = 0;

    while (index <= length) {
        if (index == length || (raw[index] == '#' && raw[index + 1] == '{')) {
            if (buffer_length > 0 || (index == length && acc == NULL)) {
                buffer[buffer_length] = '\0';
                Expr *literal = expr_new(EXPR_STRING, line);
                literal->as.string_value = copy_string(buffer);
                buffer_length = 0;
                if (!acc) acc = literal;
                else {
                    Expr *cat = expr_new(EXPR_BINARY, line);
                    cat->as.binary.op = OP_CONCAT;
                    cat->as.binary.left = acc;
                    cat->as.binary.right = literal;
                    acc = cat;
                }
            }
            if (index == length) break;
            index += 2;
            size_t start = index;
            int depth = 1;
            while (index < length && depth > 0) {
                if (raw[index] == '{') depth++;
                else if (raw[index] == '}') depth--;
                if (depth > 0) index++;
            }
            char *inner_source = copy_string_part(raw + start, index - start);
            if (index < length && raw[index] == '}') index++;

            ExTokenList sub_tokens;
            if (!elixir_tokenize(inner_source, &sub_tokens, p->error, p->error_size)) {
                free(inner_source); free(buffer); expr_free(acc);
                p->failed = true; return NULL;
            }
            free(inner_source);

            ExParser sub = { .tokens = &sub_tokens, .pos = 0, .error = p->error, .error_size = p->error_size };
            eskip_nl(&sub);
            Expr *inner = eparse_expr(&sub);
            eskip_nl(&sub);
            if (sub.failed || epeek(&sub)->kind != ETOKEN_EOF) {
                if (!sub.failed) snprintf(p->error, p->error_size, "line %d: invalid expression in #{...}", line);
                etoken_free(&sub_tokens); free(buffer); expr_free(inner); expr_free(acc);
                p->failed = true; return NULL;
            }
            etoken_free(&sub_tokens);

            Expr *to_s = expr_new(EXPR_CALL, line);
            to_s->as.call.callee = copy_string("integer_to_string"); /* words only: #{x} is the number x as text */
            expr_list_push(&to_s->as.call.args, inner);
            if (!acc) acc = to_s;
            else {
                Expr *cat = expr_new(EXPR_BINARY, line);
                cat->as.binary.op = OP_CONCAT;
                cat->as.binary.left = acc;
                cat->as.binary.right = to_s;
                acc = cat;
            }
            continue;
        }
        char current = raw[index++];
        if (current == '\\' && index < length) {
            char escape = raw[index++];
            switch (escape) {
                case 'n': current = '\n'; break; case 't': current = '\t'; break;
                case 'r': current = '\r'; break; case '\\': current = '\\'; break;
                case '"': current = '"';  break; case '#': current = '#';  break;
                default:  current = escape;  break;
            }
        }
        buffer[buffer_length++] = current;
    }
    free(buffer);
    return acc;
}

static Expr *eparse_primary(ExParser *p) {
    const ExToken *t = epeek(p);
    if (t->kind == ETOKEN_INT) {
        eadvance(p);
        Expr *e = expr_new(EXPR_INT, t->line);
        e->as.int_value = t->int_value;
        return e;
    }
    if (t->kind == ETOKEN_TRUE || t->kind == ETOKEN_FALSE || t->kind == ETOKEN_NIL) {
        eadvance(p);
        Expr *e = expr_new(EXPR_INT, t->line);
        e->as.int_value = (t->kind == ETOKEN_TRUE) ? 1 : 0;
        return e;
    }
    if (t->kind == ETOKEN_ATOM) {
        eadvance(p);
        Expr *e = expr_new(EXPR_ATOM, t->line);
        e->as.string_value = copy_string(t->text);
        return e;
    }
    if (t->kind == ETOKEN_STRING) {
        eadvance(p);
        Expr *e = expr_new(EXPR_STRING, t->line);
        e->as.string_value = copy_string(t->text);
        return e;
    }
    if (t->kind == ETOKEN_INTERP) {
        eadvance(p);
        return eparse_interp_string(p, t->text, t->line);
    }
    if (t->kind == ETOKEN_AT) {
        eadvance(p);
        if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "expected attribute name after '@'"); return NULL; }
        Expr *e = expr_new(EXPR_ATTR, t->line);
        e->as.string_value = copy_string(eadvance(p)->text);
        return e;
    }
    if (t->kind == ETOKEN_UNQUOTE) {
        eadvance(p);
        if (!eexpect(p, ETOKEN_LPAREN, "expected '(' after 'unquote'")) return NULL;
        eskip_nl(p);
        Expr *inner = eparse_expr(p);
        if (p->failed) return NULL;
        eskip_nl(p);
        if (!eexpect(p, ETOKEN_RPAREN, "expected ')' after unquote(...)")) { expr_free(inner); return NULL; }
        Expr *e = expr_new(EXPR_BAKE, t->line);
        e->as.bake_expr.inner = inner;
        return e;
    }
    if (t->kind == ETOKEN_IF || t->kind == ETOKEN_UNLESS) {
        bool is_unless = (t->kind == ETOKEN_UNLESS);
        eadvance(p);
        Expr *cond = eparse_expr(p);
        if (p->failed) return NULL;
        if (is_unless) {
            Expr *negated = expr_new(EXPR_UNARY, t->line);
            negated->as.unary.op = OP_NOT;
            negated->as.unary.operand = cond;
            cond = negated;
        }
        if (epeek(p)->kind == ETOKEN_COMMA && epeek_at(p, 1)->kind == ETOKEN_DO_KW) {
            eadvance(p); eadvance(p);
            Expr *then_e = eparse_expr(p);
            if (p->failed) { expr_free(cond); return NULL; }
            Expr *then_b = expr_new(EXPR_BLOCK, t->line);
            expr_list_push(&then_b->as.block.stmts, then_e);
            Expr *else_b = NULL;
            if (epeek(p)->kind == ETOKEN_COMMA && epeek_at(p, 1)->kind == ETOKEN_ELSE_KW) {
                eadvance(p); eadvance(p);
                Expr *else_e = eparse_expr(p);
                if (p->failed) { expr_free(cond); expr_free(then_b); return NULL; }
                else_b = expr_new(EXPR_BLOCK, t->line);
                expr_list_push(&else_b->as.block.stmts, else_e);
            }
            Expr *e = expr_new(EXPR_IF, t->line);
            e->as.if_expr.cond = cond;
            e->as.if_expr.then_branch = then_b;
            e->as.if_expr.else_branch = else_b;
            return e;
        }
        if (!eexpect(p, ETOKEN_DO, "expected 'do'")) { expr_free(cond); return NULL; }
        Expr *then_b = eparse_block_until(p, ETOKEN_ELSE, ETOKEN_END, false);
        if (p->failed) { expr_free(cond); return NULL; }
        Expr *else_b = NULL;
        if (epeek(p)->kind == ETOKEN_ELSE) {
            eadvance(p);
            else_b = eparse_block_until(p, ETOKEN_END, ETOKEN_END, false);
            if (p->failed) { expr_free(cond); expr_free(then_b); return NULL; }
        }
        if (!eexpect(p, ETOKEN_END, "expected 'end'")) { expr_free(cond); expr_free(then_b); expr_free(else_b); return NULL; }
        Expr *e = expr_new(EXPR_IF, t->line);
        e->as.if_expr.cond = cond;
        e->as.if_expr.then_branch = then_b;
        e->as.if_expr.else_branch = else_b;
        return e;
    }
    if (t->kind == ETOKEN_COND) {
        eadvance(p);
        if (!eexpect(p, ETOKEN_DO, "expected 'do' after 'cond'")) return NULL;
        eskip_nl(p);
        Expr *e = expr_new(EXPR_COND, t->line);
        size_t cap = 0;
        while (!p->failed && epeek(p)->kind != ETOKEN_END && epeek(p)->kind != ETOKEN_EOF) {
            Expr *test = eparse_expr(p);
            if (p->failed || !eexpect(p, ETOKEN_ARROW, "expected '->'")) { expr_free(test); expr_free(e); return NULL; }
            Expr *body = eparse_block_until(p, ETOKEN_END, ETOKEN_END, true);
            if (p->failed) { expr_free(test); expr_free(e); return NULL; }
            if (e->as.cond_expr.count == cap) { cap = cap ? cap * 2 : 4; e->as.cond_expr.clauses = realloc(e->as.cond_expr.clauses, cap * sizeof(CondClause)); }
            e->as.cond_expr.clauses[e->as.cond_expr.count++] = (CondClause){ .test = test, .body = body };
            eskip_nl(p);
        }
        if (!eexpect(p, ETOKEN_END, "expected 'end'")) { expr_free(e); return NULL; }
        return e;
    }
    if (t->kind == ETOKEN_CASE) {
        eadvance(p);
        Expr *subj = eparse_expr(p);
        if (p->failed || !eexpect(p, ETOKEN_DO, "expected 'do'")) { expr_free(subj); return NULL; }
        eskip_nl(p);
        Expr *e = expr_new(EXPR_CASE, t->line);
        e->as.case_expr.subject = subj;
        size_t cap = 0;
        while (!p->failed && epeek(p)->kind != ETOKEN_END && epeek(p)->kind != ETOKEN_EOF) {
            Expr *pat = eparse_pattern(p);
            if (p->failed) { expr_free(e); return NULL; }
            Expr *guard = NULL;
            if (epeek(p)->kind == ETOKEN_WHEN) {
                eadvance(p);
                guard = eparse_expr(p);
                if (p->failed) { expr_free(pat); expr_free(e); return NULL; }
            }
            if (!eexpect(p, ETOKEN_ARROW, "expected '->'")) { expr_free(pat); expr_free(guard); expr_free(e); return NULL; }
            Expr *body = eparse_block_until(p, ETOKEN_END, ETOKEN_END, true);
            if (p->failed) { expr_free(pat); expr_free(guard); expr_free(e); return NULL; }
            if (e->as.case_expr.count == cap) { cap = cap ? cap * 2 : 4; e->as.case_expr.clauses = realloc(e->as.case_expr.clauses, cap * sizeof(CaseClause)); }
            e->as.case_expr.clauses[e->as.case_expr.count++] = (CaseClause){ .pattern = pat, .guard = guard, .body = body };
            eskip_nl(p);
        }
        if (!eexpect(p, ETOKEN_END, "expected 'end'")) { expr_free(e); return NULL; }
        return e;
    }
    if (t->kind == ETOKEN_WHILE) {
        eadvance(p);
        Expr *cond = eparse_expr(p);
        if (p->failed || !eexpect(p, ETOKEN_DO, "expected 'do'")) { expr_free(cond); return NULL; }
        Expr *body = eparse_block_until(p, ETOKEN_END, ETOKEN_END, false);
        if (p->failed || !eexpect(p, ETOKEN_END, "expected 'end'")) { expr_free(cond); expr_free(body); return NULL; }
        Expr *e = expr_new(EXPR_WHILE, t->line);
        e->as.while_expr.cond = cond;
        e->as.while_expr.body = body;
        return e;
    }
    if (t->kind == ETOKEN_ONCE) {
        eadvance(p);
        Expr *body = eparse_do_body(p);
        if (p->failed) return NULL;
        Expr *e = expr_new(EXPR_ONCE, t->line);
        e->as.once_expr.body = body;
        return e;
    }
    if (t->kind == ETOKEN_ALTER) {
        eadvance(p);
        if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "expected function name after 'alter'"); return NULL; }
        Expr *e = expr_new(EXPR_ALTER, t->line);
        e->as.alter_expr.target_name = copy_string(eadvance(p)->text);
        if (epeek(p)->kind == ETOKEN_LPAREN) {
            eadvance(p);
            eskip_nl(p);
            if (epeek(p)->kind != ETOKEN_RPAREN) {
                for (;;) {
                    eskip_nl(p);
                    if (e->as.alter_expr.param_count >= EDIT_MAX_PARAMS) { efail(p, "too many parameters"); expr_free(e); return NULL; }
                    Expr *pat = eparse_pattern(p);
                    if (p->failed) { expr_free(e); return NULL; }
                    e->as.alter_expr.patterns[e->as.alter_expr.param_count++] = pat;
                    eskip_nl(p);
                    if (epeek(p)->kind == ETOKEN_COMMA) { eadvance(p); continue; }
                    break;
                }
            }
            if (!eexpect(p, ETOKEN_RPAREN, "expected ')'")) { expr_free(e); return NULL; }
        }
        e->as.alter_expr.body = eparse_do_body(p);
        if (p->failed) { expr_free(e); return NULL; }
        return e;
    }
    if (t->kind == ETOKEN_LPAREN) {
        eadvance(p);
        eskip_nl(p);
        Expr *inner = eparse_expr(p);
        if (p->failed) return NULL;
        eskip_nl(p);
        if (!eexpect(p, ETOKEN_RPAREN, "expected ')'")) { expr_free(inner); return NULL; }
        return inner;
    }
    if (t->kind == ETOKEN_IDENT) {
        char *name = copy_string(eadvance(p)->text);
        if (epeek(p)->kind == ETOKEN_LPAREN) {
            eadvance(p);
            Expr *call = expr_new(EXPR_CALL, t->line);
            call->as.call.callee = name;
            eskip_nl(p);
            if (epeek(p)->kind != ETOKEN_RPAREN) {
                for (;;) {
                    eskip_nl(p);
                    Expr *arg = eparse_expr(p);
                    if (p->failed) { expr_free(call); return NULL; }
                    expr_list_push(&call->as.call.args, arg);
                    eskip_nl(p);
                    if (epeek(p)->kind == ETOKEN_COMMA) { eadvance(p); continue; }
                    break;
                }
            }
            if (!eexpect(p, ETOKEN_RPAREN, "expected ')'")) { expr_free(call); return NULL; }
            return call;
        }
        Expr *var = expr_new(EXPR_VAR, t->line);
        var->as.var.name = name;
        var->as.var.is_alterable = false;
        return var;
    }
    efail(p, "expected expression");
    return NULL;
}

static OpKind etoken_to_op(ExTokenKind kind) {
    switch (kind) {
        case ETOKEN_PLUS: return OP_PLUS; case ETOKEN_MINUS: return OP_MINUS; case ETOKEN_CONCAT: return OP_CONCAT;
        case ETOKEN_STAR: return OP_STAR; case ETOKEN_SLASH: return OP_SLASH; case ETOKEN_PERCENT: return OP_PERCENT;
        case ETOKEN_AMP:  return OP_AMP;  case ETOKEN_BAR:   return OP_BAR;   case ETOKEN_CARET: return OP_CARET;
        case ETOKEN_SHL:  return OP_SHL;  case ETOKEN_SHR:   return OP_SHR;  case ETOKEN_USHR: return OP_USHR;
        case ETOKEN_EQ:   return OP_EQ;   case ETOKEN_NEQ:   return OP_NEQ;
        case ETOKEN_LT:   return OP_LT;   case ETOKEN_LE:    return OP_LE;
        case ETOKEN_GT:   return OP_GT;   case ETOKEN_GE:    return OP_GE;
        case ETOKEN_AND:  return OP_AND;  case ETOKEN_OR:    return OP_OR;
        default:        return OP_NONE;
    }
}

static Expr *eparse_unary(ExParser *p) {
    if (epeek(p)->kind == ETOKEN_MINUS || epeek(p)->kind == ETOKEN_NOT || epeek(p)->kind == ETOKEN_BANG) {
        const ExToken *t = eadvance(p);
        Expr *op = eparse_unary(p);
        if (p->failed) return NULL;
        Expr *e = expr_new(EXPR_UNARY, t->line);
        e->as.unary.op = (t->kind == ETOKEN_MINUS) ? OP_MINUS : OP_NOT;
        e->as.unary.operand = op;
        return e;
    }
    return eparse_primary(p);
}

static Expr *eparse_mul(ExParser *p) {
    Expr *l = eparse_unary(p);
    while (!p->failed && (epeek(p)->kind == ETOKEN_STAR || epeek(p)->kind == ETOKEN_SLASH || epeek(p)->kind == ETOKEN_PERCENT)) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_unary(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = etoken_to_op(op->kind); b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_add(ExParser *p) {
    Expr *l = eparse_mul(p);
    while (!p->failed && (epeek(p)->kind == ETOKEN_PLUS || epeek(p)->kind == ETOKEN_MINUS || epeek(p)->kind == ETOKEN_CONCAT)) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_mul(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = etoken_to_op(op->kind); b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_shift(ExParser *p) {
    Expr *l = eparse_add(p);
    while (!p->failed && (epeek(p)->kind == ETOKEN_SHL || epeek(p)->kind == ETOKEN_SHR || epeek(p)->kind == ETOKEN_USHR)) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_add(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = etoken_to_op(op->kind); b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_rel(ExParser *p) {
    Expr *l = eparse_shift(p);
    while (!p->failed && (epeek(p)->kind == ETOKEN_LT || epeek(p)->kind == ETOKEN_LE || epeek(p)->kind == ETOKEN_GT || epeek(p)->kind == ETOKEN_GE)) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_shift(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = etoken_to_op(op->kind); b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_equal(ExParser *p) {
    Expr *l = eparse_rel(p);
    while (!p->failed && (epeek(p)->kind == ETOKEN_EQ || epeek(p)->kind == ETOKEN_NEQ)) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_rel(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = etoken_to_op(op->kind); b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_bitand(ExParser *p) {
    Expr *l = eparse_equal(p);
    while (!p->failed && epeek(p)->kind == ETOKEN_AMP) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_equal(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = OP_AMP; b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_bitxor(ExParser *p) {
    Expr *l = eparse_bitand(p);
    while (!p->failed && epeek(p)->kind == ETOKEN_CARET) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_bitand(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = OP_CARET; b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_bitor(ExParser *p) {
    Expr *l = eparse_bitxor(p);
    while (!p->failed && epeek(p)->kind == ETOKEN_BAR) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_bitxor(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = OP_BAR; b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_logand(ExParser *p) {
    Expr *l = eparse_bitor(p);
    while (!p->failed && epeek(p)->kind == ETOKEN_AND) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_bitor(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = OP_AND; b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_logor(ExParser *p) {
    Expr *l = eparse_logand(p);
    while (!p->failed && epeek(p)->kind == ETOKEN_OR) {
        const ExToken *op = eadvance(p);
        Expr *r = eparse_logand(p);
        if (p->failed) { expr_free(l); return NULL; }
        Expr *b = expr_new(EXPR_BINARY, op->line); b->as.binary.op = OP_OR; b->as.binary.left = l; b->as.binary.right = r; l = b;
    }
    return l;
}
static Expr *eparse_pipe(ExParser *p) {
    Expr *l = eparse_logor(p);
    while (!p->failed && epeek(p)->kind == ETOKEN_PIPE) {
        eadvance(p); eskip_nl(p);
        Expr *r = eparse_primary(p);
        if (p->failed) { expr_free(l); return NULL; }
        if (r->kind == EXPR_CALL) { expr_list_prepend(&r->as.call.args, l); l = r; }
        else if (r->kind == EXPR_VAR) {
            Expr *c = expr_new(EXPR_CALL, r->line);
            c->as.call.callee = copy_string(r->as.var.name);
            expr_list_push(&c->as.call.args, l);
            expr_free(r); l = c;
        } else { expr_free(l); expr_free(r); efail(p, "right side of '|>' must be a call"); return NULL; }
    }
    return l;
}

static Expr *eparse_expr(ExParser *p) {
    if (epeek(p)->kind == ETOKEN_IDENT && epeek_at(p, 1)->kind == ETOKEN_ASSIGN) {
        const ExToken *id = eadvance(p); eadvance(p);
        Expr *value = eparse_expr(p);
        if (p->failed) return NULL;
        Expr *a = expr_new(EXPR_ASSIGN, id->line);
        a->as.assign.name = copy_string(id->text);
        a->as.assign.is_alterable = false;
        a->as.assign.value = value;
        return a;
    }
    if (epeek(p)->kind == ETOKEN_AT && epeek_at(p, 1)->kind == ETOKEN_IDENT && epeek_at(p, 2)->kind == ETOKEN_ASSIGN) {
        const ExToken *at_t = eadvance(p);
        const ExToken *id = eadvance(p);
        eadvance(p);
        Expr *value = eparse_expr(p);
        if (p->failed) return NULL;
        Expr *e = expr_new(EXPR_ATTR_SET, at_t->line);
        e->as.attr_set.name = copy_string(id->text);
        e->as.attr_set.value = value;
        return e;
    }
    return eparse_pipe(p);
}

static bool eparse_def(ExParser *p, Program *out) {
    eadvance(p); /* consume def */
    if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "expected function name after 'def'"); return false; }
    char *name = copy_string(eadvance(p)->text);

    FnClause clause;
    memset(&clause, 0, sizeof(clause));
    if (epeek(p)->kind == ETOKEN_LPAREN) {
        eadvance(p); eskip_nl(p);
        if (epeek(p)->kind != ETOKEN_RPAREN) {
            for (;;) {
                eskip_nl(p);
                if (clause.param_count >= EDIT_MAX_PARAMS) { efail(p, "too many parameters"); free(name); return false; }
                Expr *pat = eparse_pattern(p);
                if (p->failed) { free(name); for (int i = 0; i < clause.param_count; i++) expr_free(clause.patterns[i]); return false; }
                clause.patterns[clause.param_count++] = pat;
                eskip_nl(p);
                if (epeek(p)->kind == ETOKEN_COMMA) { eadvance(p); continue; }
                break;
            }
        }
        if (!eexpect(p, ETOKEN_RPAREN, "expected ')'")) { free(name); for (int i = 0; i < clause.param_count; i++) expr_free(clause.patterns[i]); return false; }
    }
    if (epeek(p)->kind == ETOKEN_WHEN) {
        eadvance(p);
        clause.guard = eparse_expr(p);
        if (p->failed) { free(name); for (int i = 0; i < clause.param_count; i++) expr_free(clause.patterns[i]); return false; }
    }
    clause.body = eparse_do_body(p);
    if (p->failed) { free(name); for (int i = 0; i < clause.param_count; i++) expr_free(clause.patterns[i]); expr_free(clause.guard); return false; }

    /* In Elixir plugin, def is live-rewritable by default so Elixir scripts work seamlessly */
    bool ok = program_add_clause(out, name, true, clause, p->error, p->error_size);
    free(name);
    if (!ok) p->failed = true;
    return ok;
}

static bool eparse_toplevel(ExParser *p, Program *out) {
    if (epeek(p)->kind == ETOKEN_DEF) return eparse_def(p, out);
    if (epeek(p)->kind == ETOKEN_DEFMODULE) {
        eadvance(p);
        if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "expected module name"); return false; }
        eadvance(p);
        if (!eexpect(p, ETOKEN_DO, "expected 'do'")) return false;
        eskip_nl(p);
        while (!p->failed && epeek(p)->kind != ETOKEN_END && epeek(p)->kind != ETOKEN_EOF) {
            if (!eparse_toplevel(p, out)) return false;
            if (epeek(p)->kind == ETOKEN_NEWLINE) eskip_nl(p);
            else if (epeek(p)->kind != ETOKEN_END && epeek(p)->kind != ETOKEN_EOF) { efail(p, "expected newline or 'end'"); return false; }
        }
        return eexpect(p, ETOKEN_END, "expected 'end'");
    }
    if (epeek(p)->kind == ETOKEN_AT && epeek_at(p, 1)->kind == ETOKEN_IDENT) {
        ExTokenKind after = epeek_at(p, 2)->kind;
        if (after != ETOKEN_ASSIGN && after != ETOKEN_NEWLINE && after != ETOKEN_EOF &&
            after != ETOKEN_PLUS && after != ETOKEN_MINUS && after != ETOKEN_STAR && after != ETOKEN_SLASH &&
            after != ETOKEN_EQ && after != ETOKEN_NEQ && after != ETOKEN_LT && after != ETOKEN_LE &&
            after != ETOKEN_GT && after != ETOKEN_GE && after != ETOKEN_PIPE && after != ETOKEN_CONCAT) {
            const ExToken *at_t = eadvance(p);
            const ExToken *id = eadvance(p);
            Expr *value = eparse_expr(p);
            if (p->failed) return false;
            Expr *e = expr_new(EXPR_ATTR_SET, at_t->line);
            e->as.attr_set.name = copy_string(id->text);
            e->as.attr_set.value = value;
            expr_list_push(&out->top_stmts, e);
            return true;
        }
    }
    Expr *stmt = eparse_expr(p);
    if (p->failed) return false;
    expr_list_push(&out->top_stmts, stmt);
    return true;
}

static bool elixir_parse(const char *source, Program *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    ExTokenList tokens;
    if (!elixir_tokenize(source, &tokens, error, error_size)) return false;
    ExParser p = { .tokens = &tokens, .pos = 0, .error = error, .error_size = error_size };
    eskip_nl(&p);
    while (!p.failed && epeek(&p)->kind != ETOKEN_EOF) {
        if (!eparse_toplevel(&p, out)) break;
        if (epeek(&p)->kind == ETOKEN_NEWLINE) eskip_nl(&p);
        else if (epeek(&p)->kind != ETOKEN_EOF) { efail(&p, "expected newline"); break; }
    }
    etoken_free(&tokens);
    if (p.failed) { program_free(out); return false; }
    return true;
}

/* ---------- Elixir Plugin Pretty-Printer ---------- */

static void eprint_indent(FILE *out, int depth) {
    for (int i = 0; i < depth; i++) fputs("  ", out);
}

static void eprint_expr(FILE *out, const Expr *e, int indent) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_INT:    fprintf(out, "%lld", (long long)e->as.int_value); break;
        case EXPR_ATOM:   fprintf(out, ":%s", e->as.string_value); break;
        case EXPR_STRING:
            fputc('"', out);
            for (const char *s = e->as.string_value; *s; s++) {
                if (*s == '\n') fputs("\\n", out); else if (*s == '\\') fputs("\\\\", out);
                else if (*s == '"') fputs("\\\"", out);
                else if (*s == '#' && s[1] == '{') fputs("\\#", out); /* text, not #{...}: it has to read back the same */
                else fputc(*s, out);
            }
            fputc('"', out);
            break;
        case EXPR_VAR:      fputs(e->as.var.name, out); break;
        case EXPR_ATTR:     fprintf(out, "@%s", e->as.string_value); break;
        case EXPR_ATTR_SET: fprintf(out, "@%s = ", e->as.attr_set.name); eprint_expr(out, e->as.attr_set.value, indent); break;
        case EXPR_RETURN:   eprint_expr(out, e->as.return_expr.value, indent); break;
        case EXPR_UNARY:    fputs(e->as.unary.op == OP_NOT ? "not " : "-", out); eprint_expr(out, e->as.unary.operand, indent); break;
        case EXPR_BINARY:
            fputc('(', out); eprint_expr(out, e->as.binary.left, indent);
            fprintf(out, " %s ", op_symbol(e->as.binary.op));
            eprint_expr(out, e->as.binary.right, indent); fputc(')', out);
            break;
        case EXPR_CALL:
            fprintf(out, "%s(", e->as.call.callee);
            for (size_t i = 0; i < e->as.call.args.count; i++) {
                if (i > 0) fputs(", ", out);
                eprint_expr(out, e->as.call.args.items[i], indent);
            }
            fputc(')', out);
            break;
        case EXPR_ASSIGN: fprintf(out, "%s = ", e->as.assign.name); eprint_expr(out, e->as.assign.value, indent); break;
        case EXPR_IF:
            fputs("if ", out); eprint_expr(out, e->as.if_expr.cond, indent); fputs(" do\n", out);
            eprint_expr(out, e->as.if_expr.then_branch, indent + 1);
            if (e->as.if_expr.else_branch) { eprint_indent(out, indent); fputs("else\n", out); eprint_expr(out, e->as.if_expr.else_branch, indent + 1); }
            eprint_indent(out, indent); fputs("end", out);
            break;
        case EXPR_COND:
            fputs("cond do\n", out);
            for (size_t i = 0; i < e->as.cond_expr.count; i++) {
                eprint_indent(out, indent + 1); eprint_expr(out, e->as.cond_expr.clauses[i].test, indent + 1);
                fputs(" ->\n", out); eprint_expr(out, e->as.cond_expr.clauses[i].body, indent + 2);
            }
            eprint_indent(out, indent); fputs("end", out);
            break;
        case EXPR_CASE:
            fputs("case ", out); eprint_expr(out, e->as.case_expr.subject, indent); fputs(" do\n", out);
            for (size_t i = 0; i < e->as.case_expr.count; i++) {
                eprint_indent(out, indent + 1); eprint_expr(out, e->as.case_expr.clauses[i].pattern, indent + 1);
                if (e->as.case_expr.clauses[i].guard) { fputs(" when ", out); eprint_expr(out, e->as.case_expr.clauses[i].guard, indent + 1); }
                fputs(" ->\n", out); eprint_expr(out, e->as.case_expr.clauses[i].body, indent + 2);
            }
            eprint_indent(out, indent); fputs("end", out);
            break;
        case EXPR_WHILE:
            fputs("while ", out); eprint_expr(out, e->as.while_expr.cond, indent); fputs(" do\n", out);
            eprint_expr(out, e->as.while_expr.body, indent + 1);
            eprint_indent(out, indent); fputs("end", out);
            break;
        case EXPR_ONCE:
            fputs("once do\n", out); eprint_expr(out, e->as.once_expr.body, indent + 1);
            eprint_indent(out, indent); fputs("end", out);
            break;
        case EXPR_BLOCK:
            for (size_t i = 0; i < e->as.block.stmts.count; i++) {
                eprint_indent(out, indent); eprint_expr(out, e->as.block.stmts.items[i], indent); fputc('\n', out);
            }
            break;
        case EXPR_ALTER:
        case EXPR_CLAUSE_PREPEND:
            fprintf(out, "alter %s(", e->as.alter_expr.target_name);
            for (int i = 0; i < e->as.alter_expr.param_count; i++) {
                if (i > 0) fputs(", ", out);
                eprint_expr(out, e->as.alter_expr.patterns[i], indent);
            }
            fputs(") do\n", out);
            eprint_expr(out, e->as.alter_expr.body, indent + 1);
            eprint_indent(out, indent); fputs("end", out);
            break;
        case EXPR_BAKE:
            fputs("unquote(", out); eprint_expr(out, e->as.bake_expr.inner, indent); fputc(')', out);
            break;
    }
}

static void elixir_print_fndef(FILE *out, const FnDef *fn) {
    for (size_t c = 0; c < fn->clause_count; c++) {
        const FnClause *clause = &fn->clauses[c];
        fprintf(out, "def %s(", fn->name);
        for (int i = 0; i < clause->param_count; i++) {
            if (i > 0) fputs(", ", out);
            eprint_expr(out, clause->patterns[i], 0);
        }
        fputc(')', out);
        if (clause->guard) { fputs(" when ", out); eprint_expr(out, clause->guard, 0); }
        fputs(" do\n", out);
        eprint_expr(out, clause->body, 1);
        fputs("end\n", out);
    }
}

static int elixir_incomplete_depth(const char *source) {
    ExTokenList tokens;
    char dummy[64];
    if (!elixir_tokenize(source, &tokens, dummy, sizeof(dummy))) return 0;
    int depth = 0;
    for (size_t i = 0; i < tokens.count; i++) {
        if (tokens.items[i].kind == ETOKEN_DO) depth++;
        else if (tokens.items[i].kind == ETOKEN_END) depth--;
    }
    etoken_free(&tokens);
    return depth;
}

const SyntaxFrontend SYNTAX_ELIXIR = {
    .name             = "elixir",
    .parse            = elixir_parse,
    .print_fndef      = elixir_print_fndef,
    .incomplete_depth = elixir_incomplete_depth
};
