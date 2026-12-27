/* Tables at the prompt: add cell after cell, then print. See table.c.
 *
 * This file, table.h, is used by disassemble.c, elf.c, hardware.c and table.c. */
#ifndef EDIT_TABLE_H
#define EDIT_TABLE_H

#include <stddef.h>

/* cells: a list of texts, each in new memory. "count" of them are used, and there's room for "size". */
typedef struct { char **cells; size_t count, size; } Table;   /* row after row; start with { 0 } */

void table_add(Table *table, const char *format, ...) __attribute__((format(printf, 2, 3)));   /* the next cell */
/* const char *const *heads: a list of texts, where neither the texts (the first const) nor the list (the second) is changed. So the
 * caller's list can be a "static const char *const HEADS[]", which nobody can write to. */
void table_print(const char *const *heads, size_t columns, const Table *table);                /* at most 5 columns */
void table_free(Table *table);
void clean_text(char *text);   /* codes for the terminal become "?" */

#endif
