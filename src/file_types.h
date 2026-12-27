/* Which kind of file some bytes are, by what's in them. See file_types.c. */
#ifndef EDIT_FILE_TYPES_H
#define EDIT_FILE_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* "png", "docx", "elf", "text", "empty", ... or "unknown" */
const char *file_type_of(const uint8_t *bytes, size_t length);

/* Does a file start exactly here, inside other data (a disk, a memory dump)? Gives its type, or NULL. size: how long it is, or 0
 * when its format doesn't tell. It's stricter than file_type_of: in a big disk, two matching bytes are found everywhere. */
const char *embedded_file_at(const uint8_t *bytes, size_t length, size_t *size);

#endif
