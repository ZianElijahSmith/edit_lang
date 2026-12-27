/* Reading and printing the language: its Elixir-like syntax.
 *
 *   1. The tokenizer (elixir_tokenize) cuts the text into pieces: names, numbers, texts, signs.
 *   2. The parser (functions that start with "eparse") makes a tree of them. There's one function for each rule of the language,
 *      and it calls the others: an "if" has an expression in it, which can have an "if" in it, and so on.
 *   3. The printer (functions that start with "eprint") goes the other way, from a tree to text, for source(:f) and :history.
 *
 * The names here start with e for Elixir. The rest of edit only uses SYNTAX_ELIXIR, at the end of the file, and a few functions
 * that edit.h lists.
 *
 * A mistake in a program ends up in efail: it notes the message and its place, and sets "failed". Every loop looks at that and
 * stops. A good message says what to write instead, so there are many small hints in here. They're worth the lines.
 *
 * To add a word or sign: the enum ExTokenKind, etoken_name, ex_keyword, a function eparse_..., and the printer. The tests check
 * that what's printed can be read again and gives the same.
 *
 * This file, syntax_elixir.c, is used by arm64.c, ast.c, codegen.c, colors.c, library.c, main.c, runtime.c and sandbox/src/check.c.
 * What they use is declared in edit.h. */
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
    ETOKEN_FLOAT,         /* 3.5: int_value holds its 64 bits */
    ETOKEN_IDENT,
    ETOKEN_ATOM,
    ETOKEN_STRING,
    ETOKEN_INTERP,

    ETOKEN_DEF,
    ETOKEN_DEFMODULE,
    ETOKEN_ASSIGN_WITH,   /* += and the others; int_value: the token of the operator in it */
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
    ETOKEN_FOR,
    ETOKEN_IN,
    ETOKEN_ONCE,
    ETOKEN_BREAK,
    ETOKEN_CONTINUE,
    ETOKEN_FUNC,          /* func or lambda */
    ETOKEN_TRY,
    ETOKEN_RESCUE,
    ETOKEN_RESCUE_KW,
    ETOKEN_RETURN,
    ETOKEN_ALTER,
    ETOKEN_BAKE,
    ETOKEN_IMPORT,
    ETOKEN_AND,
    ETOKEN_OR,
    ETOKEN_NOT,
    ETOKEN_TRUE,
    ETOKEN_FALSE,
    ETOKEN_NIL,

    ETOKEN_LPAREN,
    ETOKEN_RPAREN,
    ETOKEN_LIST_OPEN,     /* [ */
    ETOKEN_LIST_CLOSE,
    ETOKEN_MAP_OPEN,      /* %{ */
    ETOKEN_MAP_CLOSE,
    ETOKEN_PAIR,          /* the => of a map */
    ETOKEN_COMMA,
    ETOKEN_AT,
    ETOKEN_DOT,       /* the . of address.(arguments) */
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
    ETOKEN_BYTES_OPEN,    /* the << of <<1, 2>>: it's where a value starts, so it can't be a shift */
    ETOKEN_BYTES_CLOSE,
    ETOKEN_FORMAT,        /* the :: of x::16 */
    ETOKEN_EQ,
    ETOKEN_NEQ,
    ETOKEN_LT,
    ETOKEN_LE,
    ETOKEN_GT,
    ETOKEN_GE,
    ETOKEN_FLOAT_PLUS,    /* +. and the others for decimals */
    ETOKEN_FLOAT_MINUS,
    ETOKEN_FLOAT_STAR,
    ETOKEN_FLOAT_SLASH,
    ETOKEN_FLOAT_EQ,
    ETOKEN_FLOAT_NEQ,
    ETOKEN_FLOAT_LT,
    ETOKEN_FLOAT_LE,
    ETOKEN_FLOAT_GT,
    ETOKEN_FLOAT_GE,
    ETOKEN_BANG
} ExTokenKind;

typedef struct {
    ExTokenKind kind;
    int64_t   int_value;     /* one field for whatever small thing a kind needs, so it has the widest type. ETOKEN_INT: the number.
                              * ETOKEN_FLOAT: its bits. ETOKEN_NEWLINE: 1 if it was a ;. ETOKEN_ASSIGN_WITH: another ExTokenKind.
                              * ETOKEN_INTERP: 1 if the text starts on the next line */
    char     *text;          /* a name or text, in memory that etoken_free frees; NULL for all other kinds. The tree gets copies */
    int       line;
    int       column;
} ExToken;

typedef struct {
    ExToken *items;      /* the tokens themselves, not their addresses. They move while the list grows, but it's finished when the parser
                          * starts, and that's why the parser can keep a "const ExToken *" */
    size_t count;
    size_t capacity;
    bool open_text;      /* it failed because a """ has no end yet */
} ExTokenList;

/* Adds a token to the list. A token is the smallest piece of a program that means something: a name, a number, a sign. */
static void etoken_push(ExTokenList *list, ExToken token) {
    if (list->count == list->capacity) {
        size_t next = list->capacity ? list->capacity * 2 : 64;
        list->items = realloc(list->items, next * sizeof(ExToken));
        list->capacity = next;
    }
    list->items[list->count++] = token;
}

/* Frees the list and the texts in it. */
static void etoken_free(ExTokenList *list) {
    for (size_t i = 0; i < list->count; i++) free(list->items[i].text);
    free(list->items);
    memset(list, 0, sizeof(*list));
}

/* What a name can start with, and what can follow.
 * (unsigned char): isalpha and the others want a number from 0 to 255. On x86-64 a char has a sign, so the bytes of letters outside ASCII
 * are negative, and C doesn't say what isalpha does with those. All calls like that in this file have the cast for this reason. */
static bool ex_id_start(char ch) { return isalpha((unsigned char)ch) || ch == '_'; }
static bool ex_id_cont(char ch)  { return isalnum((unsigned char)ch) || ch == '_'; }

/* Is this word one of the language, or a name? For a new keyword: add it here, to ExTokenKind and etoken_name above, to colors.c, and to help.c.
 * The tests complain about whatever is missing.
 * word points into the source, where the name isn't followed by a 0 but by the rest of the program. So its length comes along, and memcmp
 * compares: strcmp would read on. */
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
    if (length == 3 && memcmp(word, "for", 3) == 0)       return ETOKEN_FOR;
    if (length == 2 && memcmp(word, "in", 2) == 0)        return ETOKEN_IN;
    if (length == 4 && memcmp(word, "once", 4) == 0)      return ETOKEN_ONCE;
    if (length == 5 && memcmp(word, "break", 5) == 0)     return ETOKEN_BREAK;
    if (length == 8 && memcmp(word, "continue", 8) == 0)  return ETOKEN_CONTINUE;
    if (length == 4 && memcmp(word, "func", 4) == 0)      return ETOKEN_FUNC;
    if (length == 6 && memcmp(word, "lambda", 6) == 0)    return ETOKEN_FUNC;
    if (length == 3 && memcmp(word, "try", 3) == 0)       return ETOKEN_TRY;
    if (length == 6 && memcmp(word, "rescue", 6) == 0)    return ETOKEN_RESCUE;
    if (length == 6 && memcmp(word, "return", 6) == 0)    return ETOKEN_RETURN;
    if (length == 5 && memcmp(word, "alter", 5) == 0)     return ETOKEN_ALTER;
    if (length == 4 && memcmp(word, "bake", 4) == 0)      return ETOKEN_BAKE;
    if (length == 6 && memcmp(word, "import", 6) == 0)    return ETOKEN_IMPORT;
    if (length == 3 && memcmp(word, "and", 3) == 0)       return ETOKEN_AND;
    if (length == 2 && memcmp(word, "or", 2) == 0)        return ETOKEN_OR;
    if (length == 3 && memcmp(word, "not", 3) == 0)       return ETOKEN_NOT;
    if (length == 4 && memcmp(word, "true", 4) == 0)      return ETOKEN_TRUE;
    if (length == 5 && memcmp(word, "false", 5) == 0)     return ETOKEN_FALSE;
    if (length == 3 && memcmp(word, "nil", 3) == 0)       return ETOKEN_NIL;
    return ETOKEN_IDENT;
}

/* The character after a backslash in a string. "index" is just past the backslash, and ends up past the
 * escape. Gives false, and why, for one that means nothing: it's never quietly read as something else.
 *
 *   size_t *index      it moves on by 1, or by 3 for \x41, and the caller has to go on from there
 *   char *out          one character, so not a text: it has no 0 behind it
 *   const char **why   the message is an address, so its place is the address of a pointer. Nobody frees it: it's part of the program */
static bool read_escape(const char *source, size_t *index, char *out, const char **why) {
    char escape = source[(*index)++];
    switch (escape) {
        case 'n': *out = '\n'; return true;
        case 't': *out = '\t'; return true;
        case 'r': *out = '\r'; return true;
        case 'e': *out = 27; return true;
        case 'x': {
            int value = 0;
            for (int i = 0; i < 2; i++) {
                char digit = source[*index];
                if (!isxdigit((unsigned char)digit)) { *why = "\\x needs two hex digits, like \\x41"; return false; }
                value = value * 16 + (isdigit((unsigned char)digit) ? digit - '0' : tolower((unsigned char)digit) - 'a' + 10);
                (*index)++;
            }
            if (value == 0) break;
            *out = (char)value;
            return true;
        }
        case '0': break;
        default:
            if (isalnum((unsigned char)escape)) {
                *why = "unknown escape in a string (use \\n \\t \\r \\e \\\" \\\\ \\# or \\xNN)";
                return false;
            }
            *out = escape;   /* \" \\ \# and other punctuation: the character itself */
            return true;
    }
    *why = "a string ends at its first 0 byte, so it can't hold one (a binary can: <<\"a\", 0, \"b\">>)";
    return false;
}

/* "unexpected character '['", with a hint for the ones people try. A letter outside ASCII is shown whole. */
static void unexpected_character(const ExTokenList *before, const char *source, size_t index, int line, int column, char *error, size_t error_size) {
    unsigned char first = (unsigned char)source[index];   /* 0 to 255. With a sign, letters outside ASCII would be below 32 */
    char shown[8] = { source[index], '\0' };
    const char *hint = "";
    if (first < 32 || first == 127) snprintf(shown, sizeof(shown), "\\x%02x", first);
    else if (first >= 0x80) {
        size_t size = 1;
        while (size < 4 && ((unsigned char)source[index + size] & 0xc0) == 0x80) { shown[size] = source[index + size]; size++; }
        shown[size] = '\0';
        if (strcmp(shown, "\u201c") == 0 || strcmp(shown, "\u201d") == 0 || strcmp(shown, "\u201e") == 0) hint = " (a text goes in straight double quotes)";
    }
    else if (first == '{') hint = " (a list is [1, 2] and a map is %{\"a\" => 1}; 03_tuples_by_hand.edit makes tuples from memory)";
    else if (first == '\'') hint = " (a text goes in double quotes)";
    else if (first == '.' && before->count >= 2 && before->items[before->count - 2].kind == ETOKEN_IMPORT) hint = " (a package in a folder is import \"shop/money\")";
    else if (first == '.') {
        bool before = index > 0 && isdigit((unsigned char)source[index - 1]), after = isdigit((unsigned char)source[index + 1]);
        if (before && after) hint = " (a number has only one point)";
        else if (before) hint = " (a decimal needs a digit after its point: 5.0)";
        else if (after) hint = " (a decimal needs a digit before its point: 0.5)";
        else if (ex_id_start(source[index + 1])) hint = " (a module's name starts with a capital letter: Money.add(1, 2))";
    }
    snprintf(error, error_size, "line %d:%d: unexpected character '%s'%s", line, column, shown, hint);
}

/* Does a value end here? Then a << after it is a shift. */
static bool eends_value(const ExTokenList *tokens) {
    if (tokens->count == 0) return false;
    switch (tokens->items[tokens->count - 1].kind) {
        case ETOKEN_INT: case ETOKEN_FLOAT: case ETOKEN_ATOM: case ETOKEN_STRING: case ETOKEN_INTERP: case ETOKEN_IDENT: case ETOKEN_TRUE:
        case ETOKEN_FALSE: case ETOKEN_NIL: case ETOKEN_RPAREN: case ETOKEN_BYTES_CLOSE: case ETOKEN_END:
        case ETOKEN_LIST_CLOSE: case ETOKEN_MAP_CLOSE: return true;
        default: return false;
    }
}

/* Is a << open here, with no ( after it? Then >> closes it. Looks back from the end, so (x >> 1) inside is a shift. */
static bool ein_bytes(const ExTokenList *tokens) {
    int parentheses = 0, closed = 0;
    /* Backward with a size_t: it's never negative, so "i >= 0" would always be true. This compares first and subtracts after that. */
    for (size_t i = tokens->count; i-- > 0;) {
        switch (tokens->items[i].kind) {
            case ETOKEN_RPAREN: case ETOKEN_LIST_CLOSE: case ETOKEN_MAP_CLOSE: parentheses++; break;
            case ETOKEN_LPAREN: case ETOKEN_LIST_OPEN: case ETOKEN_MAP_OPEN: if (parentheses-- == 0) return false; break;
            case ETOKEN_BYTES_CLOSE: if (parentheses == 0) closed++; break;
            case ETOKEN_BYTES_OPEN: if (parentheses == 0 && closed-- == 0) return true; break;
            default: break;
        }
    }
    return false;
}

/* ~r/\d+/: a text in which a backslash is only a backslash, for patterns. How many bytes it has here, or 0 if none starts here. It ends in the
 * same line, with the sign that's behind the r: / " or |. That sign itself is \/ in it. "ends" is false if it has no end; then the length goes up
 * to the end of the line. It isn't static, because colors.c asks too. */
size_t raw_text_length(const char *code, size_t left, bool *ends) {
    *ends = true;
    if (left < 3 || code[0] != '~' || code[1] != 'r' || (code[2] != '/' && code[2] != '"' && code[2] != '|')) return 0;
    for (size_t at = 3; at < left && code[at] != '\0' && code[at] != '\n'; at++) {
        if (code[at] == code[2]) return at + 1;
        if (code[at] == '\\' && at + 1 < left && code[at + 1] != '\0' && code[at + 1] != '\n') at++;
    }
    *ends = false;
    size_t length = 3;
    while (length < left && code[length] != '\0' && code[length] != '\n') length++;
    return length;
}

/* Goes past the } of a #{...}; "index" starts just after the #{. Braces, and texts with braces in them, can be
 * inside it. False if it never ends. */
