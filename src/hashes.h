/* Fingerprints of data. See hashes.c.
 *
 * This file, hashes.h, is used by forensics.c and hashes.c. */
#ifndef EDIT_HASHES_H
#define EDIT_HASHES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HASH_METHODS "md5, sha1, sha256, sha512 or crc32"
#define HASH_TEXT_SIZE 129   /* sha512: 128 digits and a 0 */

/* A hash that isn't finished. HashMethod is only named here; what's in it matters to hashes.c alone. Hash is described, so that the
 * caller can have one as a plain variable: nothing to allocate, nothing to free.
 *
 *   uint64_t state[8]    sha512 needs all of it: 8 words of 64 bits. The others have 1 to 8 words of 32 bits; the upper halves are 0
 *   uint8_t rest[128]    the biggest block there is, that of sha512
 *   uint64_t length      a uint64_t and not a size_t, because it's part of the hash: its 8 bytes go in at the end, and a file can be
 *                        longer than the memory */
typedef struct HashMethod HashMethod;
typedef struct {
    const HashMethod *method;
    uint64_t state[8];
    uint8_t  rest[128];   /* the start of a block that isn't full yet */
    size_t   waiting;     /* how many bytes are in it */
    uint64_t length;      /* of all the data so far */
} Hash;

const HashMethod *find_hash_method(const char *name);            /* NULL if there's no method with this name */
void hash_start(Hash *hash, const HashMethod *method);
/* const void *: any data goes in without a cast, a char * from a text as well as a uint8_t * from a file */
void hash_add(Hash *hash, const void *data, size_t length);      /* as often as you like: a big file goes in piece by piece */
void hash_end(Hash *hash, char *text);                           /* writes the digits: text has room for HASH_TEXT_SIZE */

#endif
