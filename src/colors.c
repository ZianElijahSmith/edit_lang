/* Colors for the prompt: the themes, and which part of the code gets which color. The themes are the ones of Eli
 * (github.com/ZianElijahSmith/Eli).
 *
 * This file, colors.c, is used by complete.c, disassemble.c, elf.c, functions.c, hardware.c, help.c, line_editor.c, own_code.c,
 * processes.c, prompt.c, runtime.c, table.c and trace.c. What they use is declared in colors.h. */
#include "colors.h"
#include "edit.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A theme is an array with a text for each Color. The type has a name because the pointer to one, g_theme, would be hard to read without
 * it: const char *const (*g_theme)[COLOR_COUNT]. For the same reason (*g_theme)[which] first goes to the array, and then into it. */
typedef const char *Theme[COLOR_COUNT];

static const Theme DARK = {
    [COLOR_KEYWORD] = "\x1b[35m",  [COLOR_MACRO] = "\x1b[94m",    [COLOR_CONSTANT] = "\x1b[95m", [COLOR_ATOM] = "\x1b[36m",
    [COLOR_KEY] = "\x1b[36m",      [COLOR_NUMBER] = "\x1b[33m",   [COLOR_STRING] = "\x1b[32m",   [COLOR_INSERTED] = "\x1b[92m",
    [COLOR_COMMENT] = "\x1b[90m",  [COLOR_ATTRIBUTE] = "\x1b[96m", [COLOR_COMMAND] = "\x1b[95m", [COLOR_PROMPT] = "\x1b[32m",
    [COLOR_RESULT] = "\x1b[31m",   [COLOR_ERROR] = "\x1b[31m",    [COLOR_INFO] = "\x1b[90m",
};

static const Theme LIGHT = {
    [COLOR_KEYWORD] = "\x1b[38;5;127m", [COLOR_MACRO] = "\x1b[38;5;25m",     [COLOR_CONSTANT] = "\x1b[38;5;91m", [COLOR_ATOM] = "\x1b[38;5;31m",
    [COLOR_KEY] = "\x1b[38;5;31m",      [COLOR_NUMBER] = "\x1b[38;5;166m",   [COLOR_STRING] = "\x1b[38;5;28m",   [COLOR_INSERTED] = "\x1b[38;5;70m",
    [COLOR_COMMENT] = "\x1b[38;5;245m", [COLOR_ATTRIBUTE] = "\x1b[38;5;24m", [COLOR_COMMAND] = "\x1b[38;5;91m",  [COLOR_PROMPT] = "\x1b[38;5;28m",
    [COLOR_RESULT] = "\x1b[38;5;160m",  [COLOR_ERROR] = "\x1b[38;5;160m",    [COLOR_INFO] = "\x1b[38;5;245m",
};

static const Theme *g_theme = NULL;   /* NULL: no colors */

/* Takes a theme by its name. false if there's no such theme. */
bool colors_choose(const char *theme) {
    if (strcmp(theme, "dark") == 0)       g_theme = &DARK;
    else if (strcmp(theme, "light") == 0) g_theme = &LIGHT;
    else if (strcmp(theme, "off") == 0)   g_theme = NULL;
    else return false;
    return true;
}

/* Chooses the colors when edit starts. NO_COLOR is a setting that many programs follow (no-color.org); EDIT_COLORS is our own, and wins. */
void colors_start(void) {
    const char *without = getenv("NO_COLOR"), *theme = getenv("EDIT_COLORS");
    colors_choose("dark");
    if (without && *without) colors_choose("off");
    if (theme) colors_choose(theme);
}

/* The bytes that switch a color on in a terminal (they start with escape, \x1b), or nothing when colors are off. So the callers never have to
 * ask. */
const char *color(Color which) { return g_theme && (*g_theme)[which] ? (*g_theme)[which] : ""; }
const char *color_end(void)    { return g_theme ? "\x1b[0m" : ""; }

/* Red for errors, but only if they go to a terminal. In a file those bytes would be noise. */
const char *error_color(void)     { return isatty(STDERR_FILENO) ? color(COLOR_ERROR) : ""; }
const char *error_color_end(void) { return isatty(STDERR_FILENO) ? color_end() : ""; }

/* ---------- Edit code ---------- */