static bool skip_interpolation(const char *source, size_t *index, int depth) {
    int braces = 1;
    while (source[*index] != '\0') {
        char ch = source[(*index)++];
        bool ends;
        size_t raw = ch == '~' ? raw_text_length(source + *index - 1, SIZE_MAX, &ends) : 0;
        if (raw) *index += raw - 1;
        else if (ch == '{') braces++;
        else if (ch == '}' && --braces == 0) return true;
        else if (ch == '"') {
            for (;;) {
                char inside = source[*index];
                if (inside == '\0') return false;
                (*index)++;
                if (inside == '"') break;
                if (inside == '\\' && source[*index] != '\0') (*index)++;
                else if (inside == '#' && source[*index] == '{') {
                    (*index)++;
                    if (depth >= 50 || !skip_interpolation(source, index, depth + 1)) return false;
                }
            }
        }
    }
    return false;
}

/* The line number after a piece of source. */
static int line_after(const char *source, size_t length, int line) {
    for (size_t i = 0; i < length; i++) if (source[i] == '\n') line++;
    return line;
}

/* Is this "x:" the one of Python's "lambda x: x + 1"? */
static bool after_func(const ExTokenList *tokens) {
    for (size_t i = tokens->count; i-- > 0;) {
        ExTokenKind kind = tokens->items[i].kind;
        if (kind == ETOKEN_FUNC) return true;
        if (kind != ETOKEN_IDENT && kind != ETOKEN_COMMA && kind != ETOKEN_LPAREN && kind != ETOKEN_RPAREN) return false;
    }
    return false;
}

/* How long the 1_000.25 or 1.5e-3 is that starts here */
static size_t float_length(const char *source) {
    size_t length = strspn(source, "0123456789_") + 1;
    length += strspn(source + length, "0123456789_");
    if (source[length] == 'e' || source[length] == 'E') {
        size_t sign = source[length + 1] == '-' || source[length + 1] == '+';
        size_t digits = strspn(source + length + 1 + sign, "0123456789");
        if (digits > 0) length += 1 + sign + digits;
    }
    return length;
}

/* Reads a decimal. The _ in 1_000.5 are only for people, so they go first. */
static bool read_float(const char *source, size_t length, int64_t *bits) {
    char *digits = copy_string_part(source, length);
    size_t kept = 0;
    for (size_t i = 0; i < length; i++) if (digits[i] != '_') digits[kept++] = digits[i];
    digits[kept] = '\0';
    double number = strtod(digits, NULL);
    free(digits);
    *bits = word_of(number);
    return number - number == 0;   /* not infinity */
}

/* +. -. *. /. ==. !=. <. <=. >. >=.: how long the one that starts here is, or 0 */
static size_t float_operator(const char *source, ExTokenKind *kind) {
    static const struct { const char *text; ExTokenKind kind; } OPERATORS[] = {
        { "+.", ETOKEN_FLOAT_PLUS }, { "-.", ETOKEN_FLOAT_MINUS }, { "*.", ETOKEN_FLOAT_STAR }, { "/.", ETOKEN_FLOAT_SLASH },
        { "==.", ETOKEN_FLOAT_EQ }, { "!=.", ETOKEN_FLOAT_NEQ }, { "<=.", ETOKEN_FLOAT_LE }, { ">=.", ETOKEN_FLOAT_GE },
        { "<.", ETOKEN_FLOAT_LT }, { ">.", ETOKEN_FLOAT_GT },
    };
    for (size_t i = 0; i < sizeof(OPERATORS) / sizeof(OPERATORS[0]); i++) {
        size_t length = strlen(OPERATORS[i].text);
        if (strncmp(source, OPERATORS[i].text, length) == 0) { *kind = OPERATORS[i].kind; return length; }
    }
    return 0;
}

/* += -= *= /= %= <>= &= |= ^= <<= >>= >>>= and +.= -.= *.= /.=: how long the one that starts here is, or 0 */
static size_t assign_operator(const char *source, const ExTokenList *before, ExTokenKind *operator) {
    static const struct { const char *text; ExTokenKind kind; } OPERATORS[] = {
        { "+=", ETOKEN_PLUS }, { "-=", ETOKEN_MINUS }, { "*=", ETOKEN_STAR }, { "/=", ETOKEN_SLASH }, { "%=", ETOKEN_PERCENT },
        { "<>=", ETOKEN_CONCAT }, { "&=", ETOKEN_AMP }, { "|=", ETOKEN_BAR }, { "^=", ETOKEN_CARET },
        { "<<=", ETOKEN_SHL }, { ">>>=", ETOKEN_USHR }, { ">>=", ETOKEN_SHR },
        { "+.=", ETOKEN_FLOAT_PLUS }, { "-.=", ETOKEN_FLOAT_MINUS }, { "*.=", ETOKEN_FLOAT_STAR }, { "/.=", ETOKEN_FLOAT_SLASH },
    };
    if (before->count == 0 || before->items[before->count - 1].kind != ETOKEN_IDENT) return 0;   /* only a name can get a value */
    for (size_t i = 0; i < sizeof(OPERATORS) / sizeof(OPERATORS[0]); i++) {
        size_t length = strlen(OPERATORS[i].text);
        if (strncmp(source, OPERATORS[i].text, length) != 0 || source[length] == '=') continue;
        if (OPERATORS[i].kind == ETOKEN_SHR && ein_bytes(before)) continue;   /* <<a, b>>= x */
        *operator = OPERATORS[i].kind;
        return length;
    }
    return 0;
}

/* A name, and with a capital letter also what comes after its point: add, Money.add, Shop.Money.add */
static size_t full_name_length(const char *source) {
    size_t length = 0;
    for (;;) {
        bool module = isupper((unsigned char)source[length]);
        while (ex_id_cont(source[length])) length++;
        if (!module || source[length] != '.' || !ex_id_start(source[length + 1])) return length;
        length++;
    }
}

/* """ ... """, a text over several lines. The line after the first """ is where it starts, and the spaces that all
 * its lines have in front (the one with the last """ too) aren't part of it. */
typedef struct { size_t length; char *raw; bool new_line, has_interpolation; } LongText;   /* raw is new memory, and then the token's */

/* A text between three quotes, over several lines. The spaces that all its lines start with are left out, so it can be indented like the code
 * around it. */
static bool read_long_text(const char *source, LongText *text) {
    size_t start = 3 + strspn(source + 3, " \t\r");
    text->new_line = source[start] == '\n';
    start = text->new_line ? start + 1 : 3;
    size_t end = 0, smallest = SIZE_MAX, kept = 0;   /* SIZE_MAX, the biggest there is: then the first line is always smaller */
    text->raw = NULL;
    text->has_interpolation = false;
    for (int round = 0; round < 2; round++) {   /* first the indentation and the end, then the text */
        size_t at = start;
        bool line_starts = text->new_line;
        for (;;) {
            if (line_starts) {
                size_t blank = strspn(source + at, " \t");
                bool empty = source[at + blank] == '\n' || source[at + blank] == '\r' || source[at + blank] == '\0';
                if (round == 0 && !empty && blank < smallest) smallest = blank;
                if (round == 1) at += blank < smallest ? blank : smallest;
                line_starts = false;
            }
            if (strncmp(source + at, "\"\"\"", 3) == 0) { end = at; break; }
            if (source[at] == '\0') { free(text->raw); return false; }
            size_t from = at;
            if (source[at] == '#' && source[at + 1] == '{') {
                text->has_interpolation = true;
                at += 2;
                if (!skip_interpolation(source, &at, 0)) { free(text->raw); return false; }
            } else {
                if (source[at] == '\\' && source[at + 1] != '\0') at++;
                line_starts = source[at] == '\n';
                at++;
            }
            if (round == 1) { memcpy(text->raw + kept, source + from, at - from); kept += at - from; }
        }
        if (round == 0) {
            text->raw = malloc(end + 1);
            if (!text->raw) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        }
    }
    text->raw[kept] = '\0';
    text->length = end + 3;
    return true;
}

/* Step 1 of reading a program: from letters to tokens. It goes through the source once, from start to end. The parser below then never has to
 * think about spaces or comments. */
