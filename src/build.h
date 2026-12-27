/* edit_lang --build FILE.edit: makes a program that runs by itself.
 *
 * This file, build.h, is used by build.c, main.c and packages.c. */
#ifndef EDIT_BUILD_H
#define EDIT_BUILD_H

#include "edit.h"

/* Writes "output" (NULL: FILE without its .edit). target: a processor, like "ARM64" (NULL: this computer's). Gives the exit code. */
int build_program(Runtime *rt, const char *path, const char *output, const char *target);

/* Whether this edit_lang was made by --build, and has a program in it. */
bool built_is_program(void);

/* Gets that program ready. Gives the path of its first file, as if it lay next to the program; NULL (and an error) if it's damaged. */
const char *built_open(Runtime *rt, char *error, size_t error_size);

#endif
