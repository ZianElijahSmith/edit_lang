/* edit_lang --build FILE.edit: makes a program that runs by itself. */
#ifndef EDIT_BUILD_H
#define EDIT_BUILD_H

#include "edit.h"

/* Writes "output" (NULL: FILE without its .edit). Gives the exit code. */
int build_program(Runtime *rt, const char *path, const char *output);

/* Whether this edit_lang was made by --build, and has a program in it. */
bool built_is_program(void);

/* Finds the files in it. Gives the path of the first one, as if it lay next to the program; NULL (and an error) if they aren't there. */
const char *built_open(Runtime *rt, char *error, size_t error_size);

/* The text of a file that's in this program, by its path from the root folder; NULL if it isn't in here.
 * shown: its name for error messages. number: 1 for the first file, 2 for the second, ... */
const char *built_file(const char *full, const char **shown, size_t *number);

#endif
