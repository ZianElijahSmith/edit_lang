/* Fingerprints of data: md5, sha1, sha256, sha512 and crc32, for hash and hash_file (forensics.c).
 *
 * A hash turns any amount of data into a short number. Change one bit of the data and the number is completely different. So if
 * the hash of a copied disk is the same as that of the disk, the copy is exact, and it hasn't been changed since.
 *
 * They're written out here, so that edit needs no library. The steps come from the standards: RFC 1321 (md5) and FIPS 180-4 (the
 * sha ones). All four work in the same way:
 *   - some words of state start with fixed numbers
 *   - the data goes in, one block of 64 bytes (sha512: 128) after another, and each block stirs the state
 *   - at the end comes a 1 bit, zeros, and the length of the data in bits; the state is the answer
 * The big tables of numbers are part of the standards: one wrong digit gives wrong answers. tests/run_tests.sh compares the results
 * with those of md5sum, sha1sum, sha256sum and sha512sum, with data that ends at every place in a block.
 *
 * This file, hashes.c, is used by forensics.c. What they use is declared in hashes.h. */
#include "hashes.h"

#include <string.h>

/* The standards count in words of exactly 32 bits (sha512: 64). A sum that gets too big has to go around, and >> has to shift in zeros:
 * both are only certain for a type without a sign, and only right if it has exactly this width. "n" is only a count: an int. */
static uint32_t turn_left(uint32_t x, int n)  { return x << n | x >> (32 - n); }   /* bits that fall off on the left come back on the right */
static uint32_t turn_right(uint32_t x, int n) { return x >> n | x << (32 - n); }

/* The same to the right, with 64 bits. */
static uint64_t turn_right_64(uint64_t x, int n) { return x >> n | x << (64 - n); }

/* A number from bytes, the highest byte first (big), as the sha ones want it. md5 wants the lowest first. */
static uint64_t big_number(const uint8_t *at, int bytes) {
    uint64_t number = 0;
    for (int i = 0; i < bytes; i++) number = number << 8 | at[i];
    return number;
}

/* ---------- One block of each ---------- */

/* Mixes one block of 64 bytes into the state, in 64 steps. K and TURNS come from the standard.
 * Each byte becomes a uint32_t before it's shifted. By itself C makes an int of it, and a byte from 0x80 on, << 24, doesn't fit. */
