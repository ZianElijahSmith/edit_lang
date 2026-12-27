/* The file that Linux runs: edit_lang's own file with a program's machine code added to it. executable.c explains how. */
#ifndef EDIT_EXECUTABLE_H
#define EDIT_EXECUTABLE_H

#include "image.h"

/* ---------- In every edit_lang: is there a program in it? ---------- */

bool        executable_has_program(void);           /* made with --build, and not edit_lang itself? */
void        executable_get_image(const uint8_t **tables, size_t *tables_length, const uint8_t **code, size_t *code_length);
const char *executable_own_path(int which);         /* 0, 1, 2: the places where this program's own file can be; NULL after the last one */
const char *executable_folder(void);                /* the folder of this program's file, without links */

/* ---------- --build ---------- */

/* Reads an edit_lang from a file, or itself if path is NULL. It has to be for this processor ("ARM64"), and made from the same source as
 * this one. NULL (and an error) if not. */
uint8_t *executable_read_engine(const char *path, const char *machine, size_t *length, char *error, size_t error_size);

/* That file, with the image in it. The answer is new memory. */
uint8_t *executable_make(const uint8_t *engine, size_t length, const Image *image, size_t *made_length, char *error, size_t error_size);

#endif
