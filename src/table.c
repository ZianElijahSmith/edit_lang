/* Tables with lines around them, for :hardware, :locations and :elf.
 *
 * This file, table.c, is used by disassemble.c, elf.c and hardware.c. What they use is declared in table.h. */
#include "table.h"
#include "colors.h"
#include "edit.h"
#include "prompt.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Names come from devices, and a device can say anything. Codes for the terminal become "?". */
void clean_text(char *text) {
    /* The same bytes, looked at without a sign. As char, 0xc2 would be negative where char has a sign, so never equal to 0xc2. */
    for (unsigned char *c = (unsigned char *)text; *c; c++) {
        if (*c < 0x20 || *c == 0x7f) *c = '?';
        else if (*c == 0xc2 && c[1] >= 0x80 && c[1] < 0xa0) { c[0] = '?'; c[1] = '?'; }
    }
}

/* Adds a cell, written like printf. The cells are one long list, row after row; table_print knows how many are in a row. */
void table_add(Table *table, const char *format, ...) {
    char text[1024];
    va_list values;
    va_start(values, format);
    vsnprintf(text, sizeof(text), format, values);
    va_end(values);
    clean_text(text);
    if (table->count == table->size) {
        table->size = table->size ? table->size * 2 : 64;
        char **bigger = realloc(table->cells, table->size * sizeof(*bigger));
        if (!bigger) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        table->cells = bigger;
    }
    table->cells[table->count++] = copy_string(text);
}

/* Frees all cells and makes the table empty. */
void table_free(Table *table) {
    for (size_t i = 0; i < table->count; i++) free(table->cells[i]);
    free(table->cells);
    *table = (Table){ 0 };
}

/* How many letters these bytes are. In UTF-8, bytes that start with the bits 10 belong to the letter before, so they don't count. */
static size_t letters_in(const char *text, size_t bytes) {
    size_t letters = 0;
    for (size_t i = 0; i < bytes; i++) letters += ((unsigned char)text[i] & 0xc0) != 0x80;
    return letters;
}

/* How many bytes of the text go on a line with this much room: whole words, if one fits. */
static size_t line_length(const char *text, size_t room) {
    size_t bytes = 0, letters = 0, space = 0;
    for (; text[bytes]; bytes++) {
        if (((unsigned char)text[bytes] & 0xc0) == 0x80) continue;
        if (letters++ == room) return text[bytes] == ' ' || !space ? bytes : space;
        if (text[bytes] == ' ') space = bytes;
    }
    return bytes;
}

/* A line across the table: its left end, what's at each column, and its right end. */
static void print_line(const char *left, const char *middle, const char *right, const size_t *widths, size_t columns) {
    fputs(left, stdout);
    for (size_t c = 0; c < columns; c++) {
        for (size_t i = 0; i < widths[c] + 2; i++) fputs("─", stdout);
        fputs(c + 1 < columns ? middle : right, stdout);
    }
    putchar('\n');
}

#define MOST_COLUMNS 5
#define NARROWEST 18   /* a last column with less than this isn't nice to read */

/* The last column gets what's left of the window, and goes on on the next line if that's too little. In a window
 * that's too narrow for a table, like a phone's, the last column goes below the others. */
void table_print(const char *const *heads, size_t columns, const Table *table) {
    size_t widths[MOST_COLUMNS] = { 0 }, others = 1, last = columns - 1;
    for (size_t c = 0; c < columns; c++) widths[c] = letters_in(heads[c], strlen(heads[c]));
    for (size_t i = 0; i < table->count; i++) {
        size_t letters = letters_in(table->cells[i], strlen(table->cells[i]));
        if (letters > widths[i % columns]) widths[i % columns] = letters;
    }
    for (size_t c = 0; c < last; c++) others += widths[c] + 3;
    /* SIZE_MAX, the biggest size_t: a file has no edge, so every line fits, and the comparisons below need no special case. */
    size_t window = isatty(STDOUT_FILENO) ? screen_columns() : SIZE_MAX;
    bool narrow = window < others + 3 + (widths[last] < NARROWEST ? widths[last] : NARROWEST);
    if (!narrow && window - others - 3 < widths[last]) widths[last] = window - others - 3;

    if (!narrow) {
        print_line("┌", "┬", "┐", widths, columns);
        for (size_t c = 0; c < columns; c++) {
            /* (int): for a * in the format, printf takes an int. A size_t has twice as many bytes, and C doesn't say what happens then. */
            printf("│ %s%s%s%*s ", color(COLOR_INFO), heads[c], color_end(), (int)(widths[c] - letters_in(heads[c], strlen(heads[c]))), "");
        }
        printf("│\n");
        print_line("├", "┼", "┤", widths, columns);
    }
    for (size_t i = 0; i + last < table->count && !rt_stop_wanted(); i += columns) {
        const char *rest = table->cells[i + last];
        for (size_t line = 0; line == 0 || *rest; line++) {
            for (size_t c = 0; c < last; c++) {
                const char *cell = line == 0 ? table->cells[i + c] : "";
                size_t space = narrow ? 0 : widths[c] - letters_in(cell, strlen(cell));
                if (narrow && line == 0) printf("%s%s%s%s", c ? "  " : "", c ? "" : color(COLOR_INFO), cell, c ? "" : color_end());
                else if (!narrow) printf("│ %s%*s ", cell, (int)space, "");
            }
            if (narrow && line == 0) putchar('\n');
            size_t room = narrow ? (window > 12 ? window - 5 : 8) : widths[last], bytes = line_length(rest, room);
            if (narrow) printf("    %.*s\n", (int)bytes, rest);
            else printf("│ %.*s%*s │\n", (int)bytes, rest, (int)(widths[last] - letters_in(rest, bytes)), "");
            rest += bytes;
            rest += strspn(rest, " ");
        }
    }
    if (!narrow) print_line("└", "┴", "┘", widths, columns);
}