static void md5_block(Hash *hash, const uint8_t *block) {
    static const uint32_t K[64] = {   /* floor(2^32 * |sin(i + 1)|) */
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    static const int TURNS[4][4] = { { 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 }, { 6, 10, 15, 21 } };
    uint32_t words[16], a = (uint32_t)hash->state[0], b = (uint32_t)hash->state[1], c = (uint32_t)hash->state[2], d = (uint32_t)hash->state[3];
    for (int i = 0; i < 16; i++) words[i] = (uint32_t)block[i * 4] | (uint32_t)block[i * 4 + 1] << 8 | (uint32_t)block[i * 4 + 2] << 16 | (uint32_t)block[i * 4 + 3] << 24;
    for (int i = 0; i < 64; i++) {
        uint32_t mixed;
        int which;
        if (i < 16)      { mixed = (b & c) | (~b & d); which = i; }
        else if (i < 32) { mixed = (d & b) | (~d & c); which = (5 * i + 1) % 16; }
        else if (i < 48) { mixed = b ^ c ^ d;          which = (3 * i + 5) % 16; }
        else             { mixed = c ^ (b | ~d);       which = 7 * i % 16; }
        uint32_t next = b + turn_left(a + mixed + K[i] + words[which], TURNS[i / 16][i % 4]);
        a = d; d = c; c = b; b = next;
    }
    hash->state[0] = (uint32_t)(hash->state[0] + a); hash->state[1] = (uint32_t)(hash->state[1] + b);
    hash->state[2] = (uint32_t)(hash->state[2] + c); hash->state[3] = (uint32_t)(hash->state[3] + d);
}

/* sha1: the 16 numbers of a block become 80, and each is mixed in. */
static void sha1_block(Hash *hash, const uint8_t *block) {
    uint32_t words[80], s[5];
    for (int i = 0; i < 16; i++) words[i] = (uint32_t)big_number(block + i * 4, 4);
    for (int i = 16; i < 80; i++) words[i] = turn_left(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1);
    for (int i = 0; i < 5; i++) s[i] = (uint32_t)hash->state[i];
    for (int i = 0; i < 80; i++) {
        uint32_t mixed = i < 20 ? ((s[1] & s[2]) | (~s[1] & s[3])) + 0x5a827999 :
                         i < 40 ? (s[1] ^ s[2] ^ s[3]) + 0x6ed9eba1 :
                         i < 60 ? ((s[1] & s[2]) | (s[1] & s[3]) | (s[2] & s[3])) + 0x8f1bbcdc :
                                  (s[1] ^ s[2] ^ s[3]) + 0xca62c1d6;
        uint32_t next = turn_left(s[0], 5) + mixed + s[4] + words[i];
        s[4] = s[3]; s[3] = s[2]; s[2] = turn_left(s[1], 30); s[1] = s[0]; s[0] = next;
    }
    for (int i = 0; i < 5; i++) hash->state[i] = (uint32_t)(hash->state[i] + s[i]);
}

/* The 80 numbers of sha512. Those of sha256 are the upper halves of the first 64: both are the start of the cube roots of the first primes. */
static const uint64_t PRIME_ROOTS[80] = {
    0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc, 0x3956c25bf348b538, 0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118,
    0xd807aa98a3030242, 0x12835b0145706fbe, 0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2, 0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235, 0xc19bf174cf692694,
    0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65, 0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5,
    0x983e5152ee66dfab, 0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4, 0xc6e00bf33da88fc2, 0xd5a79147930aa725, 0x06ca6351e003826f, 0x142929670a0e6e70,
    0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed, 0x53380d139d95b3df, 0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
    0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30, 0xd192e819d6ef5218, 0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8,
    0x19a4c116b8d2d0c8, 0x1e376c085141ab53, 0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8, 0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373, 0x682e6ff3d6b2b8a3,
    0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec, 0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b,
    0xca273eceea26619c, 0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178, 0x06f067aa72176fba, 0x0a637dc5a2c898a6, 0x113f9804bef90dae, 0x1b710b35131c471b,
    0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc, 0x431d67c49c100d4c, 0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817,
};

/* sha256: 64 steps. This is the one to use for evidence. */
static void sha256_block(Hash *hash, const uint8_t *block) {
    uint32_t words[64], s[8];
    for (int i = 0; i < 16; i++) words[i] = (uint32_t)big_number(block + i * 4, 4);
    for (int i = 16; i < 64; i++) {
        uint32_t a = words[i - 15], b = words[i - 2];
        words[i] = words[i - 16] + words[i - 7] + (turn_right(a, 7) ^ turn_right(a, 18) ^ a >> 3) + (turn_right(b, 17) ^ turn_right(b, 19) ^ b >> 10);
    }
    for (int i = 0; i < 8; i++) s[i] = (uint32_t)hash->state[i];
    for (int i = 0; i < 64; i++) {
        uint32_t one = s[7] + (turn_right(s[4], 6) ^ turn_right(s[4], 11) ^ turn_right(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + (uint32_t)(PRIME_ROOTS[i] >> 32) + words[i];
        uint32_t two = (turn_right(s[0], 2) ^ turn_right(s[0], 13) ^ turn_right(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 7 * sizeof(s[0]));
        s[4] += one;
        s[0] = one + two;
    }
    for (int i = 0; i < 8; i++) hash->state[i] = (uint32_t)(hash->state[i] + s[i]);
}

/* The same steps as sha256, with words of 64 bits, 80 rounds and other turns */
static void sha512_block(Hash *hash, const uint8_t *block) {
    uint64_t words[80], s[8];
    for (int i = 0; i < 16; i++) words[i] = big_number(block + i * 8, 8);
    for (int i = 16; i < 80; i++) {
        uint64_t a = words[i - 15], b = words[i - 2];
        words[i] = words[i - 16] + words[i - 7] + (turn_right_64(a, 1) ^ turn_right_64(a, 8) ^ a >> 7) + (turn_right_64(b, 19) ^ turn_right_64(b, 61) ^ b >> 6);
    }
    memcpy(s, hash->state, sizeof(s));
    for (int i = 0; i < 80; i++) {
        uint64_t one = s[7] + (turn_right_64(s[4], 14) ^ turn_right_64(s[4], 18) ^ turn_right_64(s[4], 41)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + PRIME_ROOTS[i] + words[i];
        uint64_t two = (turn_right_64(s[0], 28) ^ turn_right_64(s[0], 34) ^ turn_right_64(s[0], 39)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 7 * sizeof(s[0]));
        s[4] += one;
        s[0] = one + two;
    }
    for (int i = 0; i < 8; i++) hash->state[i] += s[i];
}

/* crc32 isn't made of blocks: each byte goes in by itself. zip, gzip and png use it. It finds accidents, not someone who wants to
 * fool you: making other data with the same crc32 is easy. */
static void crc32_bytes(Hash *hash, const uint8_t *data, size_t length) {
    static uint32_t table[256];   /* static in a function: it stays from one call to the next. It starts as zeros */
    if (!table[1]) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t value = i;
            for (int bit = 0; bit < 8; bit++) value = value >> 1 ^ (value & 1 ? 0xedb88320 : 0);
            table[i] = value;
        }
    }
    uint32_t state = (uint32_t)hash->state[0];
    for (size_t i = 0; i < length; i++) state = state >> 8 ^ table[(state ^ data[i]) & 0xff];
    hash->state[0] = state;
}

/* ---------- The methods, and how they're used: hash_start, hash_add as often as needed, hash_end ---------- */

/* What's different from one method to the next. "block" is a pointer to its function, so that hash_add needs no switch. "start" has
 * 64-bit numbers for sha512; the numbers of the others fit in too. */
struct HashMethod {
    const char *name;
    void      (*block)(Hash *hash, const uint8_t *block);   /* NULL: crc32 */
    size_t      block_size;
    int         word_size, words;                           /* the answer: so many words of so many bytes ... */
    bool        big;                                        /* ... with the highest byte first */
    uint64_t    start[8];
};

static const HashMethod METHODS[] = {
    { "md5",    md5_block,    64,  4, 4, false, { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 } },
    { "sha1",   sha1_block,   64,  4, 5, true,  { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 } },
    { "sha256", sha256_block, 64,  4, 8, true,  { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 } },
    { "sha512", sha512_block, 128, 8, 8, true,  { 0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
                                                  0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179 } },
    { "crc32",  NULL,         1,   4, 1, true,  { 0xffffffff } },
};

/* The method with this name, or NULL. */
const HashMethod *find_hash_method(const char *name) {
    for (size_t i = 0; i < sizeof(METHODS) / sizeof(METHODS[0]); i++) if (strcmp(METHODS[i].name, name) == 0) return &METHODS[i];
    return NULL;
}

/* Starts a hash: the state gets the fixed numbers that the standard says. */
void hash_start(Hash *hash, const HashMethod *method) {
    memset(hash, 0, sizeof(*hash));
    hash->method = method;
    memcpy(hash->state, method->start, sizeof(hash->state));
}

/* Adds data, in pieces of any size. Whole blocks are mixed in right away. What's left waits in "rest" for more; "waiting" counts it. */
void hash_add(Hash *hash, const void *data, size_t length) {
    const uint8_t *bytes = data;
    size_t size = hash->method->block_size;
    hash->length += length;
    if (!hash->method->block) { crc32_bytes(hash, bytes, length); return; }
    while (length > 0) {
        if (hash->waiting == 0 && length >= size) {   /* a whole block: straight from the data */
            hash->method->block(hash, bytes);
            bytes += size;
            length -= size;
            continue;
        }
        size_t part = size - hash->waiting < length ? size - hash->waiting : length;
        memcpy(hash->rest + hash->waiting, bytes, part);
        hash->waiting += part;
        bytes += part;
        length -= part;
        if (hash->waiting == size) { hash->method->block(hash, hash->rest); hash->waiting = 0; }
    }
}

/* Finishes, and writes the hash as hex digits. */
void hash_end(Hash *hash, char *text) {
    const HashMethod *method = hash->method;
    if (!method->block) hash->state[0] ^= 0xffffffff;
    else {
        /* a 1 bit (the byte 0x80), zeros up to the end of a block, and in its last 8 bytes how many bits there were */
        uint64_t bits = hash->length * 8;
        uint8_t end[8];
        for (int i = 0; i < 8; i++) end[i] = (uint8_t)(bits >> (method->big ? 56 - i * 8 : i * 8));
        size_t length_field = method->block_size / 8;   /* 8 bytes. sha512 has 16, of which the first 8 are 0 (nobody has that much data) */
        hash_add(hash, "\x80", 1);
        while (hash->waiting != method->block_size - length_field) hash_add(hash, "", 1);   /* "" is one 0 byte in C */
        for (size_t i = 8; i < length_field; i++) hash_add(hash, "", 1);
        hash_add(hash, end, 8);
    }
    char *at = text;
    for (int word = 0; word < method->words; word++) {
        for (int i = 0; i < method->word_size; i++) {
            int shift = (method->big ? method->word_size - 1 - i : i) * 8;
            uint8_t byte = (uint8_t)(hash->state[word] >> shift);   /* the cast keeps the lowest 8 bits, so byte >> 4 is at most 15 */
            *at++ = "0123456789abcdef"[byte >> 4];
            *at++ = "0123456789abcdef"[byte & 15];
        }
    }
    *at = '\0';
}
