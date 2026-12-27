/* The file that Linux runs: edit_lang's own file with a program's machine code added to it. executable.c explains how.
 *
 * This file, executable.h, is used by build.c and executable.c. */
#ifndef EDIT_EXECUTABLE_H
#define EDIT_EXECUTABLE_H

#include "image.h"

/* ---------- In every edit_lang: is there a program in it? ---------- */

bool        executable_has_program(void);           /* made with --build, and not edit_lang itself? */

/* Four answers, so there are four places to write them to. The bytes are part of the running program: that's why they're const (they
 * can't be changed, and nobody frees them), and why the caller only gets their addresses and not a copy. */
void        executable_get_image(const uint8_t **tables, size_t *tables_length, const uint8_t **code, size_t *code_length);

const char *executable_own_path(int which);         /* 0, 1, 2: the places where this program's own file can be; NULL after the last one */
const char *executable_folder(void);                /* the folder of this program's file, without links */

/* ---------- --build ---------- */

/* Reads an edit_lang from a file, or itself if path is NULL. It has to be for this processor ("ARM64"), and made from the same source as
 * this one. NULL (and an error) if not.
 *
 *   uint8_t * (the answer)   the file in new memory; the caller frees it. A program is bytes and not text: it's full of zeros, and a
 *                            char * would seem to end at the first one
 *   size_t *length           for the same reason its length has to be an answer too: strlen can't find the end */
uint8_t *executable_read_engine(const char *path, const char *machine, size_t *length, char *error, size_t error_size);

/* That file, with the image in it.
 *
 *   uint8_t * (the answer)   the finished program in new memory, ready to be written to a file; the caller frees it. NULL if it failed
 *   const uint8_t *engine    the bytes of an edit_lang. const: they're copied, and stay as they are
 *   size_t length            how many bytes that is
 *   const Image *image       the address of the struct, because C would copy all of it otherwise. const: it's only read
 *   size_t *made_length      the second answer: how long the finished program is
 *   char *error, error_size  the caller's room for a message */
uint8_t *executable_make(const uint8_t *engine, size_t length, const Image *image, size_t *made_length, char *error, size_t error_size);

#endif
