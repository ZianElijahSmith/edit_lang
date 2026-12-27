/* Colors for the prompt. They are off until the prompt turns them on, so files and pipes never get any.
 *
 * This file, colors.h, is used by colors.c, disassemble.c, elf.c, functions.c, hardware.c, own_code.c, processes.c, prompt.h,
 * runtime.c, table.c and trace.c. */
#ifndef EDIT_COLORS_H
#define EDIT_COLORS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef enum {
    COLOR_PLAIN,
    COLOR_KEYWORD,     /* do end else when and or not */
    COLOR_MACRO,       /* def alter if case while ... */
    COLOR_CONSTANT,    /* true false nil */
    COLOR_ATOM,        /* :name */
    COLOR_KEY,         /* do: else: */
    COLOR_NUMBER,
    COLOR_STRING,
    COLOR_INSERTED,    /* the #{ } around a value inside a text */
    COLOR_COMMENT,
    COLOR_ATTRIBUTE,   /* @name */
    COLOR_COMMAND,     /* :help */
    COLOR_PROMPT,      /* In [1]: */
    COLOR_RESULT,      /* Out[1]: */
    COLOR_ERROR,
    COLOR_INFO,
    COLOR_COUNT
} Color;

bool        colors_choose(const char *theme);   /* "dark", "light" or "off"; false for anything else */
void        colors_start(void);                 /* the theme from EDIT_COLORS; off with NO_COLOR */
const char *color(Color which);                 /* what starts this color, or "" */
const char *color_end(void);
const char *error_color(void);                  /* for stderr: "" too when that's a file */
const char *error_color_end(void);

/* Finds the color of each byte of code. It takes unfinished and wrong code too. Gives the place of the quote
 * that starts a text without an end, or length if there's none. */
/* unsigned char *colors: room for "length" colors, made by the caller. A color fits in one byte, because there are only 16 (COLOR_COUNT).
 * An array of Color would take 4 bytes for each, and memset, which gives a whole word its color at once, can only fill bytes. */
size_t      color_code(const char *code, size_t length, unsigned char *colors);
void        show_code(FILE *out, const char *code);
void        show_instruction(FILE *out, const char *nasm);

/* The words of the language, for Tab: NULL after the last one. */
const char *language_word(size_t index);

/* How far the line that has the "do" of the innermost unfinished block is indented: where its end goes. */
size_t      block_indent(const char *code, size_t length);

#endif
