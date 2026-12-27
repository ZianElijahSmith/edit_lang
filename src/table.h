/* Tables at the prompt: add cell after cell, then print. See table.c. */
#ifndef EDIT_TABLE_H
#define EDIT_TABLE_H

#include <stddef.h>

typedef struct { char **cells; size_t count, size; } Table;   /* row after row; start with { 0 } */

void table_add(Table *table, const char *format, ...) __attribute__((format(printf, 2, 3)));   /* the next cell */
void table_print(const char *const *heads, size_t columns, const Table *table);                /* at most 5 columns */
void table_free(Table *table);
void clean_text(char *text);   /* codes for the terminal become "?" */

#endif