static bool elixir_tokenize(const char *source, int first_line, ExTokenList *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    int line = first_line;
    int column = 1;
    size_t index = 0;

    while (source[index] != '\0') {
        char ch = source[index];
        /* Spaces only separate things. How far a line is indented means nothing. */
        if (ch == ' ' || ch == '\t' || ch == '\r') { index++; column++; continue; }
        if (ch == '#') {
            while (source[index] != '\0' && source[index] != '\n') { index++; column++; }
            continue;
        }
        /* The end of a line ends a statement, and so does a semicolon. */
        if (ch == '\n' || ch == ';') {
            etoken_push(out, (ExToken){ .kind = ETOKEN_NEWLINE, .int_value = ch == ';', .line = line, .column = column });
            index++;
            if (ch == '\n') { line++; column = 1; } else { column++; }
            continue;
        }
        /* A number: 42, 1_000, 0x2a, 0b101010 or 3.5 */
        if (isdigit((unsigned char)ch)) {
            int start_column = column;
            size_t digits = strspn(source + index, "0123456789_");
            if (source[index + digits] == '.' && isdigit((unsigned char)source[index + digits + 1])) {
                int64_t bits;
                digits = float_length(source + index);
                if (!read_float(source + index, digits, &bits)) {
                    snprintf(error, error_size, "line %d:%d: this number is too big for a decimal (the biggest is about 1.8e308)", line, start_column);
                    etoken_free(out); return false;
                }
                etoken_push(out, (ExToken){ .kind = ETOKEN_FLOAT, .int_value = bits, .line = line, .column = start_column });
                index += digits; column += (int)digits;
                continue;
            }
            /* Without a sign, so that all 64 bits can be written: 0xffffffffffffffff is -1 as a word. The int64_t of the token gets the
             * same bits. The check below asks before it calculates, because a number that's too big would go around and look small. */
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
                if (value > (UINT64_MAX - (uint64_t)dig) / (uint64_t)base) {
                    snprintf(error, error_size, "line %d:%d: this number doesn't fit in 64 bits", line, start_column);
                    etoken_free(out); return false;
                }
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
        if (ch == ':' && source[index + 1] == ':') {
            etoken_push(out, (ExToken){ .kind = ETOKEN_FORMAT, .line = line, .column = column });
            index += 2; column += 2;
            continue;
        }
        /* An atom: :name */
        if (ch == ':') {
            int start_column = column;
            index++; column++;
            if (after_func(out)) {
                snprintf(error, error_size, "line %d:%d: a func has -> where Python has a colon, and an end: func x -> x * 2 end", line, start_column);
                etoken_free(out); return false;
            }
            if (!ex_id_start(source[index])) {
                snprintf(error, error_size, "line %d:%d: expected identifier after ':' (in a map, write :name => 5)", line, start_column);
                etoken_free(out); return false;
            }
            size_t start = index, name = full_name_length(source + index);
            index += name; column += (int)name;
            if (source[index] == '?' || source[index] == '!') { index++; column++; }
            /* :f/2 (no spaces) names the f with 2 parameters, for revert, patch_hex, inspect_asm, ... */
            if (source[index] == '/' && isdigit((unsigned char)source[index + 1]) && !ex_id_cont(source[index + 2])) { index += 2; column += 2; }
            etoken_push(out, (ExToken){ .kind = ETOKEN_ATOM, .text = copy_string_part(source + start, index - start), .line = line, .column = start_column });
            continue;
        }
        if (ch == '"' && source[index + 1] == '"' && source[index + 2] == '"') {
            LongText text;
            if (!read_long_text(source + index, &text)) {
                snprintf(error, error_size, "line %d:%d: this \"\"\" has no end: another \"\"\" closes the text", line, column);
                etoken_free(out);
                out->open_text = true;
                return false;
            }
            /* the escapes are read where they are: "raw" becomes the text itself, unless there's a #{...} for the parser to read */
            char *read = text.has_interpolation ? NULL : text.raw;
            size_t length = 0;
            for (size_t i = 0; text.raw[i] != '\0';) {
                if (text.has_interpolation && text.raw[i] == '#' && text.raw[i + 1] == '{') { i += 2; skip_interpolation(text.raw, &i, 0); continue; }
                char current = text.raw[i++];
                const char *why = NULL;
                size_t escape = i;
                if (current == '\\' && text.raw[i] != '\0' && !read_escape(text.raw, &i, &current, &why)) {
                    snprintf(error, error_size, "line %d: %s", line_after(text.raw, escape, line + text.new_line), why);
                    free(text.raw);
                    etoken_free(out); return false;
                }
                if (read) read[length++] = current;
            }
            if (read) read[length] = '\0';
            etoken_push(out, (ExToken){ .kind = read ? ETOKEN_STRING : ETOKEN_INTERP, .int_value = text.new_line, .text = text.raw, .line = line, .column = column });
            line = line_after(source + index, text.length, line);
            for (size_t i = 0; i < text.length; i++) column = source[index + i] == '\n' ? 1 : column + 1;
            index += text.length;
            continue;
        }
        if (ch == '~') {
            bool ends;
            size_t length = raw_text_length(source + index, SIZE_MAX, &ends);
            if (!length || !ends) {
                if (length) snprintf(error, error_size, "line %d:%d: this ~r%c has no end: another %c in the same line closes it", line, column, source[index + 2], source[index + 2]);
                else snprintf(error, error_size, "line %d:%d: ~ is only for patterns, like ~r/[0-9]+/ (a number with all its bits turned around is x ^ -1)", line, column);
                etoken_free(out); return false;
            }
            char *raw = copy_string_part(source + index + 3, length - 4);
            size_t kept = 0;
            for (size_t i = 0; raw[i] != '\0'; i++) {
                if (raw[i] == '\\' && raw[i + 1] == source[index + 2]) i++;
                else if (raw[i] == '\\' && raw[i + 1] == '\\') raw[kept++] = raw[i++];   /* \\/ is a backslash, and the end */
                raw[kept++] = raw[i];
            }
            raw[kept] = '\0';
            etoken_push(out, (ExToken){ .kind = ETOKEN_STRING, .text = raw, .line = line, .column = column });
            index += length; column += (int)length;
            continue;
        }
        /* A text in quotes. With #{...} in it, it's an ETOKEN_INTERP, and the parser takes it apart later. */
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
                    size_t inside = index;
                    index += 2;
                    bool ends = skip_interpolation(source, &index, 0);
                    for (; inside < index; inside++) if (source[inside] == '\n') { line++; column = 1; } else column++;
                    if (!ends) {
                        free(buffer);
                        snprintf(error, error_size, "line %d:%d: unterminated '#{' in string", start_line, start_column);
                        etoken_free(out); return false;
                    }
                    continue;
                }
                char current = source[index++];
                column++;
                if (current == '\\' && source[index] != '\0') {
                    size_t escape_start = index;
                    const char *why = NULL;
                    if (!read_escape(source, &index, &current, &why)) {
                        free(buffer);
                        snprintf(error, error_size, "line %d:%d: %s", line, column - 1, why);
                        etoken_free(out); return false;
                    }
                    column += (int)(index - escape_start);
                    if (source[escape_start] == '\n') { line++; column = 1; }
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
        /* A word: one of the language, or a name. */
        if (ex_id_start(ch)) {
            int start_column = column;
            size_t start = index, name = full_name_length(source + index);
            index += name; column += (int)name;
            if (source[index] == '?' || (source[index] == '!' && source[index + 1] != '=')) { index++; column++; }
            size_t length = index - start;
            if (length >= EDIT_MAX_NAME) {
                snprintf(error, error_size, "line %d:%d: this name is %zu characters long (at most %d)", line, start_column, length, EDIT_MAX_NAME - 1);
                etoken_free(out); return false;
            }
            if (source[index] == ':' && source[index + 1] != ':') {
                if (length == 2 && memcmp(source + start, "do", 2) == 0) {
                    index++; column++;
                    etoken_push(out, (ExToken){ .kind = ETOKEN_DO_KW, .line = line, .column = start_column });
                    continue;
                }
                if (length == 6 && memcmp(source + start, "rescue", 6) == 0) {
                    index++; column++;
                    etoken_push(out, (ExToken){ .kind = ETOKEN_RESCUE_KW, .line = line, .column = start_column });
                    continue;
                }
                if (length == 4 && memcmp(source + start, "else", 4) == 0) {
                    index++; column++;
                    etoken_push(out, (ExToken){ .kind = ETOKEN_ELSE_KW, .line = line, .column = start_column });
                    continue;
                }
            }
            ExTokenKind kind = ex_keyword(source + start, length);
            etoken_push(out, (ExToken){ .kind = kind, .text = (kind == ETOKEN_IDENT || kind == ETOKEN_FUNC) ? copy_string_part(source + start, length) : NULL, .line = line, .column = start_column });
            continue;
        }
        int start_column = column;
        char next = source[index + 1];
        ExTokenKind with_point, with_assign;
        size_t assign_length = assign_operator(source + index, out, &with_assign);
        if (assign_length > 0) {
            etoken_push(out, (ExToken){ .kind = ETOKEN_ASSIGN_WITH, .int_value = with_assign, .line = line, .column = start_column });
            index += assign_length; column += (int)assign_length;
            continue;
        }
        size_t operator_length = float_operator(source + index, &with_point);
        if (operator_length > 0) {
            etoken_push(out, (ExToken){ .kind = with_point, .line = line, .column = start_column });
            index += operator_length; column += (int)operator_length;
            continue;
        }
        /* Signs. The longer ones come first, or >>> would be read as > > >. */
        if (ch == '.' && next == '(') { etoken_push(out, (ExToken){ .kind = ETOKEN_DOT,    .line = line, .column = start_column }); index += 1; column += 1; continue; }
        if (ch == '=' && next == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_PAIR,   .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '%' && next == '{') { etoken_push(out, (ExToken){ .kind = ETOKEN_MAP_OPEN, .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '|' && next == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_PIPE,   .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '<' && next == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_CONCAT, .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '-' && next == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_ARROW,  .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '&' && next == '&') { etoken_push(out, (ExToken){ .kind = ETOKEN_AND,    .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '|' && next == '|') { etoken_push(out, (ExToken){ .kind = ETOKEN_OR,     .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '=' && next == '=') { etoken_push(out, (ExToken){ .kind = ETOKEN_EQ,     .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '!' && next == '=') { etoken_push(out, (ExToken){ .kind = ETOKEN_NEQ,    .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '<' && next == '=') { etoken_push(out, (ExToken){ .kind = ETOKEN_LE,     .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '>' && next == '=') { etoken_push(out, (ExToken){ .kind = ETOKEN_GE,     .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '<' && next == '<' && !eends_value(out)) { etoken_push(out, (ExToken){ .kind = ETOKEN_BYTES_OPEN, .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '>' && next == '>' && ein_bytes(out)) { etoken_push(out, (ExToken){ .kind = ETOKEN_BYTES_CLOSE, .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '<' && next == '<') { etoken_push(out, (ExToken){ .kind = ETOKEN_SHL,    .line = line, .column = start_column }); index += 2; column += 2; continue; }
        if (ch == '>' && next == '>' && source[index + 2] == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_USHR, .line = line, .column = start_column }); index += 3; column += 3; continue; }
        if (ch == '>' && next == '>') { etoken_push(out, (ExToken){ .kind = ETOKEN_SHR,    .line = line, .column = start_column }); index += 2; column += 2; continue; }

        ExTokenKind single = ETOKEN_EOF;
        switch (ch) {
            case '(': single = ETOKEN_LPAREN;  break;
            case ')': single = ETOKEN_RPAREN;  break;
            case '[': single = ETOKEN_LIST_OPEN;  break;
            case ']': single = ETOKEN_LIST_CLOSE; break;
            case '}': single = ETOKEN_MAP_CLOSE;  break;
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
                unexpected_character(out, source, index, line, start_column, error, error_size);
                etoken_free(out); return false;
        }
        etoken_push(out, (ExToken){ .kind = single, .line = line, .column = start_column });
        index++; column++;
    }
    etoken_push(out, (ExToken){ .kind = ETOKEN_EOF, .line = line, .column = column });
    return true;
}

/* ---------- Elixir Plugin Parser ---------- */

/* The top-level lines in a defmodule. The name is a copy and not a pointer: ExParser.module points to an array of eparse_toplevel, which is
 * gone when that function returns, and this is needed at the end of the file. */
typedef struct { size_t first, end; char module[EDIT_MAX_NAME]; } ModuleRange;

typedef struct {
    const ExTokenList *tokens;
    size_t           pos;
    char            *error;
    size_t           error_size;
    bool             failed;
    const char      *module;   /* the defmodule we're in, with those around it: Shop.Money; or NULL */
    ModuleRange     *ranges;   /* the innermost module comes first */
    size_t           range_count;
    int              depth;    /* how many parentheses, blocks, ... we're inside right now */
    int              height;   /* levels in the tree parsed so far, for the innermost expression */
    bool piped;             /* the next call stands behind a |>, so its first value isn't in its ( ) */
} ExParser;

/* Looks at the next token without taking it. */
static const ExToken *epeek(const ExParser *p) { return &p->tokens->items[p->pos]; }
static const ExToken *epeek_at(const ExParser *p, size_t ahead) {
    size_t index = p->pos + ahead;
    if (index >= p->tokens->count) index = p->tokens->count - 1;
    return &p->tokens->items[index];
}

/* Takes the next token. The last one (EOF) stays, so nothing can run past the end. */
static const ExToken *eadvance(ExParser *p) {
    const ExToken *t = epeek(p);
    if (t->kind != ETOKEN_EOF) p->pos++;
    return t;
}

/* Skips empty lines. */
static void eskip_nl(ExParser *p) { while (epeek(p)->kind == ETOKEN_NEWLINE) eadvance(p); }
/* After an operator the line goes on on the next one. A ; does end it. */
static void eskip_line_end(ExParser *p) {
    size_t start = p->pos;
    while (epeek(p)->kind == ETOKEN_NEWLINE && epeek(p)->int_value == 0) eadvance(p);
    if (epeek(p)->kind == ETOKEN_EOF) p->pos = start;   /* nothing comes: that's an error on the operator's own line */
}
static bool ejoins_lines(ExTokenKind before);
/* Notes an error with its place. Only the first counts: those after it mostly come from the first. */
static void efail_at(ExParser *p, const ExToken *t, const char *msg) {
    if (p->failed) return;
    snprintf(p->error, p->error_size, "line %d:%d: %s", t->line, t->column, msg);
    p->failed = true;
}

/* The same at the token that's next. */
static void efail(ExParser *p, const char *msg) { efail_at(p, epeek(p), msg); }
/* __file__ and the others get their value from edit. Fails, at the name, if this would give it another meaning. */
static bool ename_is_free(ExParser *p) {
    const ExToken *t = epeek(p);
    if (t->kind != ETOKEN_IDENT || !is_special_name(t->text)) return true;
    char message[160];
    snprintf(message, sizeof(message), "%s gets its value from edit, so the name can't be used for something else", t->text);
    efail(p, message);
    return false;
}
/* Money.add names a function: nothing else can be called that. Fails, at the name, if it's used for a variable. */
static bool ename_is_plain(ExParser *p) {
    const ExToken *t = epeek(p);
    if (t->kind != ETOKEN_IDENT || !strchr(t->text, '.')) return true;
    char message[120 + 2 * EDIT_MAX_NAME];
    snprintf(message, sizeof(message), "%s is a function's name: %s(...) calls it, and :%.60s names it", t->text, t->text, t->text);
    efail(p, message);
    return false;
}
/* "expected expression, but here is 'end'" */
static void efail_expression(ExParser *p) {
    /* [ETOKEN_DEF] = "def": the kind is the index, so it can't get out of step with the enum. Kinds that aren't listed are NULL. */
    static const char *const NAMES[] = {
        [ETOKEN_DEF] = "def", [ETOKEN_DEFMODULE] = "defmodule", [ETOKEN_DO] = "do", [ETOKEN_DO_KW] = "do:", [ETOKEN_ELSE_KW] = "else:",
        [ETOKEN_END] = "end", [ETOKEN_ELSE] = "else", [ETOKEN_WHEN] = "when", [ETOKEN_IN] = "in", [ETOKEN_AND] = "and", [ETOKEN_OR] = "or",
        [ETOKEN_RPAREN] = ")", [ETOKEN_COMMA] = ",", [ETOKEN_DOT] = ".", [ETOKEN_ARROW] = "->", [ETOKEN_PIPE] = "|>", [ETOKEN_CONCAT] = "<>",
        [ETOKEN_ASSIGN] = "=", [ETOKEN_ASSIGN_WITH] = "+=", [ETOKEN_PLUS] = "+", [ETOKEN_STAR] = "*", [ETOKEN_SLASH] = "/", [ETOKEN_PERCENT] = "%",
        [ETOKEN_AMP] = "&", [ETOKEN_BAR] = "|", [ETOKEN_CARET] = "^", [ETOKEN_SHL] = "<<", [ETOKEN_SHR] = ">>", [ETOKEN_USHR] = ">>>",
        [ETOKEN_BYTES_CLOSE] = ">>", [ETOKEN_FORMAT] = "::", [ETOKEN_LIST_CLOSE] = "]", [ETOKEN_MAP_CLOSE] = "}", [ETOKEN_PAIR] = "=>",
        [ETOKEN_RESCUE] = "rescue", [ETOKEN_RESCUE_KW] = "rescue:",
        [ETOKEN_EQ] = "==", [ETOKEN_NEQ] = "!=", [ETOKEN_LT] = "<", [ETOKEN_LE] = "<=", [ETOKEN_GT] = ">", [ETOKEN_GE] = ">=",
        [ETOKEN_FLOAT_PLUS] = "+.", [ETOKEN_FLOAT_STAR] = "*.", [ETOKEN_FLOAT_SLASH] = "/.", [ETOKEN_FLOAT_EQ] = "==.", [ETOKEN_FLOAT_NEQ] = "!=.",
        [ETOKEN_FLOAT_LT] = "<.", [ETOKEN_FLOAT_LE] = "<=.", [ETOKEN_FLOAT_GT] = ">.", [ETOKEN_FLOAT_GE] = ">=.",
    };
    ExTokenKind kind = epeek(p)->kind;
    char message[80];
    /* The table ends at the last kind that's listed, and there are more. sizeof gives a size_t, so kind becomes one too. */
    const char *name = (size_t)kind < sizeof(NAMES) / sizeof(NAMES[0]) ? NAMES[kind] : NULL;
    if (kind == ETOKEN_EOF || kind == ETOKEN_NEWLINE) snprintf(message, sizeof(message), "expected expression, but the line ends here");
    else if (name) snprintf(message, sizeof(message), "expected expression, but here is '%s'", name);
    else snprintf(message, sizeof(message), "expected expression");
    efail(p, message);
}

/* What comes after a finished expression doesn't belong there. "print 5" is the usual reason. */
static void efail_newline(ExParser *p, const char *expected) {
    ExTokenKind kind = epeek(p)->kind;
    const ExToken *before = p->pos > 0 ? &p->tokens->items[p->pos - 1] : NULL;
    if (before && before->kind == ETOKEN_BYTES_CLOSE && kind == ETOKEN_ASSIGN) {
        efail(p, "taking a binary apart stands on its own: <<a, b::16, rest::binary>> = x");
        return;
    }
    if (before && before->kind == ETOKEN_BYTES_CLOSE) {
        efail(p, "the >> before this ends the binary (a shift inside << >> needs parentheses: <<(x >> 1)>>)");
        return;
    }
    if (before && kind == ETOKEN_LIST_OPEN) {
        efail(p, "there's no x[0]: list_get(x, 0) reads an item of a list, and map_get(x, key) one of a map");
        return;
    }
    if (before && kind == ETOKEN_ASSIGN && (before->kind == ETOKEN_LIST_CLOSE || before->kind == ETOKEN_MAP_CLOSE)) {
        efail(p, before->kind == ETOKEN_LIST_CLOSE ? "taking a list apart stands on its own: [a, b] = x"
                                                   : "a map can't be taken apart with = (map_get(x, key) reads a value)");
        return;
    }
    if (kind == ETOKEN_FORMAT) {
        efail(p, ":: gives a value its size inside a binary, like <<x::16>>");
        return;
    }
    bool value = kind == ETOKEN_INT || kind == ETOKEN_FLOAT || kind == ETOKEN_IDENT || kind == ETOKEN_ATOM || kind == ETOKEN_STRING || kind == ETOKEN_INTERP || kind == ETOKEN_AT;
    char message[160 + EDIT_MAX_NAME];
    if (before && before->kind == ETOKEN_IDENT && strcmp(before->text, "fn") == 0) snprintf(message, sizeof(message), "%s (a function without a name is func x -> x * 2 end)", expected);
    else if (value && before && before->kind == ETOKEN_IDENT) snprintf(message, sizeof(message), "%s (a call needs parentheses: %s(...))", expected, before->text);
    else snprintf(message, sizeof(message), "%s", expected);
    efail(p, message);
}

/* The next token has to be of this kind, or it's an error with this message. */
static bool eexpect(ExParser *p, ExTokenKind kind, const char *msg) {
    if (epeek(p)->kind != kind) { efail(p, msg); return false; }
    eadvance(p); return true;
}

/* The parser and everything that walks the tree call themselves once per level, so code nested without
 * end would run out of stack. Past EDIT_MAX_NESTING it's an error instead. The parser may go a little
 * deeper, so that what "source" prints (parentheses around every operator) always reads back. */
static void efail_nesting(ExParser *p) {
    char message[120];
    snprintf(message, sizeof(message), "this is nested too deeply (at most %d levels of parentheses, blocks and operators in a row)", EDIT_MAX_NESTING);
    efail(p, message);
}

/* Each level of nesting is a C function calling itself, and that takes stack. So it's counted, and too deep is an error and not a crash. */
static bool eenter(ExParser *p) {
    p->depth++;
    if (p->depth > EDIT_MAX_NESTING + 16) efail_nesting(p);
    return !p->failed;
}
static void eleave(ExParser *p) { p->depth--; }
static int etaller(int a, int b) { return a > b ? a : b; }

static Expr *eparse_expr(ExParser *p);

/* Inside "case" a line can be more code, or the next clause: x -> ... Only a -> later in the line shows which. This looks ahead without taking
 * anything. */
static bool eclause_arrow_ahead(const ExParser *p) {
    int paren = 0, funcs = 0, arrows = 0;   /* the funcs in this line, and the arrows that are still theirs */
    for (size_t k = p->pos; k < p->tokens->count; k++) {
        ExTokenKind token_kind = p->tokens->items[k].kind;
        if (token_kind == ETOKEN_NEWLINE && p->tokens->items[k].int_value == 0 && k > p->pos && ejoins_lines(p->tokens->items[k - 1].kind)) continue;
        if (token_kind == ETOKEN_FUNC) { funcs++; arrows++; continue; }
        if (token_kind == ETOKEN_ARROW && arrows > 0) { arrows--; continue; }
        if (token_kind == ETOKEN_END && funcs > 0) { funcs--; continue; }
        if (token_kind == ETOKEN_EOF || token_kind == ETOKEN_NEWLINE || token_kind == ETOKEN_END) return false;
        if (token_kind == ETOKEN_LPAREN) paren++;
        else if (token_kind == ETOKEN_RPAREN && paren > 0) paren--;
        else if (token_kind == ETOKEN_ARROW && paren == 0) return true;
    }
    return false;
}

/* Reads lines of code up to a word that ends them, like "end" or "else". */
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
            efail_newline(p, "expected newline or 'end' after expression");
            expr_free(block); return NULL;
        }
    }
    return block;
}

/* "def f(x), do: x" is how Elixir writes it. Edit has no comma there: say so. */
static bool ecomma_before(ExParser *p, ExTokenKind kind) {
    if (epeek(p)->kind != ETOKEN_COMMA || epeek_at(p, 1)->kind != kind) return false;
    efail(p, kind == ETOKEN_DO_KW ? "leave out the comma before 'do:'" :
             kind == ETOKEN_ELSE_KW ? "leave out the comma before 'else:'" : "leave out the comma before 'rescue:'");
    return true;
}

/* What comes after a condition or a def: "do ... end" over several lines, or "do: x" in one. */
static Expr *eparse_do_body(ExParser *p) {
    if (ecomma_before(p, ETOKEN_DO_KW)) return NULL;
    if (epeek(p)->kind == ETOKEN_DO_KW) {
        const ExToken *t = eadvance(p);
        Expr *one = eparse_expr(p);
        if (p->failed) return NULL;
        Expr *block = expr_new(EXPR_BLOCK, t->line);
        expr_list_push(&block->as.block.stmts, one);
        return block;
    }
    if (!eexpect(p, ETOKEN_DO, "expected 'do' or 'do:'")) return NULL;
    Expr *block = eparse_block_until(p, ETOKEN_END, ETOKEN_END, false);
    if (p->failed || !eexpect(p, ETOKEN_END, "expected 'end'")) { expr_free(block); return NULL; }
    return block;
}

static Expr *eparse_bytes_pattern(ExParser *p);
static Expr *eparse_list_pattern(ExParser *p);

/* Reads a pattern: what stands in def f(HERE), in case, and to the left of = for lists and binaries. */
static Expr *eparse_pattern(ExParser *p) {
    /* One part per round. A minus belongs to the number behind it. */
    const ExToken *t = epeek(p);
    if (t->kind == ETOKEN_BYTES_OPEN) return eparse_bytes_pattern(p);
    if (t->kind == ETOKEN_LIST_OPEN) return eparse_list_pattern(p);
    if (t->kind == ETOKEN_FLOAT || (t->kind == ETOKEN_MINUS && epeek_at(p, 1)->kind == ETOKEN_FLOAT)) {
        const ExToken *number = eadvance(p);
        if (number->kind == ETOKEN_MINUS) number = eadvance(p);
        Expr *e = expr_new(EXPR_FLOAT, t->line);
        e->as.int_value = t->kind == ETOKEN_MINUS ? word_of(-float_of(number->int_value)) : number->int_value;
        return e;
    }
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
        e->as.int_value = (int64_t)(0 - (uint64_t)n->int_value);   /* the smallest number has no positive one, so not with a sign */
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
        if (!ename_is_free(p) || !ename_is_plain(p)) return NULL;
        eadvance(p);
        Expr *e = expr_new(EXPR_VAR, t->line);
        e->as.var.name = copy_string(t->text);
        e->as.var.is_alterable = false;
        return e;
    }
    efail(p, t->kind == ETOKEN_MAP_OPEN ? "a map can't be a pattern (map_get(x, key) reads a value)" : "expected pattern");
    return NULL;
}

/* Looks for a name in a pattern. The caller has a "const char *name", and context is the address of that pointer: setting it to NULL is how
 * this function says "it's there", because pattern_visit_names wants a visitor without an answer. */
static void find_rest_name(void *context, const char *name, bool is_rest) {
    (void)is_rest;
    const char **wanted = context;
    if (*wanted && strcmp(*wanted, name) == 0) *wanted = NULL;
}

/* [a, b], [first | rest], [:add, x, [y, z]] as a pattern. The rest is only a name, always the last. */
static Expr *eparse_list_pattern(ExParser *p) {
    Expr *list = expr_new(EXPR_LIST, eadvance(p)->line);
    if (!eenter(p)) { expr_free(list); return NULL; }
    eskip_nl(p);
    while (!p->failed && epeek(p)->kind != ETOKEN_LIST_CLOSE) {
        if (epeek(p)->kind == ETOKEN_BYTES_OPEN) { efail(p, "a binary in a list pattern needs a name; take it apart after that: <<a, b>> = name"); break; }
        Expr *item = eparse_pattern(p);
        if (p->failed) break;
        eskip_nl(p);
        if (epeek(p)->kind == ETOKEN_BAR) {
            eadvance(p); eskip_nl(p);
            if (epeek(p)->kind != ETOKEN_IDENT) { expr_free(item); efail(p, "after | comes a name for the rest of the list: [first | rest]"); break; }
            Expr *joined = expr_new(EXPR_BINARY, item->line);
            joined->as.binary.op = OP_REST;
            joined->as.binary.left = item;
            item = joined;
            const char *name = epeek(p)->text;
            if (strcmp(name, "_") != 0) {
                pattern_visit_names(list, find_rest_name, &name);
                if (name) pattern_visit_names(joined->as.binary.left, find_rest_name, &name);
                if (!name) { joined->as.binary.right = expr_new(EXPR_INT, item->line); expr_free(item); efail(p, "the rest needs a name of its own"); break; }
            }
            joined->as.binary.right = eparse_pattern(p);
            if (p->failed) { expr_free(item); break; }
            expr_list_push(&list->as.collection.items, item);
            eskip_nl(p);
            if (epeek(p)->kind != ETOKEN_LIST_CLOSE) efail(p, "the rest is the last thing in the pattern: [first | rest]");
            break;
        }
        expr_list_push(&list->as.collection.items, item);
        if (epeek(p)->kind == ETOKEN_COMMA) { eadvance(p); eskip_nl(p); continue; }
        if (epeek(p)->kind != ETOKEN_LIST_CLOSE) efail(p, "expected ',' or ']' in the pattern");
    }
    eleave(p);
    if (p->failed) { expr_free(list); return NULL; }
    eadvance(p);
    return list;
}

/* Takes "a #{x} b" apart. The text parts stay texts, and the code between the braces is read by a new round of this same parser. */
static Expr *eparse_interp_string(ExParser *p, const char *raw, int line) {
    Expr *join = expr_new(EXPR_JOIN, line);
    size_t index = 0, length = strlen(raw), buffer_length = 0;
    char *buffer = malloc(length + 1);
    if (!buffer) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    int height = 0;

    while (index <= length) {
        if (index == length || (raw[index] == '#' && raw[index + 1] == '{')) {
            if (buffer_length > 0) {
                buffer[buffer_length] = '\0';
                Expr *literal = expr_new(EXPR_STRING, line);
                literal->as.string_value = copy_string(buffer);
                buffer_length = 0;
                expr_list_push(&join->as.collection.items, literal);
            }
            if (index == length) break;
            index += 2;
            size_t start = index;
            skip_interpolation(raw, &index, 0);   /* the tokenizer already checked that it ends */
            char *inner_source = copy_string_part(raw + start, index - 1 - start);

            ExTokenList sub_tokens;
            if (!elixir_tokenize(inner_source, line_after(raw, start, line), &sub_tokens, p->error, p->error_size)) {
                free(inner_source); free(buffer); expr_free(join);
                p->failed = true; return NULL;
            }
            free(inner_source);

            ExParser sub = { .tokens = &sub_tokens, .pos = 0, .error = p->error, .error_size = p->error_size, .depth = p->depth };
            eskip_nl(&sub);
            Expr *inner = eparse_expr(&sub);
            eskip_nl(&sub);
            if (sub.failed || epeek(&sub)->kind != ETOKEN_EOF) {
                if (!sub.failed) snprintf(p->error, p->error_size, "line %d: invalid expression in #{...}", line);
                etoken_free(&sub_tokens); free(buffer); expr_free(inner); expr_free(join);
                p->failed = true; return NULL;
            }
            etoken_free(&sub_tokens);
            if (expr_is_float(inner)) efail(p, "a decimal in a text needs float_to_string: \"#{float_to_string(1.5)}\"");
            height = etaller(height, sub.height);
            expr_list_push(&join->as.collection.items, inner);
            continue;
        }
        char current = raw[index++];
        if (current == '\\' && index < length) {
            const char *why = NULL;
            read_escape(raw, &index, &current, &why);   /* the tokenizer already refused the bad ones */
        }
        buffer[buffer_length++] = current;
    }
    free(buffer);
    p->height = etaller(p->height, height + 1);
    return join;
}

/* (argument, argument, ...), added to "arguments". */
static bool eparse_arguments(ExParser *p, ExprList *arguments) {
    if (!eexpect(p, ETOKEN_LPAREN, "expected '('")) return false;
    eskip_nl(p);
    if (epeek(p)->kind != ETOKEN_RPAREN) {
        for (;;) {
            eskip_nl(p);
            Expr *argument = eparse_expr(p);
            if (p->failed) return false;
            expr_list_push(arguments, argument);
            eskip_nl(p);
            if (epeek(p)->kind == ETOKEN_COMMA) { eadvance(p); continue; }
            break;
        }
    }
    return eexpect(p, ETOKEN_RPAREN, "expected ')'");
}

/* What comes after the :: of x::16, x::32-little, x::little and x::binary. 0 if it failed.
 * size: NULL where a binary is made. Where one is taken apart, x::16-signed and x::binary-size(n) can be there too.
 *
 *   uint16_t (the answer)   everything in one number: the lowest 8 bits are the size, and each other BYTES_... of edit.h is one bit above
 *                           them. The highest is 0x1000, so 16 bits are enough. It's never 0 when it worked: a number has at least 1
 *                           bit, and a binary has BYTES_BINARY
 *   Expr **size             the second answer, a new node: the n of size(n). A node is passed around as an address, so the place for one
 *                           is the address of a pointer */
static uint16_t eparse_format(ExParser *p, Expr **size) {
    int bits = 0;
    bool little = false, big = false, binary = false, is_signed = false, is_float = false;
    for (;;) {
        const ExToken *t = epeek(p);
        if (t->kind == ETOKEN_INT && bits == 0 && t->int_value >= 1 && t->int_value <= 64) bits = (int)t->int_value;
        else if (t->kind == ETOKEN_IDENT && strcmp(t->text, "little") == 0) little = true;
        else if (t->kind == ETOKEN_IDENT && strcmp(t->text, "big") == 0) big = true;
        else if (t->kind == ETOKEN_IDENT && strcmp(t->text, "binary") == 0) binary = true;
        else if (t->kind == ETOKEN_IDENT && strcmp(t->text, "float") == 0) is_float = true;
        else if (t->kind == ETOKEN_IDENT && (strcmp(t->text, "signed") == 0 || strcmp(t->text, "size") == 0)) {
            if (!size) { efail(p, "signed and size(...) are for taking a binary apart: <<x::16-signed, y::binary-size(4)>> = z"); return 0; }
            if (strcmp(t->text, "signed") == 0) is_signed = true;
            else {
                const ExToken *number = epeek_at(p, 2);
                if (*size || epeek_at(p, 1)->kind != ETOKEN_LPAREN || (number->kind != ETOKEN_INT && number->kind != ETOKEN_IDENT) || epeek_at(p, 3)->kind != ETOKEN_RPAREN) {
                    efail(p, "in size(...) goes a number of bytes, or the name of one: size(4), size(length)");
                    return 0;
                }
                eadvance(p); eadvance(p);
                *size = expr_new(number->kind == ETOKEN_INT ? EXPR_INT : EXPR_VAR, number->line);
                if (number->kind == ETOKEN_INT) (*size)->as.int_value = number->int_value;
                else (*size)->as.var.name = copy_string(number->text);
                eadvance(p);
            }
        }
        else { efail(p, "after :: comes a number of bits from 1 to 64, little, big, float or binary, like x::16 or x::32-little"); return 0; }
        eadvance(p);
        if (epeek(p)->kind != ETOKEN_MINUS) break;
        eadvance(p);
    }
    if (binary) {
        if (bits || little || big || is_signed || is_float) {
            efail(p, size ? "::binary is a number of whole bytes: size(4) says how many, like x::binary-size(4)" : "::binary puts in all the bytes, so it takes no size");
            return 0;
        }
        return size && *size ? BYTES_BINARY | BYTES_SIZED : BYTES_BINARY;
    }
    if (size && *size) { efail(p, "size(...) counts the bytes of a ::binary, like x::binary-size(4); a number is x::32"); return 0; }
    if (little && big) { efail(p, "little and big are opposites: use one of them"); return 0; }
    if (is_float && (is_signed || (bits != 0 && bits != 32 && bits != 64))) {
        efail(p, is_signed ? "a float can always be below 0, so leave out the signed" : "a float has 32 or 64 bits: x::32-float, x::64-float");
        return 0;
    }
    if (bits == 0) bits = is_float ? 64 : 8;
    if (little && bits % 8 != 0) { efail(p, "little turns whole bytes around, so the bits have to be 8, 16, 24, ... 64"); return 0; }
    return (uint16_t)(bits | (little ? BYTES_LITTLE : 0) | (is_signed ? BYTES_SIGNED : 0) | (is_float ? BYTES_FLOAT : 0));
}

/* <<magic::32, 2, "text", size::16, name::binary-size(size), rest::binary>>, where a binary is taken apart */
static Expr *eparse_bytes_pattern(ExParser *p) {
    Expr *bytes = expr_new(EXPR_BYTES, eadvance(p)->line);
    int bits = 0;
    char message[220];
    eskip_nl(p);
    while (!p->failed && epeek(p)->kind != ETOKEN_BYTES_CLOSE) {
        const ExToken *t = epeek(p);
        ExTokenKind kind = t->kind == ETOKEN_MINUS ? epeek_at(p, 1)->kind : t->kind;
        if (kind == ETOKEN_FLOAT) { efail(p, "a decimal can't be a part that has to be there: give the part a name (<<x::32-float>>), and compare it with ==."); break; }
        if ((kind != ETOKEN_IDENT && kind != ETOKEN_INT && kind != ETOKEN_STRING) || (t->kind == ETOKEN_MINUS && kind != ETOKEN_INT)) {
            efail(p, "here goes a name for this part, or a number or text that has to be there, like <<1, size::16, rest::binary>>");
            break;
        }
        if (kind == ETOKEN_IDENT && bytes_name_index(bytes, bytes->as.bytes.items.count, t->text) >= 0) {
            snprintf(message, sizeof(message), "%s is there twice: every part needs a name of its own (or _)", t->text);
            efail(p, message);
            break;
        }
        Expr *item = eparse_pattern(p), *size = NULL;
        if (p->failed) break;
        /* Its size: "::" and what follows, or else 8 bits, or all of a text. */
        uint16_t format = kind == ETOKEN_STRING ? BYTES_BINARY : 8;
        if (epeek(p)->kind == ETOKEN_FORMAT) {
            if (kind == ETOKEN_STRING) efail(p, "a text that has to be there takes no size");
            else { eadvance(p); format = eparse_format(p, &size); }
        }
        expr_bytes_push(bytes, item, format, size);
        if (p->failed) break;
        /* A number that has to be there must fit in its bits, or the pattern could never match. */
        if (kind == ETOKEN_INT) {
            int width = format & BYTES_BITS;
            if (format & BYTES_BINARY) { efail(p, "a number that has to be there takes a size in bits, like 5::16"); break; }
            if (format & BYTES_FLOAT) { efail(p, "a decimal can't be a part that has to be there: give the part a name (<<x::32-float>>), and compare it with ==."); break; }
            /* With 63 bits every positive number fits, and 1 << 63 would be one that an int64_t doesn't have */
            if (width < 64 && ((width < 63 && item->as.int_value >= (int64_t)1 << width) || item->as.int_value < -((int64_t)1 << (width - 1)))) {
                snprintf(message, sizeof(message), "%lld doesn't fit in %d bits, so it can never be there", (long long)item->as.int_value, width);
                efail(p, message);
                break;
            }
        }
        if ((format & BYTES_BINARY) && bits != 0) {
            snprintf(message, sizeof(message), "this part would start in the middle of a byte: the sizes before it leave %d bits over", bits);
            efail(p, message);
            break;
        }
        /* How many bits of the current byte are used. A binary can only start at a whole byte. */
        bits = (bits + (format & BYTES_BITS)) % 8;
        eskip_nl(p);
        if (epeek(p)->kind == ETOKEN_COMMA) {
            if (format == BYTES_BINARY && kind != ETOKEN_STRING) {
                efail(p, "a ::binary takes all the bytes that are left, so it has to come last (x::binary-size(4) takes 4)");
                break;
            }
            eadvance(p); eskip_nl(p);
            continue;
        }
        if (epeek(p)->kind != ETOKEN_BYTES_CLOSE) efail(p, "expected ',' or '>>'");
    }
    if (!p->failed && bits != 0) {
        snprintf(message, sizeof(message), "a binary holds whole bytes, and these sizes leave %d bits over (add _::%d for the rest of the last byte)", bits, 8 - bits);
        efail(p, message);
    }
    if (p->failed) { expr_free(bytes); return NULL; }
    eadvance(p);
    return bytes;
}

/* Is this [ the start of [...] = x? */
static bool elist_match_ahead(const ExParser *p) {
    int open = 0;
    for (size_t k = p->pos; k < p->tokens->count; k++) {
        ExTokenKind kind = p->tokens->items[k].kind;
        if (kind == ETOKEN_LIST_OPEN) open++;
        else if (kind == ETOKEN_LIST_CLOSE && --open == 0) return p->tokens->items[k + 1].kind == ETOKEN_ASSIGN;
    }
    return false;
}

/* Is this << the start of <<...>> = x? */
static bool ebytes_match_ahead(const ExParser *p) {
    int open = 0;
    for (size_t k = p->pos; k < p->tokens->count; k++) {
        ExTokenKind kind = p->tokens->items[k].kind;
        if (kind == ETOKEN_BYTES_OPEN) open++;
        else if (kind == ETOKEN_BYTES_CLOSE && --open == 0) return p->tokens->items[k + 1].kind == ETOKEN_ASSIGN;
    }
    return false;
}

/* func x, y -> x + y end. The names can be in parentheses, and the code on more lines. */
static Expr *eparse_func(ExParser *p, const char *word) {
    static const char arrow[] = "expected '->' and what it gives: func x -> x * 2 end";
    Expr *e = expr_new(EXPR_FUNC, eadvance(p)->line);
    e->as.alter_expr.target_name = copy_string(word);
    bool parentheses = epeek(p)->kind == ETOKEN_LPAREN;
    ExTokenKind close = parentheses ? ETOKEN_RPAREN : ETOKEN_ARROW;
    if (parentheses) { eadvance(p); eskip_nl(p); }
    while (!p->failed && epeek(p)->kind != close && epeek(p)->kind != ETOKEN_WHEN) {
        ExTokenKind kind = epeek(p)->kind;
        if (kind == ETOKEN_DO || kind == ETOKEN_DO_KW || kind == ETOKEN_NEWLINE || kind == ETOKEN_EOF) { efail(p, arrow); break; }
        if (e->as.alter_expr.param_count >= EDIT_MAX_PARAMS) { efail(p, "too many parameters"); break; }
        Expr *pattern = eparse_pattern(p);
        if (p->failed) break;
        e->as.alter_expr.patterns[e->as.alter_expr.param_count++] = pattern;
        if (parentheses) eskip_nl(p);
        if (epeek(p)->kind == ETOKEN_COMMA) { eadvance(p); if (parentheses) eskip_nl(p); continue; }
        if (epeek(p)->kind != close && epeek(p)->kind != ETOKEN_WHEN) efail(p, parentheses ? "expected ')'" : arrow);
    }
    if (!p->failed && parentheses) eexpect(p, ETOKEN_RPAREN, "expected ')'");
    if (!p->failed && epeek(p)->kind == ETOKEN_WHEN) {
        eadvance(p);
        e->as.alter_expr.guard = eparse_expr(p);
    }
    if (!p->failed) eexpect(p, ETOKEN_ARROW, arrow);
    if (!p->failed) e->as.alter_expr.body = eparse_block_until(p, ETOKEN_END, ETOKEN_END, false);
    if (!p->failed) eexpect(p, ETOKEN_END, "expected 'end': func x -> x * 2 end");
    if (p->failed) { expr_free(e); return NULL; }
    return e;
}

/* <<1, x::16, "text", more::binary>> */
static Expr *eparse_bytes(ExParser *p) {
    Expr *bytes = expr_new(EXPR_BYTES, eadvance(p)->line);
    int bits = 0;   /* past the last whole byte */
    char message[160];
    eskip_nl(p);
    while (!p->failed && epeek(p)->kind != ETOKEN_BYTES_CLOSE) {
        Expr *item = eparse_expr(p);
        if (p->failed) break;
        uint16_t format = expr_is_text(item) ? BYTES_BINARY : 8;
        if (epeek(p)->kind == ETOKEN_FORMAT) { eadvance(p); format = eparse_format(p, NULL); }
        if (!p->failed && (format & BYTES_FLOAT) && expr_is_whole(item)) efail(p, "::float writes a decimal, and this is a whole number: write 2.0, or integer_to_float(x)");
        if (!p->failed && !(format & BYTES_FLOAT) && (format & BYTES_BITS) != 64 && expr_is_float(item)) efail(p, "a decimal needs ::64-float or ::32-float after it, like <<1.5::64-float>>");
        expr_bytes_push(bytes, item, format, NULL);
        if (p->failed) break;
        if ((format & BYTES_BINARY) && bits != 0) {
            snprintf(message, sizeof(message), "this text would start in the middle of a byte: the sizes before it leave %d bits over", bits);
            efail(p, message);
            break;
        }
        bits = (bits + (format & BYTES_BITS)) % 8;
        eskip_nl(p);
        if (epeek(p)->kind == ETOKEN_COMMA) { eadvance(p); eskip_nl(p); continue; }
        if (epeek(p)->kind != ETOKEN_BYTES_CLOSE) efail(p, "expected ',' or '>>'");
    }
    if (!p->failed && bits != 0) {
        snprintf(message, sizeof(message), "a binary holds whole bytes, and these sizes leave %d bits over (add 0::%d to fill the last byte)", bits, 8 - bits);
        efail(p, message);
    }
    if (p->failed) { expr_free(bytes); return NULL; }
    eadvance(p);
    return bytes;
}

/* [1, 2, 3] and %{"a" => 1, "b" => 2} */
static Expr *eparse_collection(ExParser *p) {
    bool map = epeek(p)->kind == ETOKEN_MAP_OPEN;
    ExTokenKind close = map ? ETOKEN_MAP_CLOSE : ETOKEN_LIST_CLOSE;
    Expr *collection = expr_new(map ? EXPR_MAP : EXPR_LIST, eadvance(p)->line);
    eskip_nl(p);
    while (!p->failed && epeek(p)->kind != close) {
        for (int part = 0; part < (map ? 2 : 1) && !p->failed; part++) {
            if (part == 1) {
                eskip_nl(p);
                if (!eexpect(p, ETOKEN_PAIR, "expected '=>' and the value for this key, like %{\"a\" => 1}")) break;
                eskip_nl(p);
            }
            Expr *item = eparse_expr(p);
            if (!p->failed) expr_list_push(&collection->as.collection.items, item);
        }
        if (p->failed) break;
        eskip_nl(p);
        if (epeek(p)->kind == ETOKEN_COMMA) { eadvance(p); eskip_nl(p); continue; }
        if (epeek(p)->kind != close) efail(p, map ? "expected ',' or '}'" : "expected ',' or ']'");
    }
    if (p->failed) { expr_free(collection); return NULL; }
    eadvance(p);
    return collection;
}

/* try do ... rescue problem ... end, and try do: x rescue: y */
static Expr *eparse_try(ExParser *p) {
    Expr *e = expr_new(EXPR_TRY, eadvance(p)->line);
    if (ecomma_before(p, ETOKEN_DO_KW)) { expr_free(e); return NULL; }
    if (epeek(p)->kind == ETOKEN_DO_KW) {
        for (int part = 0; part < 2; part++) {
            if (part == 1 && (ecomma_before(p, ETOKEN_RESCUE_KW) || epeek(p)->kind != ETOKEN_RESCUE_KW)) {
                efail(p, "a try needs a rescue: try do: x rescue: y");
                break;
            }
            Expr *block = expr_new(EXPR_BLOCK, eadvance(p)->line);
            if (part == 0) e->as.try_expr.body = block; else e->as.try_expr.rescue = block;
            Expr *value = eparse_expr(p);
            if (p->failed) break;
            expr_list_push(&block->as.block.stmts, value);
        }
        if (p->failed) { expr_free(e); return NULL; }
        return e;
    }
    if (!eexpect(p, ETOKEN_DO, "expected 'do' or 'do:'")) { expr_free(e); return NULL; }
    e->as.try_expr.body = eparse_block_until(p, ETOKEN_RESCUE, ETOKEN_END, false);
    if (!p->failed && epeek(p)->kind == ETOKEN_END) efail(p, "a try needs a rescue before its end: the code that runs after an error");
    if (p->failed || !eexpect(p, ETOKEN_RESCUE, "expected 'rescue'")) { expr_free(e); return NULL; }
    if (epeek(p)->kind == ETOKEN_IDENT && ename_is_free(p)) {
        const ExToken *name = eadvance(p);
        if (strcmp(name->text, "_") != 0) e->as.try_expr.name = copy_string(name->text);
    }
    if (!p->failed && epeek(p)->kind != ETOKEN_NEWLINE) efail(p, "after rescue comes a name for the message, or nothing. The code starts on the next line");
    if (!p->failed) e->as.try_expr.rescue = eparse_block_until(p, ETOKEN_END, ETOKEN_END, false);
    if (p->failed || !eexpect(p, ETOKEN_END, "expected 'end'")) { expr_free(e); return NULL; }
    return e;
}

/* print(1.5) and float_sqrt(2) would quietly give a strange number */
static void echeck_call(ExParser *p, const ExToken *at, const Expr *call) {
    const char *name = call->as.call.callee;
    char message[200];
    for (size_t i = 0; i < call->as.call.args.count && i < 2; i++) {
        const Expr *argument = call->as.call.args.items[i];
        char takes = number_kind(name, (int)i);
        if (takes == 'w' && expr_is_float(argument)) {
            bool print = strcmp(name, "print") == 0, text = strcmp(name, "integer_to_string") == 0;
            bool twin = strcmp(name, "absolute") == 0 || strcmp(name, "minimum") == 0 || strcmp(name, "maximum") == 0;   /* there's a float_... of these */
            if (print || text || twin) snprintf(message, sizeof(message), "%s is for whole numbers: use %s%s for a decimal", name, print ? "print_float" : text ? "float_to_string" : "float_", twin ? name : "");
            else snprintf(message, sizeof(message), "%s takes a whole number here, and this is a decimal", name);
        } else if (takes == 'f' && argument->kind == EXPR_INT) {
            snprintf(message, sizeof(message), "%s takes a decimal, and %lld is a whole number: write %lld.0", name, (long long)argument->as.int_value, (long long)argument->as.int_value);
        } else if (takes == 'f' && expr_is_whole(argument)) {
            snprintf(message, sizeof(message), "%s takes a decimal, and this is a whole number: integer_to_float(...) makes a decimal of it", name);
        } else continue;
        efail_at(p, at, message);
        return;
    }
}

/* 1.5 + 2 and 1.5 +. 2: the instruction decides what a word is, and here it's the wrong one for one of them */
static void echeck_operator(ExParser *p, const ExToken *at, const Expr *e) {
    OpKind op = e->as.binary.op;
    const Expr *left = e->as.binary.left, *right = e->as.binary.right;
    char message[200];
    if (op_is_float(op)) {
        const Expr *whole = expr_is_whole(left) ? left : expr_is_whole(right) ? right : NULL;
        if (!whole) return;
        long long number = whole->kind == EXPR_INT ? (long long)whole->as.int_value : 0;
        if (whole->kind == EXPR_INT) snprintf(message, sizeof(message), "%s is for decimals, and %lld is a whole number: write %lld.0", op_symbol(op), number, number);
        else snprintf(message, sizeof(message), "%s is for decimals, and one side is a whole number: integer_to_float(...) makes a decimal of it", op_symbol(op));
    } else {
        bool for_numbers = (op >= OP_PLUS && op <= OP_PERCENT) || (op >= OP_EQ && op <= OP_GE);   /* the bits of a decimal are fine: x >> 52 */
        if (!for_numbers || (!expr_is_float(left) && !expr_is_float(right))) return;
        if (op == OP_PERCENT) snprintf(message, sizeof(message), "%% is for whole numbers, and one side is a decimal");
        else if (at->kind == ETOKEN_ASSIGN_WITH) snprintf(message, sizeof(message), "%s= is for whole numbers, and one side is a decimal: use %s.=", op_symbol(op), op_symbol(op));
        else snprintf(message, sizeof(message), "%s is for whole numbers, and one side is a decimal: use %s.", op_symbol(op), op_symbol(op));
    }
    efail_at(p, at, message);
}

/* import money, import "shop/money". In the tree it's a call: import("money"). So the compiler, --build and melbox need to know only
 * about calls, and only the printer below turns it into "import money" again. */
static Expr *eparse_import(ExParser *p) {
    const ExToken *word = eadvance(p), *name = epeek(p);
    if (name->kind != ETOKEN_IDENT && name->kind != ETOKEN_STRING) {
        efail(p, name->kind == ETOKEN_LPAREN ? "import takes no parentheses: import money" :
                 name->kind == ETOKEN_INTERP ? "import takes a name that's written out, so that --build and melbox can find the file (load_file takes any path)" :
                                               "after import comes the name of a package: import money, or import \"shop/money\"");
        return NULL;
    }
    eadvance(p);
    switch (epeek(p)->kind) {   /* it stands on a line of its own */
        case ETOKEN_NEWLINE: case ETOKEN_EOF: case ETOKEN_END: case ETOKEN_ELSE: case ETOKEN_ELSE_KW: case ETOKEN_RESCUE: case ETOKEN_RESCUE_KW: case ETOKEN_RPAREN: break;
        case ETOKEN_COMMA: efail(p, "one import for each package, each on its own line"); return NULL;
        case ETOKEN_MINUS: case ETOKEN_SLASH: efail(p, "a package's name with a - or / in it goes in quotes: import \"my-tools\", import \"shop/money\""); return NULL;
        case ETOKEN_IDENT:
            efail(p, strcmp(epeek(p)->text, "as") == 0 ? "there's no \"as\": a module keeps the name its package gave it" : "expected newline after import");
            return NULL;
        default: efail(p, "expected newline after import"); return NULL;
    }
    Expr *call = expr_new(EXPR_CALL, word->line);
    call->as.call.callee = copy_string("import");
    Expr *text = expr_new(EXPR_STRING, name->line);
    text->as.string_value = copy_string(name->text);
    expr_list_push(&call->as.call.args, text);
    return call;
}

/* Reads the smallest whole thing: a number, a text, a name, a call, a list, or something in parentheses, and also if, while, case and so on,
 * which have a value too in edit. */
static Expr *eparse_primary_inner(ExParser *p) {
    const ExToken *t = epeek(p);
    if (t->kind == ETOKEN_FLOAT) {
        eadvance(p);
        Expr *e = expr_new(EXPR_FLOAT, t->line);
        e->as.int_value = t->int_value;
        return e;
    }
    if (t->kind == ETOKEN_INT) {
        eadvance(p);
        Expr *e = expr_new(EXPR_INT, t->line);
        e->as.int_value = t->int_value;
        return e;
    }
    /* true, false and nil are the numbers 1, 0 and 0. */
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
        return eparse_interp_string(p, t->text, t->line + (int)t->int_value);
    }
    if (t->kind == ETOKEN_BYTES_OPEN) return eparse_bytes(p);
    if (t->kind == ETOKEN_LIST_OPEN || t->kind == ETOKEN_MAP_OPEN) return eparse_collection(p);
    if (t->kind == ETOKEN_TRY) return eparse_try(p);
    /* @name */
    if (t->kind == ETOKEN_AT) {
        eadvance(p);
        if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "expected attribute name after '@'"); return NULL; }
        Expr *e = expr_new(EXPR_ATTR, t->line);
        e->as.string_value = copy_string(eadvance(p)->text);
        return e;
    }
    if (t->kind == ETOKEN_BAKE) {
        eadvance(p);
        if (!eexpect(p, ETOKEN_LPAREN, "expected '(' after 'bake'")) return NULL;
        eskip_nl(p);
        Expr *inner = eparse_expr(p);
        if (p->failed) return NULL;
        eskip_nl(p);
        if (!eexpect(p, ETOKEN_RPAREN, "expected ')' after bake(...)")) { expr_free(inner); return NULL; }
        Expr *e = expr_new(EXPR_BAKE, t->line);
        e->as.bake_expr.inner = inner;
        return e;
    }
    /* if, and unless, which is an if with "not" around the condition. */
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
        if (ecomma_before(p, ETOKEN_DO_KW)) { expr_free(cond); return NULL; }
        if (epeek(p)->kind == ETOKEN_DO_KW) {
            eadvance(p);
            Expr *then_e = eparse_expr(p);
            if (p->failed) { expr_free(cond); return NULL; }
            Expr *then_b = expr_new(EXPR_BLOCK, t->line);
            expr_list_push(&then_b->as.block.stmts, then_e);
            Expr *else_b = NULL;
            if (ecomma_before(p, ETOKEN_ELSE_KW)) { expr_free(cond); expr_free(then_b); return NULL; }
            if (epeek(p)->kind == ETOKEN_ELSE_KW) {
                eadvance(p);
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
        if (!eexpect(p, ETOKEN_DO, "expected 'do' or 'do:'")) { expr_free(cond); return NULL; }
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
    /* cond do test -> body ... end */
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
    /* case value do pattern -> body ... end */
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
    /* for x in list do ... end, or for key, value in map */
    if (t->kind == ETOKEN_FOR) {
        eadvance(p);
        if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "after for comes a name for the item: for x in list do"); return NULL; }
        if (!ename_is_free(p)) return NULL;
        const char *name = eadvance(p)->text, *value_name = NULL;
        if (epeek(p)->kind == ETOKEN_COMMA) {
            eadvance(p);
            if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "after the comma comes a name for the value: for key, value in map do"); return NULL; }
            if (!ename_is_free(p)) return NULL;
            value_name = eadvance(p)->text;
        }
        if (!eexpect(p, ETOKEN_IN, "expected 'in' after the name: for x in list do")) return NULL;
        const ExToken *list_at = epeek(p);
        Expr *list = eparse_expr(p);
        if (p->failed) return NULL;
        if (value_name && expr_is_range(list)) { expr_free(list); efail_at(p, list_at, "a range gives one number each time: for i in range(5) do"); return NULL; }
        Expr *body = eparse_do_body(p);
        if (p->failed) { expr_free(list); return NULL; }
        Expr *e = expr_new(EXPR_FOR, t->line);
        e->as.for_expr.name = copy_string(name);
        e->as.for_expr.value_name = value_name ? copy_string(value_name) : NULL;
        e->as.for_expr.list = list;
        e->as.for_expr.body = body;
        return e;
    }
    /* while condition do ... end */
    if (t->kind == ETOKEN_WHILE) {
        eadvance(p);
        Expr *cond = eparse_expr(p);
        if (p->failed) return NULL;
        Expr *body = eparse_do_body(p);
        if (p->failed) { expr_free(cond); return NULL; }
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
    if (t->kind == ETOKEN_BREAK) {
        eadvance(p);
        return expr_new(EXPR_BREAK, t->line);
    }
    if (t->kind == ETOKEN_CONTINUE) {
        eadvance(p);
        return expr_new(EXPR_CONTINUE, t->line);
    }
    if (t->kind == ETOKEN_FUNC) return eparse_func(p, t->text);
    if (t->kind == ETOKEN_IMPORT) return eparse_import(p);
    /* return, with or without a value behind it in the same line */
    if (t->kind == ETOKEN_RETURN) {
        eadvance(p);
        ExTokenKind next = epeek(p)->kind;
        bool alone = next == ETOKEN_NEWLINE || next == ETOKEN_EOF || next == ETOKEN_END || next == ETOKEN_ELSE ||
                     next == ETOKEN_ELSE_KW || next == ETOKEN_RPAREN || next == ETOKEN_COMMA || next == ETOKEN_BYTES_CLOSE ||
                     next == ETOKEN_LIST_CLOSE || next == ETOKEN_MAP_CLOSE || next == ETOKEN_RESCUE || next == ETOKEN_RESCUE_KW;
        Expr *value = alone ? NULL : eparse_expr(p);
        if (p->failed) return NULL;
        Expr *e = expr_new(EXPR_RETURN, t->line);
        e->as.return_expr.value = value;
        return e;
    }
    /* alter name(patterns) do ... end */
    if (t->kind == ETOKEN_ALTER) {
        eadvance(p);
        if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "expected function name after 'alter'"); return NULL; }
        if (!ename_is_free(p)) return NULL;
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
    /* ( ... ): only says what belongs together, so nothing of it stays in the tree. */
    if (t->kind == ETOKEN_LPAREN) {
        eadvance(p);
        eskip_nl(p);
        Expr *inner = eparse_expr(p);
        if (p->failed) return NULL;
        eskip_nl(p);
        if (!eexpect(p, ETOKEN_RPAREN, "expected ')'")) { expr_free(inner); return NULL; }
        return inner;
    }
    /* A name: with ( behind it a call, else a variable. x = 5 is seen later, in eparse_expr_inner. */
    if (t->kind == ETOKEN_IDENT) {
        if (is_special_name(t->text) && epeek_at(p, 1)->kind == ETOKEN_LPAREN) {
            efail(p, "this is a value, not a function: leave out the ( )");
            return NULL;
        }
        if (epeek_at(p, 1)->kind != ETOKEN_LPAREN && !ename_is_plain(p)) return NULL;
        char *name = copy_string(eadvance(p)->text);
        if (epeek(p)->kind == ETOKEN_LPAREN) {
            Expr *call = expr_new(EXPR_CALL, t->line);
            call->as.call.callee = name;
            bool piped = p->piped;
            p->piped = false;        /* not for the calls in the ( ) */
            if (eparse_arguments(p, &call->as.call.args) && !piped) echeck_call(p, t, call);   /* eparse_pipe checks the others */
            if (p->failed) { expr_free(call); return NULL; }
            return call;
        }
        Expr *var = expr_new(EXPR_VAR, t->line);
        var->as.var.name = name;
        var->as.var.is_alterable = false;
        return var;
    }
    efail_expression(p);
    return NULL;
}

/* The same, and counts how deep the tree gets. */
static Expr *eparse_primary(ExParser *p) {
    if (epeek(p)->kind != ETOKEN_IDENT) p->piped = false;   /* only for a call right here, not for one inside of something else */
    bool in_parentheses = epeek(p)->kind == ETOKEN_LPAREN;   /* they leave nothing in the tree */
    int outer = p->height;
    p->height = 0;
    Expr *e = eparse_primary_inner(p);
    if (!in_parentheses) p->height++;
    while (!p->failed && epeek(p)->kind == ETOKEN_DOT) {   /* address.(arguments) */
        if (p->height >= EDIT_MAX_NESTING) { efail_nesting(p); break; }
        Expr *call = expr_new(EXPR_CALL_ADDRESS, eadvance(p)->line);
        call->as.call_address.target = e;
        e = call;
        eparse_arguments(p, &call->as.call_address.args);
        p->height++;
    }
    p->height = etaller(outer, p->height);
    if (p->failed) { expr_free(e); return NULL; }
    return e;
}

/* Which operator a sign stands for. */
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
        case ETOKEN_FLOAT_PLUS: return OP_FLOAT_PLUS; case ETOKEN_FLOAT_MINUS: return OP_FLOAT_MINUS;
        case ETOKEN_FLOAT_STAR: return OP_FLOAT_STAR; case ETOKEN_FLOAT_SLASH: return OP_FLOAT_SLASH;
        case ETOKEN_FLOAT_EQ:   return OP_FLOAT_EQ;   case ETOKEN_FLOAT_NEQ:   return OP_FLOAT_NEQ;
        case ETOKEN_FLOAT_LT:   return OP_FLOAT_LT;   case ETOKEN_FLOAT_LE:    return OP_FLOAT_LE;
        case ETOKEN_FLOAT_GT:   return OP_FLOAT_GT;   case ETOKEN_FLOAT_GE:    return OP_FLOAT_GE;
        default:        return OP_NONE;
    }
}

/* Reads -x, not x and the like. They can be repeated, so it calls itself. */
static Expr *eparse_unary(ExParser *p) {
    if (epeek(p)->kind == ETOKEN_MINUS || epeek(p)->kind == ETOKEN_FLOAT_MINUS || epeek(p)->kind == ETOKEN_NOT || epeek(p)->kind == ETOKEN_BANG) {
        const ExToken *t = eadvance(p);
        eskip_line_end(p);
        Expr *op = eenter(p) ? eparse_unary(p) : NULL;
        eleave(p);
        if (p->failed) { expr_free(op); return NULL; }
        if (op->kind == EXPR_FLOAT && (t->kind == ETOKEN_MINUS || t->kind == ETOKEN_FLOAT_MINUS)) {   /* -1.5 is one number */
            op->as.int_value = word_of(-float_of(op->as.int_value));
            return op;
        }
        if (t->kind == ETOKEN_MINUS && expr_is_float(op)) efail_at(p, t, "- is for whole numbers, and this is a decimal: use -.");
        if (t->kind == ETOKEN_FLOAT_MINUS && expr_is_whole(op)) {
            efail_at(p, t, op->kind == EXPR_INT ? "a decimal needs a digit before its point: -0.5" : "-. is for decimals, and this is a whole number: use -");
        }
        if (p->failed) { expr_free(op); return NULL; }
        Expr *e = expr_new(EXPR_UNARY, t->line);
        e->as.unary.op = t->kind == ETOKEN_MINUS ? OP_MINUS : t->kind == ETOKEN_FLOAT_MINUS ? OP_FLOAT_MINUS : OP_NOT;
        e->as.unary.operand = op;
        p->height++;
        return e;
    }
    return eparse_primary(p);
}

/* How tightly each operator holds its two sides (0: not an operator between two values). */
static int eprecedence(ExTokenKind kind) {
    switch (kind) {
        case ETOKEN_OR:    return 1;
        case ETOKEN_AND:   return 2;
        case ETOKEN_BAR:   return 3;
        case ETOKEN_CARET: return 4;
        case ETOKEN_AMP:   return 5;
        case ETOKEN_EQ: case ETOKEN_NEQ: case ETOKEN_FLOAT_EQ: case ETOKEN_FLOAT_NEQ: return 6;
        case ETOKEN_LT: case ETOKEN_LE: case ETOKEN_GT: case ETOKEN_GE:
        case ETOKEN_FLOAT_LT: case ETOKEN_FLOAT_LE: case ETOKEN_FLOAT_GT: case ETOKEN_FLOAT_GE: return 7;
        case ETOKEN_SHL: case ETOKEN_SHR: case ETOKEN_USHR: return 8;
        case ETOKEN_PLUS: case ETOKEN_MINUS: case ETOKEN_CONCAT: case ETOKEN_FLOAT_PLUS: case ETOKEN_FLOAT_MINUS: return 9;
        case ETOKEN_STAR: case ETOKEN_SLASH: case ETOKEN_PERCENT: case ETOKEN_FLOAT_STAR: case ETOKEN_FLOAT_SLASH: return 10;
        default: return 0;
    }
}

/* A line that ends in one of these goes on on the next line. */
static bool ejoins_lines(ExTokenKind before) {
    return eprecedence(before) > 0 || before == ETOKEN_ASSIGN || before == ETOKEN_ASSIGN_WITH || before == ETOKEN_PIPE || before == ETOKEN_NOT || before == ETOKEN_BANG;
}

/* Values joined by operators that hold at least as tightly as "lowest". a - b - c is (a - b) - c. */
static Expr *eparse_binary(ExParser *p, int lowest) {
    Expr *l = eparse_unary(p);
    while (!p->failed && eprecedence(epeek(p)->kind) >= lowest) {
        if (p->height >= EDIT_MAX_NESTING) { efail_nesting(p); break; }
        const ExToken *op = eadvance(p);
        eskip_line_end(p);
        int left_height = p->height;
        p->height = 0;
        Expr *r = eparse_binary(p, eprecedence(op->kind) + 1);
        p->height = etaller(left_height, p->height) + 1;
        if (p->failed) { expr_free(r); break; }
        Expr *b = expr_new(EXPR_BINARY, op->line);
        b->as.binary.op = etoken_to_op(op->kind);
        b->as.binary.left = l;
        b->as.binary.right = r;
        l = b;
        echeck_operator(p, op, b);
    }
    if (p->failed) { expr_free(l); return NULL; }
    return l;
}

/* x |> f(y) becomes f(x, y) here, in the tree. Nothing after the parser knows that there are pipes. */
static Expr *eparse_pipe(ExParser *p) {
    Expr *l = eparse_binary(p, 1);
    while (!p->failed && epeek(p)->kind == ETOKEN_PIPE) {
        if (p->height >= EDIT_MAX_NESTING) { efail_nesting(p); expr_free(l); return NULL; }
        const ExToken *pipe = eadvance(p);
        eskip_nl(p);
        p->piped = true;
        Expr *r = eparse_primary(p);
        p->piped = false;
        if (p->failed) { expr_free(l); return NULL; }
        if (r->kind == EXPR_CALL) { expr_list_prepend(&r->as.call.args, l); l = r; }
        else if (r->kind == EXPR_CALL_ADDRESS) { expr_list_prepend(&r->as.call_address.args, l); l = r; }
        else if (r->kind == EXPR_VAR) {
            Expr *c = expr_new(EXPR_CALL, r->line);
            c->as.call.callee = copy_string(r->as.var.name);
            expr_list_push(&c->as.call.args, l);
            expr_free(r); l = c;
        } else { expr_free(l); expr_free(r); efail(p, "right side of '|>' must be a call"); return NULL; }
        if (l->kind == EXPR_CALL) echeck_call(p, pipe, l);
        if (p->failed) { expr_free(l); return NULL; }
        p->height++;
    }
    return l;
}

/* Reads any expression, starting with what binds the least: assignments, then pipes, then operators. */
static Expr *eparse_expr_inner(ExParser *p) {
    if ((epeek(p)->kind == ETOKEN_BYTES_OPEN && ebytes_match_ahead(p)) || (epeek(p)->kind == ETOKEN_LIST_OPEN && elist_match_ahead(p))) {
        Expr *e = expr_new(EXPR_MATCH, epeek(p)->line);
        e->as.match.pattern = eparse_pattern(p);
        if (!p->failed) {
            eadvance(p);
            eskip_line_end(p);
            e->as.match.value = eparse_expr(p);
        }
        if (p->failed) { expr_free(e); return NULL; }
        p->height++;
        return e;
    }
    if (epeek(p)->kind == ETOKEN_IDENT && epeek_at(p, 1)->kind == ETOKEN_ASSIGN) {
        if ((!is_settable_special_name(epeek(p)->text) && !ename_is_free(p)) || !ename_is_plain(p)) return NULL;
        const ExToken *id = eadvance(p); eadvance(p);
        eskip_line_end(p);
        Expr *value = eparse_expr(p);
        if (p->failed) return NULL;
        Expr *a = expr_new(EXPR_ASSIGN, id->line);
        a->as.assign.name = copy_string(id->text);
        a->as.assign.is_alterable = false;
        a->as.assign.value = value;
        p->height++;
        return a;
    }
    bool attribute = epeek(p)->kind == ETOKEN_AT && epeek_at(p, 1)->kind == ETOKEN_IDENT;
    if ((attribute || epeek(p)->kind == ETOKEN_IDENT) && epeek_at(p, attribute ? 2 : 1)->kind == ETOKEN_ASSIGN_WITH) {   /* x += 1 is x = x + 1 */
        if (!attribute && (!ename_is_free(p) || !ename_is_plain(p))) return NULL;
        int line = eadvance(p)->line;
        const char *name = p->tokens->items[attribute ? p->pos++ : p->pos - 1].text;
        const ExToken *operator = eadvance(p);
        eskip_line_end(p);
        Expr *value = eparse_expr(p);
        if (p->failed) return NULL;
        Expr *before = expr_new(attribute ? EXPR_ATTR : EXPR_VAR, line);
        if (attribute) before->as.string_value = copy_string(name); else before->as.var.name = copy_string(name);
        Expr *joined = expr_new(EXPR_BINARY, line);
        joined->as.binary.op = etoken_to_op((ExTokenKind)operator->int_value);
        joined->as.binary.left = before;
        joined->as.binary.right = value;
        echeck_operator(p, operator, joined);
        if (p->failed) { expr_free(joined); return NULL; }
        Expr *e = expr_new(attribute ? EXPR_ATTR_SET : EXPR_ASSIGN, line);
        if (attribute) { e->as.attr_set.name = copy_string(name); e->as.attr_set.value = joined; }
        else { e->as.assign.name = copy_string(name); e->as.assign.value = joined; }
        p->height += 2;
        return e;
    }
    if (epeek(p)->kind == ETOKEN_AT && epeek_at(p, 1)->kind == ETOKEN_IDENT && epeek_at(p, 2)->kind == ETOKEN_ASSIGN) {
        const ExToken *at_t = eadvance(p);
        const ExToken *id = eadvance(p);
        eadvance(p);
        eskip_line_end(p);
        Expr *value = eparse_expr(p);
        if (p->failed) return NULL;
        Expr *e = expr_new(EXPR_ATTR_SET, at_t->line);
        e->as.attr_set.name = copy_string(id->text);
        e->as.attr_set.value = value;
        p->height++;
        return e;
    }
    return eparse_pipe(p);
}

/* The same, with the depth checked. */
static Expr *eparse_expr(ExParser *p) {
    int outer = p->height;
    p->height = 0;
    Expr *e = eenter(p) ? eparse_expr_inner(p) : NULL;
    eleave(p);
    if (!p->failed && p->height > EDIT_MAX_NESTING) efail_nesting(p);
    p->height = etaller(outer, p->height);
    if (p->failed) { expr_free(e); return NULL; }
    return e;
}

/* Does the name still fit when the module's is in front of it? */
static bool ein_module(ExParser *p, const char *name) {
    if (!p->module || strlen(p->module) + 1 + strlen(name) < EDIT_MAX_NAME) return true;
    char message[120];
    snprintf(message, sizeof(message), "this name is too long together with its module's (at most %d characters)", EDIT_MAX_NAME - 1);
    efail(p, message);
    return false;
}

/* Reads def name(patterns) when guard do ... end. Each def is one clause; those with the same name and count of parameters are put together in
 * program_add_clause. */
static bool eparse_def(ExParser *p, Program *out) {
    eadvance(p); /* consume def */
    if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "expected function name after 'def'"); return false; }
    if (!ename_is_free(p) || !ein_module(p, epeek(p)->text)) return false;
    if (p->module && strchr(epeek(p)->text, '.')) { efail(p, "inside a module the name of a function goes without the module's: def add(a, b) do"); return false; }
    char full[EDIT_MAX_NAME * 2 + 2];
    snprintf(full, sizeof(full), "%s%s%s", p->module ? p->module : "", p->module ? "." : "", eadvance(p)->text);
    char *name = copy_string(full);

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
    program_add_clause(out, name, true, clause);
    free(name);
    return true;
}

/* Reads one thing outside any function: a def, a defmodule, or a line to run. */
static bool eparse_toplevel(ExParser *p, Program *out) {
    if (epeek(p)->kind == ETOKEN_DEF) return eparse_def(p, out);
    if (epeek(p)->kind == ETOKEN_DEFMODULE) {
        eadvance(p);
        const char *name = epeek(p)->text;
        if (epeek(p)->kind != ETOKEN_IDENT) { efail(p, "expected module name"); return false; }
        const char *last = strrchr(name, '.');
        if (!isupper((unsigned char)*(last ? last + 1 : name))) { efail(p, "a module's name starts with a capital letter: defmodule Money do"); return false; }
        if (!ein_module(p, name)) return false;
        const char *outer = p->module;
        char module[EDIT_MAX_NAME * 2 + 2];
        snprintf(module, sizeof(module), "%s%s%s", outer ? outer : "", outer ? "." : "", name);
        eadvance(p);
        if (!eexpect(p, ETOKEN_DO, "expected 'do'")) return false;
        p->module = module;
        size_t first_line = out->top_stmts.count;
        eskip_nl(p);
        while (!p->failed && epeek(p)->kind != ETOKEN_END && epeek(p)->kind != ETOKEN_EOF) {
            bool ok = eenter(p) && eparse_toplevel(p, out);
            eleave(p);
            if (ok && epeek(p)->kind == ETOKEN_NEWLINE) eskip_nl(p);
            else if (ok && epeek(p)->kind != ETOKEN_END && epeek(p)->kind != ETOKEN_EOF) efail(p, "expected newline or 'end'");
        }
        p->module = outer;
        if (out->top_stmts.count > first_line) {   /* what stands in the module itself: its names are found at the end of the file */
            p->ranges = realloc(p->ranges, (p->range_count + 1) * sizeof(ModuleRange));
            if (!p->ranges) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
            ModuleRange *range = &p->ranges[p->range_count++];
            *range = (ModuleRange){ .first = first_line, .end = out->top_stmts.count };
            snprintf(range->module, sizeof(range->module), "%.*s", EDIT_MAX_NAME - 1, module);
        }
        return !p->failed && eexpect(p, ETOKEN_END, "expected 'end'");
    }
    if (epeek(p)->kind == ETOKEN_AT && epeek_at(p, 1)->kind == ETOKEN_IDENT) {
        ExTokenKind after = epeek_at(p, 2)->kind;
        if (after != ETOKEN_ASSIGN && after != ETOKEN_ASSIGN_WITH && after != ETOKEN_NEWLINE && after != ETOKEN_EOF &&
            after != ETOKEN_PIPE && after != ETOKEN_DOT && eprecedence(after) == 0) {   /* @limit 10 */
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

bool (*syntax_is_builtin_call)(const char *name, size_t argument_count);

/* What own_name_exists needs. The first two are only read; the parser isn't const, because an error is noted in it. */
typedef struct { const Program *program; const ExprList *own_attributes; ExParser *parser; } FindOwn;

/* Is "Money.add" with this many arguments in the file? An @name belongs to a module that gives it a value outside its functions. */
static bool own_name_exists(void *context, const char *full_name, const char *name, int arity, int line) {
    const FindOwn *in = context;
    if (arity < 0) {
        for (size_t i = 0; i < in->own_attributes->count; i++) if (strcmp(in->own_attributes->items[i]->as.string_value, full_name) == 0) return true;
        return false;
    }
    for (size_t i = 0; i < in->program->def_count; i++) {
        const FnDef *fn = in->program->defs[i];
        if (fn->param_count != arity || strcmp(fn->name, full_name) != 0) continue;
        if (syntax_is_builtin_call && syntax_is_builtin_call(name, (size_t)arity) && !in->parser->failed) {
            snprintf(in->parser->error, in->parser->error_size, "line %d: this %s(...) could be %s or edit's own %s: write %s(...), or give yours another name",
                     line, name, full_name, name, full_name);
            in->parser->failed = true;
        }
        return true;
    }
    return false;
}

/* A plain add(1, 2) in a module becomes Money.add(1, 2). That needs the whole file: the function can come later in it. */
static void eresolve_modules(ExParser *p, Program *out) {
    ExprList attributes = { 0 };
    FindOwn in = { .program = out, .own_attributes = &attributes, .parser = p };
    /* the module that each line is in, or NULL. Not an array on the stack: a program with a million lines has a million of them */
    const char **modules = calloc(out->top_stmts.count + 1, sizeof(*modules));
    if (!modules) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    for (size_t i = 0; i < out->top_stmts.count; i++) {
        for (size_t r = 0; r < p->range_count && !modules[i]; r++) if (i >= p->ranges[r].first && i < p->ranges[r].end) modules[i] = p->ranges[r].module;
        const Expr *line = out->top_stmts.items[i];
        if (!modules[i] || line->kind != EXPR_ATTR_SET) continue;
        char full[EDIT_MAX_NAME * 2 + 2];
        snprintf(full, sizeof(full), "%s.%s", modules[i], line->as.attr_set.name);
        Expr *own = expr_new(EXPR_ATTR, line->line);
        own->as.string_value = copy_string(full);
        expr_list_push(&attributes, own);
    }
    for (size_t i = 0; i < out->top_stmts.count; i++) if (modules[i]) expr_resolve_names(out->top_stmts.items[i], modules[i], own_name_exists, &in);
    for (size_t i = 0; i < out->def_count; i++) fndef_resolve_names(out->defs[i], own_name_exists, &in);
    for (size_t i = 0; i < attributes.count; i++) expr_free(attributes.items[i]);
    free(attributes.items);
    free(modules);
}

/* Step 2 of reading a program: from tokens to a tree. The rest of edit only sees this function, through SYNTAX_ELIXIR below. */
static bool elixir_parse(const char *source, Program *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    ExTokenList tokens;
    if (!elixir_tokenize(source, 1, &tokens, error, error_size)) return false;
    ExParser p = { .tokens = &tokens, .pos = 0, .error = error, .error_size = error_size };
    eskip_nl(&p);
    while (!p.failed && epeek(&p)->kind != ETOKEN_EOF) {
        if (!eparse_toplevel(&p, out)) break;
        if (epeek(&p)->kind == ETOKEN_NEWLINE) eskip_nl(&p);
        else if (epeek(&p)->kind != ETOKEN_EOF) { efail_newline(&p, "expected newline"); break; }
    }
    if (!p.failed) eresolve_modules(&p, out);
    free(p.ranges);
    etoken_free(&tokens);
    if (p.failed) { program_free(out); return false; }
    return true;
}

/* ---------- Elixir Plugin Pretty-Printer ---------- */

/* Two spaces for each level. */
static void eprint_indent(FILE *out, int depth) {
    for (int i = 0; i < depth; i++) fputs("  ", out);
}

static void eprint_expr(FILE *out, const Expr *e, int indent);

/* One side of an operator. x = 5 and return 5 take in everything after them, so they need parentheses. */
static void eprint_operand(FILE *out, const Expr *e, int indent) {
    bool open_ended = e->kind == EXPR_ASSIGN || e->kind == EXPR_ATTR_SET || e->kind == EXPR_RETURN || e->kind == EXPR_MATCH;
    if (open_ended) fputc('(', out);
    eprint_expr(out, e, indent);
    if (open_ended) fputc(')', out);
}

/* Prints (a, b, c). */
static void eprint_arguments(FILE *out, const ExprList *arguments, int indent) {
    fputc('(', out);
    for (size_t i = 0; i < arguments->count; i++) {
        if (i > 0) fputs(", ", out);
        eprint_expr(out, arguments->items[i], indent);
    }
    fputc(')', out);
}

/* What's between the quotes of a text, so that it reads back the same */
static void eprint_text(FILE *out, const char *text) {
    for (const char *s = text; *s; s++) {
        unsigned char byte = (unsigned char)*s;   /* "byte < 32" below is for control characters. A negative char would count as one */
        if (*s == '\n') fputs("\\n", out);
        else if (*s == '\t') fputs("\\t", out);
        else if (*s == '\r') fputs("\\r", out);
        else if (byte == 27) fputs("\\e", out);
        else if (byte < 32 || byte == 127) fprintf(out, "\\x%02x", byte);
        else if (*s == '\\') fputs("\\\\", out);
        else if (*s == '"') fputs("\\\"", out);
        else if (*s == '#' && (s[1] == '{' || s[1] == '\0')) fputs("\\#", out);   /* text, not #{...} */
        else fputc(*s, out);
    }
}

/* import money, or with quotes where the name isn't an ordinary word: import "shop/money" */
static void eprint_import(FILE *out, const char *name) {
    bool word = ex_id_start(name[0]) && ex_keyword(name, strlen(name)) == ETOKEN_IDENT;
    for (const char *c = name; *c; c++) word = word && ex_id_cont(*c);
    fputs(word ? "import " : "import \"", out);
    eprint_text(out, name);
    if (!word) fputc('"', out);
}

/* func x -> x * 2 end, on one line when there's one line in it.
 * Expr *const *patterns: the array of a node or of a clause. When C passes an array it passes the address of its first item, and an item is
 * an "Expr *" here. The const in the middle: the addresses in that array stay as they are. */
static void eprint_func(FILE *out, const char *word, Expr *const *patterns, int count, const Expr *guard, const Expr *body, int indent) {
    fputs(word, out);
    for (int i = 0; i < count; i++) {
        fputs(i ? ", " : " ", out);
        eprint_expr(out, patterns[i], indent);
    }
    if (guard) { fputs(" when ", out); eprint_expr(out, guard, indent); }
    fputs(" ->", out);
    char *line = NULL;
    size_t length = 0;
    if (body->kind == EXPR_BLOCK && body->as.block.stmts.count == 1) {
        FILE *stream = open_memstream(&line, &length);
        if (!stream) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        eprint_expr(stream, body->as.block.stmts.items[0], indent + 1);
        fclose(stream);
    }
    bool operator = line && body->as.block.stmts.items[0]->kind == EXPR_BINARY;   /* (x * 2), and here x * 2 is as clear */
    if (line && !strchr(line, '\n')) fprintf(out, " %.*s end", (int)length - (operator ? 2 : 0), line + (operator ? 1 : 0));
    else {
        fputc('\n', out);
        eprint_expr(out, body, indent + 1);
        eprint_indent(out, indent);
        fputs("end", out);
    }
    free(line);
}

/* Prints a tree as code again, for source(:f) and :history. What it prints has to give the same tree when it's read, and the tests check that.
 * So a new kind of node needs a case here too. */
static void eprint_expr(FILE *out, const Expr *e, int indent) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_INT:    fprintf(out, "%lld", (long long)e->as.int_value); break;
        case EXPR_FLOAT: {
            double number = float_of(e->as.int_value);
            char text[40];
            float_to_text(number, text, sizeof(text));
            if (number - number == 0) fputs(text, out);
            else fputs(number != number ? "(0.0 /. 0.0)" : number > 0 ? "(1.0 /. 0.0)" : "(-1.0 /. 0.0)", out);   /* these can't be written as numbers */
            break;
        }
        case EXPR_ATOM:   fprintf(out, ":%s", e->as.string_value); break;
        case EXPR_STRING:
            fputc('"', out); eprint_text(out, e->as.string_value); fputc('"', out);
            break;
        case EXPR_VAR:      fputs(e->as.var.name, out); break;
        case EXPR_ATTR:     fprintf(out, "@%s", e->as.string_value); break;
        case EXPR_ATTR_SET: fprintf(out, "@%s = ", e->as.attr_set.name); eprint_expr(out, e->as.attr_set.value, indent); break;
        case EXPR_BREAK:    fputs("break", out); break;
        case EXPR_CONTINUE: fputs("continue", out); break;
        /* "a #{x} b": the texts as they are, everything else in #{...} */
        case EXPR_JOIN:
            fputc('"', out);
            for (size_t i = 0; i < e->as.collection.items.count; i++) {
                const Expr *item = e->as.collection.items.items[i];
                if (item->kind == EXPR_STRING) { eprint_text(out, item->as.string_value); continue; }
                fputs("#{", out); eprint_expr(out, item, indent); fputc('}', out);
            }
            fputc('"', out);
            break;
        case EXPR_MATCH: eprint_expr(out, e->as.match.pattern, indent); fputs(" = ", out); eprint_expr(out, e->as.match.value, indent); break;
        case EXPR_FUNC:
            eprint_func(out, e->as.alter_expr.target_name, e->as.alter_expr.patterns, e->as.alter_expr.param_count, e->as.alter_expr.guard, e->as.alter_expr.body, indent);
            break;
        case EXPR_RETURN:
            fputs("return", out);
            if (e->as.return_expr.value) { fputc(' ', out); eprint_expr(out, e->as.return_expr.value, indent); }
            break;
        case EXPR_UNARY:    fputs(e->as.unary.op == OP_NOT ? "not " : e->as.unary.op == OP_FLOAT_MINUS ? "-." : "-", out); eprint_operand(out, e->as.unary.operand, indent); break;
        /* Always with parentheses, so nobody has to know which operator goes first. "| rest" at the end of a list is an operator inside, too. */
        case EXPR_BINARY:
            if (e->as.binary.op == OP_REST) { eprint_expr(out, e->as.binary.left, indent); fprintf(out, " | %s", e->as.binary.right->as.var.name); break; }
            fputc('(', out); eprint_operand(out, e->as.binary.left, indent);
            fprintf(out, " %s ", op_symbol(e->as.binary.op));
            eprint_operand(out, e->as.binary.right, indent); fputc(')', out);
            break;
        /* import is a call inside, but a line of its own in the language. */
        case EXPR_CALL:
            if (strcmp(e->as.call.callee, "import") == 0 && e->as.call.args.count == 1 && e->as.call.args.items[0]->kind == EXPR_STRING) {
                eprint_import(out, e->as.call.args.items[0]->as.string_value);
                break;
            }
            fputs(e->as.call.callee, out);
            eprint_arguments(out, &e->as.call.args, indent);
            break;
        /* f.(x). What's in front of the dot needs parentheses, except for the kinds in "plain". */
        case EXPR_CALL_ADDRESS: {
            const Expr *target = e->as.call_address.target;
            bool plain = target->kind == EXPR_VAR || target->kind == EXPR_CALL || target->kind == EXPR_CALL_ADDRESS ||
                         target->kind == EXPR_ATTR || target->kind == EXPR_BAKE || target->kind == EXPR_BINARY;
            if (!plain) fputc('(', out);
            eprint_expr(out, target, indent);
            if (!plain) fputc(')', out);
            fputc('.', out);
            eprint_arguments(out, &e->as.call_address.args, indent);
            break;
        }
        /* <<a, b::16-little>>. 8 bits is what a number has without a format, so that isn't written. */
        case EXPR_BYTES:
            fputs("<<", out);
            for (size_t i = 0; i < e->as.bytes.items.count; i++) {
                const Expr *item = e->as.bytes.items.items[i];
                uint16_t format = e->as.bytes.formats[i];
                if (i > 0) fputs(", ", out);
                eprint_operand(out, item, indent);
                if (format & BYTES_BINARY) {
                    if (!expr_is_text(item)) fputs("::binary", out);
                    if (format & BYTES_SIZED) { fputs("-size(", out); eprint_expr(out, e->as.bytes.sizes[i], indent); fputc(')', out); }
                }
                else if (format != 8 || expr_is_text(item)) {
                    fprintf(out, "::%d%s%s%s", format & BYTES_BITS, format & BYTES_LITTLE ? "-little" : "", format & BYTES_SIGNED ? "-signed" : "", format & BYTES_FLOAT ? "-float" : "");
                }
            }
            fputs(">>", out);
            break;
        case EXPR_ASSIGN: fprintf(out, "%s = ", e->as.assign.name); eprint_expr(out, e->as.assign.value, indent); break;
        /* From here on the ones with lines in them. "indent" says how deep they are, 2 spaces for each step. */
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
        case EXPR_FOR:
            fprintf(out, "for %s%s%s in ", e->as.for_expr.name, e->as.for_expr.value_name ? ", " : "", e->as.for_expr.value_name ? e->as.for_expr.value_name : ""); eprint_expr(out, e->as.for_expr.list, indent); fputs(" do\n", out);
            eprint_expr(out, e->as.for_expr.body, indent + 1);
            eprint_indent(out, indent); fputs("end", out);
            break;
        case EXPR_WHILE:
            fputs("while ", out); eprint_expr(out, e->as.while_expr.cond, indent); fputs(" do\n", out);
            eprint_expr(out, e->as.while_expr.body, indent + 1);
            eprint_indent(out, indent); fputs("end", out);
            break;
        /* A map keeps its keys and values in one row: key, value, key, value. */
        case EXPR_LIST:
        case EXPR_MAP: {
            bool map = e->kind == EXPR_MAP;
            fputs(map ? "%{" : "[", out);
            for (size_t i = 0; i < e->as.collection.items.count; i++) {
                if (i > 0) fputs(map && i % 2 == 1 ? " => " : ", ", out);
                eprint_operand(out, e->as.collection.items.items[i], indent);
            }
            fputs(map ? "}" : "]", out);
            break;
        }
        case EXPR_TRY:
            fputs("try do\n", out); eprint_expr(out, e->as.try_expr.body, indent + 1);
            eprint_indent(out, indent); fputs("rescue", out);
            if (e->as.try_expr.name) fprintf(out, " %s", e->as.try_expr.name);
            fputc('\n', out); eprint_expr(out, e->as.try_expr.rescue, indent + 1);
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
            fputs("bake(", out); eprint_expr(out, e->as.bake_expr.inner, indent); fputc(')', out);
            break;
    }
}

/* One expression as a text, for messages. The caller frees it. */
char *expr_to_text(const Expr *expr) {
    char *text = NULL;
    size_t length = 0;
    FILE *stream = open_memstream(&text, &length);
    if (!stream) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    eprint_expr(stream, expr, 0);
    fclose(stream);
    if (expr->kind == EXPR_BINARY && length >= 2 && text[0] == '(') {   /* (x == 2): here x == 2 is as clear */
        memmove(text, text + 1, length - 2);
        text[length - 2] = '\0';
    }
    return text;
}

/* Prints a function with all its clauses. */
static void elixir_print_fndef(FILE *out, const FnDef *fn) {
    for (size_t c = 0; c < fn->clause_count; c++) {
        const FnClause *clause = &fn->clauses[c];
        if (fn->is_func) {
            eprint_func(out, fn->name, clause->patterns, clause->param_count, clause->guard, clause->body, 0);
            fputc('\n', out);
            continue;
        }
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

/* For the prompt: is something still open in this text, so that it should wait for more lines? More than 0 means yes. */
static int elixir_incomplete_depth(const char *source) {
    ExTokenList tokens;
    char dummy[64];   /* the message has to go somewhere, and nobody reads it: whoever types isn't done yet */
    if (!elixir_tokenize(source, 1, &tokens, dummy, sizeof(dummy))) return tokens.open_text ? 1 : 0;
    int blocks = 0, parentheses = 0, binaries = 0, brackets = 0, funcs = 0;   /* with a sign: one "end" too many makes -1, not open */
    ExTokenKind last = ETOKEN_EOF;
    for (size_t i = 0; i < tokens.count; i++) {
        ExTokenKind kind = tokens.items[i].kind;
        if (kind != ETOKEN_EOF && (kind != ETOKEN_NEWLINE || tokens.items[i].int_value)) last = kind;
        if (kind == ETOKEN_FUNC) funcs++;
        else if (kind == ETOKEN_ARROW && funcs > 0) { funcs--; blocks++; }   /* its end closes it */
        else if (kind == ETOKEN_NEWLINE && parentheses == 0) funcs = 0;
        else if (kind == ETOKEN_DO) blocks++;
        else if (kind == ETOKEN_END) blocks--;
        else if (kind == ETOKEN_BYTES_OPEN) binaries++;
        else if (kind == ETOKEN_BYTES_CLOSE) binaries--;
        else if (kind == ETOKEN_LIST_OPEN || kind == ETOKEN_MAP_OPEN) brackets++;
        else if (kind == ETOKEN_LIST_CLOSE || kind == ETOKEN_MAP_CLOSE) brackets--;
        else if (kind == ETOKEN_LPAREN) parentheses++;
        else if (kind == ETOKEN_RPAREN && --parentheses < 0) break;   /* a stray ')': let the parser say so */
    }
    etoken_free(&tokens);
    if (parentheses < 0) return 0;
    return blocks > 0 || parentheses > 0 || binaries > 0 || brackets > 0 || ejoins_lines(last) ? 1 : 0;
}

const SyntaxFrontend SYNTAX_ELIXIR = {
    .name             = "elixir",
    .parse            = elixir_parse,
    .print_fndef      = elixir_print_fndef,
    .incomplete_depth = elixir_incomplete_depth
};
