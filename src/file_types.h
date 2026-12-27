/* Which kind of file some bytes are, by what's in them. See file_types.c.
 *
 * This file, file_types.h, is used by file_types.c and forensics.c. */
#ifndef EDIT_FILE_TYPES_H
#define EDIT_FILE_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* "png", "docx", "elf", "text", "empty", ... or "unknown". The answer is always one of the fixed texts in file_types.c, never a piece of
 * the data: so it's still good when the file has been closed. */
const char *file_type_of(const uint8_t *bytes, size_t length);

/* Does a file start exactly here, inside other data (a disk, a memory dump)? Gives its type, or NULL. size: how long it is, or 0
 * when its format doesn't tell. It's stricter than file_type_of: in a big disk, two matching bytes are found everywhere. */
const char *embedded_file_at(const uint8_t *bytes, size_t length, size_t *size);

#endif