/* tests/run_tests.sh checks that every word syntax_elixir.c knows is here. */
static const struct { const char *word; Color color; } WORDS[] = {
    { "def", COLOR_MACRO },     { "defmodule", COLOR_MACRO }, { "alter", COLOR_MACRO },
    { "import", COLOR_MACRO },
    { "bake", COLOR_MACRO },    { "once", COLOR_MACRO },      { "if", COLOR_MACRO },     { "unless", COLOR_MACRO },
    { "cond", COLOR_MACRO },    { "case", COLOR_MACRO },      { "while", COLOR_MACRO },  { "break", COLOR_MACRO },
    { "continue", COLOR_MACRO }, { "func", COLOR_MACRO },     { "lambda", COLOR_MACRO },
    { "for", COLOR_MACRO },     { "in", COLOR_KEYWORD },
    { "try", COLOR_MACRO },     { "rescue", COLOR_KEYWORD },
    { "return", COLOR_MACRO },  { "do", COLOR_KEYWORD },      { "end", COLOR_KEYWORD },  { "else", COLOR_KEYWORD },
    { "when", COLOR_KEYWORD },  { "and", COLOR_KEYWORD },     { "or", COLOR_KEYWORD },   { "not", COLOR_KEYWORD },
    { "true", COLOR_CONSTANT }, { "false", COLOR_CONSTANT },  { "nil", COLOR_CONSTANT },
    { "__file__", COLOR_CONSTANT }, { "__line__", COLOR_CONSTANT }, { "__function__", COLOR_CONSTANT },
    { "__version__", COLOR_CONSTANT }, { "__machine__", COLOR_CONSTANT }, { "__loaded__", COLOR_CONSTANT }, { "__pwd__", COLOR_CONSTANT },
    { "__builtins__", COLOR_CONSTANT }, { "__debug__", COLOR_CONSTANT }, { "__debug__length__", COLOR_CONSTANT },
};
#define WORD_COUNT (sizeof(WORDS) / sizeof(WORDS[0]))

/* Every word that has a meaning of its own, one after the other: for finishing words with Tab. NULL after the last. */
const char *language_word(size_t index) {
    if (index < WORD_COUNT) return WORDS[index].word;
    const Location *location = location_at(index - WORD_COUNT);
    return location ? location->name : NULL;
}

/* Can a name start with this character? The next one says which can follow. */
/* (unsigned char): isalpha and the others look the character up in a table, and take an int from 0 to 255. Where char has a sign, the bytes
 * of "é" are negative, and the lookup would be in front of the table. */
static bool starts_name(char c) { return isalpha((unsigned char)c) || c == '_'; }
static bool in_name(char c)     { return isalnum((unsigned char)c) || c == '_'; }

/* Looks a word up in the table above. A word that isn't there is a name, without a color. */
static Color word_color(const char *word, size_t length) {
    for (size_t i = 0; i < WORD_COUNT; i++) {
        if (strlen(WORDS[i].word) == length && memcmp(WORDS[i].word, word, length) == 0) return WORDS[i].color;
    }
    const Location *location;
    for (size_t i = 0; (location = location_at(i)); i++)
        if (strlen(location->name) == length && memcmp(location->name, word, length) == 0) return COLOR_CONSTANT;
    return COLOR_PLAIN;
}

#define MAX_TEXTS_IN_TEXTS 50   /* "#{"#{"... */

static size_t color_part(const char *code, size_t at, size_t end, unsigned char *colors, int depth);

/* Do three quotes start here? */
static bool is_long_quote(const char *code, size_t at, size_t end) { return at + 2 < end && code[at] == '"' && code[at + 1] == '"' && code[at + 2] == '"'; }

/* Where the } of a #{ is, or "end": the same way as skip_interpolation in syntax_elixir.c, past braces and texts inside it */
static size_t inserted_end(const char *code, size_t at, size_t end, int depth) {
    for (int braces = 1; at < end; at++) {
        bool ends;
        size_t raw = code[at] == '~' ? raw_text_length(code + at, end - at, &ends) : 0;
        if (raw) at += raw - 1;
        else if (code[at] == '{') braces++;
        else if (code[at] == '}' && --braces == 0) return at;
        else if (code[at] == '"') {
            if (is_long_quote(code, at, end)) {   /* """ ... """ */
                for (at += 3; at < end && !is_long_quote(code, at, end); at++) {
                    if (code[at] == '\\') at++;
                    else if (code[at] == '#' && at + 1 < end && code[at + 1] == '{' && depth < MAX_TEXTS_IN_TEXTS) at = inserted_end(code, at + 2, end, depth + 1);
                }
                at += 2;
            } else for (at++; at < end && code[at] != '"'; at++) {
                if (code[at] == '\\') at++;
                else if (code[at] == '#' && at + 1 < end && code[at + 1] == '{' && depth < MAX_TEXTS_IN_TEXTS) at = inserted_end(code, at + 2, end, depth + 1);
            }
        }
    }
    return end;
}

