/* Fingerprints of data. See hashes.c. */
#ifndef EDIT_HASHES_H
#define EDIT_HASHES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HASH_METHODS "md5, sha1, sha256, sha512 or crc32"
#define HASH_TEXT_SIZE 129   /* sha512: 128 digits and a 0 */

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
void hash_add(Hash *hash, const void *data, size_t length);      /* as often as you like: a big file goes in piece by piece */
void hash_end(Hash *hash, char *text);                           /* writes the digits: text has room for HASH_TEXT_SIZE */

#endif