/* A text, from its first quote (or three of them). Gives the place after it, and sets *unfinished if it has no end. */
static size_t color_text(const char *code, size_t at, size_t end, unsigned char *colors, int depth, bool *unfinished) {
    bool is_long = is_long_quote(code, at, end);
    if (is_long) { colors[at] = colors[at + 1] = COLOR_STRING; at += 2; }
    colors[at++] = COLOR_STRING;
    while (at < end) {
        if (code[at] == '\\' && at + 1 < end) {
            colors[at++] = COLOR_STRING;
            colors[at++] = COLOR_STRING;
        } else if (is_long ? is_long_quote(code, at, end) : code[at] == '"') {
            for (size_t last = at + (is_long ? 3 : 1); at < last; at++) colors[at] = COLOR_STRING;
            return at;
        } else if (code[at] == '#' && at + 1 < end && code[at + 1] == '{' && depth < MAX_TEXTS_IN_TEXTS) {
            colors[at] = colors[at + 1] = COLOR_INSERTED;
            size_t start = at + 2;
            at = inserted_end(code, start, end, 0);
            color_part(code, start, at, colors, depth + 1);
            if (at < end) colors[at++] = COLOR_INSERTED;
        } else {
            colors[at++] = COLOR_STRING;
        }
    }
    *unfinished = true;
    return at;
}

/* Gives every byte from "at" to "end" a color, and goes into itself for the code in #{...}. It gives the place where something unfinished
 * starts, like a text without its last quote, so that the prompt can wait for more. */
static size_t color_part(const char *code, size_t at, size_t end, unsigned char *colors, int depth) {
    while (at < end) {
        char c = code[at];
        size_t start = at;
        Color which = COLOR_PLAIN;
        if (c == '"') {
            bool unfinished = false;
            at = color_text(code, at, end, colors, depth, &unfinished);
            if (unfinished) return start;
            continue;
        }
        bool ends;
        size_t raw = c == '~' ? raw_text_length(code + at, end - at, &ends) : 0;
        if (raw) {
            at += raw;
            which = COLOR_STRING;
        } else if (c == '#') {
            while (at < end && code[at] != '\n') at++;
            which = COLOR_COMMENT;
        } else if (isdigit((unsigned char)c)) {
            char base = at + 1 < end ? (char)tolower((unsigned char)code[at + 1]) : 0;
            bool hex = c == '0' && base == 'x', binary = c == '0' && base == 'b';
            if (hex || binary) at += 2;
            while (at < end && (code[at] == '_' || (hex ? isxdigit((unsigned char)code[at]) != 0 : binary ? code[at] == '0' || code[at] == '1'
                                                        : isdigit((unsigned char)code[at]) != 0))) at++;
            if (!hex && !binary && at + 1 < end && code[at] == '.' && isdigit((unsigned char)code[at + 1])) {   /* 3.5, 1.5e-3 */
                for (at++; at < end && (isdigit((unsigned char)code[at]) || code[at] == '_'); ) at++;
                size_t digits = at + 1 < end && tolower((unsigned char)code[at]) == 'e' ? at + 1 : end;
                if (digits < end && (code[digits] == '-' || code[digits] == '+')) digits++;
                if (digits < end && isdigit((unsigned char)code[digits])) for (at = digits; at < end && isdigit((unsigned char)code[at]); ) at++;
            }
            which = COLOR_NUMBER;
        } else if ((c == ':' || c == '@') && at + 1 < end && starts_name(code[at + 1])) {
            at++;
            while (at < end && in_name(code[at])) at++;
            while (isupper((unsigned char)code[start + 1]) && at + 1 < end && code[at] == '.' && starts_name(code[at + 1])) {   /* :Money.add, @Money.tax */
                for (at++; at < end && in_name(code[at]); ) at++;
            }
            if (at < end && (code[at] == '?' || code[at] == '!')) at++;
            if (c == ':' && at + 1 < end && code[at] == '/' && isdigit((unsigned char)code[at + 1]) && !(at + 2 < end && in_name(code[at + 2]))) at += 2;
            which = c == ':' ? COLOR_ATOM : COLOR_ATTRIBUTE;
        } else if (starts_name(c)) {
            while (at < end && in_name(code[at])) at++;
            which = word_color(code + start, at - start);
            bool can_have_colon = (at - start == 2 && memcmp(code + start, "do", 2) == 0) || (at - start == 4 && memcmp(code + start, "else", 4) == 0) ||
                                  (at - start == 6 && memcmp(code + start, "rescue", 6) == 0);
            if (can_have_colon && at < end && code[at] == ':' && !(at + 1 < end && code[at + 1] == ':')) { at++; which = COLOR_KEY; }
            else if (at < end && (code[at] == '?' || (code[at] == '!' && !(at + 1 < end && code[at + 1] == '=')))) { at++; which = COLOR_PLAIN; }
        } else {
            at++;
        }
        memset(colors + start, which, at - start);
    }
    return end;
}

/* The same for a whole piece of code. "colors" gets one byte for each byte of it. */
size_t color_code(const char *code, size_t length, unsigned char *colors) { return color_part(code, 0, length, colors, 0); }

/* Prints code in color. Neighbors of the same color are printed together, so there are fewer bytes that switch colors. */
void show_code(FILE *out, const char *code) {
    size_t length = strlen(code);
    unsigned char *colors = g_theme ? malloc(length + 1) : NULL;
    if (!colors) { fputs(code, out); return; }
    color_code(code, length, colors);
    for (size_t start = 0, at = 0; at < length; start = at) {
        while (at < length && colors[at] == colors[start]) at++;
        const char *begin = color(colors[start]);
        fprintf(out, "%s%.*s%s", begin, (int)(at - start), code + start, *begin ? color_end() : "");
    }
    free(colors);
}

/* How far to indent the next line at the prompt: it counts the do and fn ... that have no end yet. */
size_t block_indent(const char *code, size_t length) {
    /* A fixed array: nobody nests 256 blocks, and there's nothing to free. Deeper ones are only counted. */
    size_t indents[256], depth = 0, line = 0;
    unsigned char *colors = malloc(length + 1);
    if (!colors) return 0;
    color_code(code, length, colors);
    for (size_t at = 0; at < length;) {
        if (code[at] == '\n') line = at + 1;
        size_t start = at++;
        if (!starts_name(code[start])) continue;
        while (at < length && in_name(code[at])) at++;
        bool func = colors[start] == COLOR_MACRO && ((at - start == 4 && memcmp(code + start, "func", 4) == 0) || (at - start == 6 && memcmp(code + start, "lambda", 6) == 0));
        if (colors[start] != COLOR_KEYWORD && !func) continue;
        if (func || (at - start == 2 && memcmp(code + start, "do", 2) == 0)) {
            size_t indent = 0;
            while (code[line + indent] == ' ') indent++;
            if (depth < 256) indents[depth] = indent;
            depth++;
        } else if (at - start == 3 && memcmp(code + start, "end", 3) == 0 && depth > 0) depth--;
    }
    free(colors);
    return depth == 0 ? 0 : indents[depth < 256 ? depth - 1 : 255];
}

/* ---------- Machine code ---------- */

/* "mov rax, 0x5   ; what for" */
void show_instruction(FILE *out, const char *nasm) {
    if (!g_theme) { fputs(nasm, out); return; }
    bool first = true;
    while (*nasm) {
        size_t length = 1;
        Color which = COLOR_PLAIN;
        if (*nasm == ';') { length = strlen(nasm); which = COLOR_COMMENT; }
        else if (isalnum((unsigned char)*nasm) || *nasm == '_' || *nasm == '.') {
            while (isalnum((unsigned char)nasm[length]) || nasm[length] == '_' || nasm[length] == '.') length++;
            which = isdigit((unsigned char)*nasm) ? COLOR_NUMBER : first ? COLOR_MACRO : COLOR_ATOM;
            first = false;
        }
        const char *begin = color(which);
        fprintf(out, "%s%.*s%s", begin, (int)length, nasm, *begin ? color_end() : "");
        nasm += length;
    }
}
