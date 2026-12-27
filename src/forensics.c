/* Forensics: finding out what happened on a computer, from what's left on it. The builtins hash, file_info, file_type, find_files,
 * find_pattern, entropy, disk_partitions, memory_regions, network_connections and the others here.
 *
 * Two rules, because what's looked at may be evidence:
 *   - Nothing here writes to what it reads. Files are opened for reading only, and where Linux allows it without leaving a new
 *     "last read" time behind (O_NOATIME).
 *   - Nothing in the data is trusted. A disk can be broken, and a file can be made to fool the one who looks at it. Every length
 *     that comes from the data is checked before it's used, and no name or number in it is followed anywhere else.
 *
 * How a builtin works here (EXTENDING.txt, section 6, explains it from the start):
 *   - every value it gets and gives is one 64-bit word, an int64_t. A text is the address of its bytes.
 *   - rt_error stops the edit program with a message, or jumps to its "rescue". It does NOT come back while edit code runs. So
 *     everything has to be freed and closed before it's called.
 *   - CALLER is where the edit program called us, so that the message can name the line. It has to be asked for in the builtin itself.
 *   - what the program gets has to go through rt_hand_out (or rt_new_text, rt_map_new, ...). Then edit knows what is at that
 *     address, and free takes it back.
 *
 * This file, forensics.c, is used by builtins.c. What they use is declared in edit.h. */
#include "edit.h"
#include "file_types.h"
#include "hashes.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <math.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#define CALLER __builtin_return_address(0)
#define ERROR_SIZE 300

/* ---------- Getting at the data ---------- */

/* A text or binary that the program gives. False, after an error: it's a number, or memory that edit doesn't know the length of.
 *
 *   int64_t word             what the program gave. Only after the check in here is it an address
 *   const uint8_t **bytes    the first answer: where the data is. An address that's written to the caller's variable, hence two *. The
 *                            bytes still belong to the program, so they're const, and nobody here frees them */
static bool need_data(Runtime *rt, void *caller, const char *who, int64_t word, const uint8_t **bytes, size_t *length) {
    if (!rt_is_text(word)) {
        rt_error(rt, caller, "%s takes a text or a binary, like read_file(path); bytes_at(address, length) makes one from memory", who);
        return false;
    }
    *bytes = (const uint8_t *)(uintptr_t)word;
    *length = rt_text_length((const char *)*bytes);
    return true;
}

/* Opens a file without changing when it was last read. Only its owner (and root) may ask for that; for others it's opened as usual. */
static int open_quietly(const char *path) {
    int file = open(path, O_RDONLY | O_CLOEXEC | O_NOATIME);
    return file < 0 && errno == EPERM ? open(path, O_RDONLY | O_CLOEXEC) : file;
}

/* A file's bytes. Not read into memory, but mapped: Linux gets the parts that are looked at, so a disk of 500 GB is no problem. */
/* const, because it's evidence: the compiler then refuses code that writes to it. "mapped" says whether evidence_close has to give
 * something back: a binary of the program stays with the program. */
typedef struct { const uint8_t *bytes; size_t length; bool mapped; } Evidence;

/* Makes a file or disk readable as if it were in memory (mmap): Linux only reads the parts that are looked at. So a disk of 2 TB is no problem. */
static bool evidence_open(Evidence *evidence, const char *path, char *error, size_t error_size) {
    *evidence = (Evidence){ .bytes = (const uint8_t *)"" };
    int file = open_quietly(path);
    struct stat about;
    if (file < 0 || fstat(file, &about) != 0) {
        snprintf(error, error_size, "%.150s: %s", path, strerror(errno));
        if (file >= 0) close(file);
        return false;
    }
    if (S_ISDIR(about.st_mode)) { snprintf(error, error_size, "%.150s is a folder", path); close(file); return false; }
    /* off_t is C's type for a place in a file. It has a sign, because lseek gives -1 if it fails: so first the check, then the size_t */
    off_t end = lseek(file, 0, SEEK_END);   /* for a disk like /dev/sda, fstat says 0; going to the end works for both */
    if (end > 0) {
        void *bytes = mmap(NULL, (size_t)end, PROT_READ, MAP_PRIVATE, file, 0);
        if (bytes == MAP_FAILED) { snprintf(error, error_size, "%.150s: %s", path, strerror(errno)); close(file); return false; }
        evidence->bytes = bytes;
        evidence->length = (size_t)end;
        evidence->mapped = true;
    }
    close(file);   /* the mapping stays */
    return true;
}

/* Lets go of it again. This has to come before any rt_error, which doesn't come back. */
static void evidence_close(Evidence *evidence) {
    if (evidence->mapped) munmap((void *)(uintptr_t)evidence->bytes, evidence->length);
    evidence->mapped = false;
}

/* For the builtins that take "a path, or a binary with the whole file in it", as elf_info does. A text is always a path. */
static bool evidence_from_word(Runtime *rt, void *caller, const char *who, int64_t word, Evidence *evidence) {
    size_t length;
    if (rt_known_bytes(word, &length)) {
        *evidence = (Evidence){ .bytes = (const uint8_t *)(uintptr_t)word, .length = length };
        return true;
    }
    char error[ERROR_SIZE];
    if (!rt_is_text(word)) { rt_error(rt, caller, "%s takes the path of a file, or a binary", who); return false; }
    if (evidence_open(evidence, (const char *)(uintptr_t)word, error, sizeof(error))) return true;
    rt_error(rt, caller, "%s: %s", who, error);
    return false;
}

/* New bytes for the program: always a binary, also when there's no 0 in them, so its length is certain. "bytes" is a const void *, so
 * that a char * and a uint8_t * both go in without a cast. */
static int64_t new_binary(const void *bytes, size_t length) {
    char *copy = rt_take_memory(length + 1);
    memcpy(copy, bytes, length);
    copy[length] = '\0';
    return rt_hand_out(copy, HANDED_BYTES, length);
}

/* ---------- hash and hash_file ---------- */

/* The hash method with this name, or an error that lists all of them. */
static const HashMethod *need_method(Runtime *rt, void *caller, const char *who, int64_t name) {
    const HashMethod *method = rt_is_text(name) ? find_hash_method((const char *)(uintptr_t)name) : NULL;
    if (!method) rt_error(rt, caller, "%s: the method is \"sha256\", or one of " HASH_METHODS ", as a text", who);
    return method;
}

/* hash(data, method): starts, adds everything at once, ends. */
int64_t rt_builtin_hash(Runtime *rt, int64_t data, int64_t name) {
    const uint8_t *bytes;
    size_t length;
    if (!need_data(rt, CALLER, "hash", data, &bytes, &length)) return 0;
    const HashMethod *method = need_method(rt, CALLER, "hash", name);
    if (!method) return 0;
    Hash hash;
    char text[HASH_TEXT_SIZE];
    hash_start(&hash, method);
    hash_add(&hash, bytes, length);
    hash_end(&hash, text);
    return rt_new_text(text);
}

/* Reads piece by piece, so the file can be bigger than the memory */
int64_t rt_builtin_hash_file(Runtime *rt, const char *path, int64_t name) {
    const HashMethod *method = need_method(rt, CALLER, "hash_file", name);
    if (!method) return 0;
    int file = open_quietly(path);
    if (file < 0) { rt_error(rt, CALLER, "hash_file: %.200s: %s", path, strerror(errno)); return 0; }
    Hash hash;
    char text[HASH_TEXT_SIZE];
    size_t size = 1 << 20;
    char *piece = rt_take_memory(size);
    ssize_t count;
    hash_start(&hash, method);
    while ((count = read(file, piece, size)) > 0 || (count < 0 && errno == EINTR)) {
        if (count > 0) hash_add(&hash, piece, (size_t)count);
        if (rt_stop_wanted()) break;
    }
    int why = errno;
    close(file);
    free(piece);
    if (count < 0) { rt_error(rt, CALLER, "hash_file: %.200s: %s", path, strerror(why)); return 0; }   /* half a hash would be a wrong one */
    hash_end(&hash, text);
    return rt_new_text(text);
}

/* ---------- Bytes as letters: hex and base64. And xor ---------- */

/* bytes_to_hex(data): each half of a byte is one digit. */
int64_t rt_builtin_bytes_to_hex(Runtime *rt, int64_t data) {
    const uint8_t *bytes;
    size_t length;
    if (!need_data(rt, CALLER, "bytes_to_hex", data, &bytes, &length)) return 0;
    char *text = rt_take_memory(length * 2 + 1);
    for (size_t i = 0; i < length; i++) {
        text[i * 2]     = "0123456789abcdef"[bytes[i] >> 4];
        text[i * 2 + 1] = "0123456789abcdef"[bytes[i] & 15];
    }
    text[length * 2] = '\0';
    return rt_hand_out(text, HANDED_TEXT, 0);
}

/* The value of a hex digit, or -1. That's why it's an int, and not a uint8_t. tolower takes 0 to 255, and a char can be negative: hence
 * (unsigned char). */
static int digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)tolower((unsigned char)c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* hex_to_bytes(text): two digits make a byte. What stands between two bytes is skipped, but nothing may be inside one. rt_text_length and
 * not strlen: the text can be a binary with a 0 byte in it. That's an error with its position, and not the end. */
int64_t rt_builtin_hex_to_bytes(Runtime *rt, const char *text) {
    size_t length = rt_text_length(text), made = 0;
    char *bytes = rt_take_memory(length / 2 + 1);
    int first = -1;   /* the first digit of a byte, while the second is still to come */
    for (size_t i = 0; i < length; i++) {
        if (first < 0 && (isspace((unsigned char)text[i]) || text[i] == ':')) continue;   /* 7f 45 and 7f:45, between two bytes */
        int digit = digit_value(text[i]);
        if (digit < 0) {
            free(bytes);
            rt_error(rt, CALLER, "hex_to_bytes: at position %zu there's no hex digit (0 to 9 and a to f; two for each byte)", i);
            return 0;
        }
        if (first < 0) { first = digit; continue; }
        bytes[made++] = (char)(first << 4 | digit);
        first = -1;
    }
    if (first >= 0) {
        free(bytes);
        rt_error(rt, CALLER, "hex_to_bytes: a digit is missing: each byte has two");
        return 0;
    }
    int64_t word = new_binary(bytes, made);
    free(bytes);
    return word;
}

/* base64 writes 3 bytes (24 bits) as 4 letters of 6 bits each. = fills up the last group. */
static const char BASE64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* bytes_to_base64(data): each group of 3 bytes (24 bits) becomes 4 letters of 6 bits each. If the last group isn't full, = fills it up.
 * "group" is a uint32_t, the smallest type with room for 24 bits. */
int64_t rt_builtin_bytes_to_base64(Runtime *rt, int64_t data) {
    const uint8_t *bytes;
    size_t length;
    if (!need_data(rt, CALLER, "bytes_to_base64", data, &bytes, &length)) return 0;
    char *text = rt_take_memory((length + 2) / 3 * 4 + 1), *at = text;
    for (size_t i = 0; i < length; i += 3) {
        size_t here = length - i < 3 ? length - i : 3;
        uint32_t group = (uint32_t)bytes[i] << 16 | (here > 1 ? (uint32_t)bytes[i + 1] << 8 : 0) | (here > 2 ? bytes[i + 2] : 0);
        *at++ = BASE64[group >> 18];
        *at++ = BASE64[group >> 12 & 63];
        *at++ = here > 1 ? BASE64[group >> 6 & 63] : '=';
        *at++ = here > 2 ? BASE64[group & 63] : '=';
    }
    *at = '\0';
    return rt_hand_out(text, HANDED_TEXT, 0);
}

/* base64_to_bytes(text): 4 letters become 3 bytes again. */
int64_t rt_builtin_base64_to_bytes(Runtime *rt, const char *text) {
    size_t length = rt_text_length(text), made = 0;
    char *bytes = rt_take_memory(length / 4 * 3 + 4);
    uint32_t group = 0;
    int letters = 0;   /* in this group so far */
    for (size_t i = 0; i < length; i++) {
        char c = text[i] == '-' ? '+' : text[i] == '_' ? '/' : text[i];   /* web addresses use these two instead */
        if (isspace((unsigned char)c)) continue;
        if (c == '=') { if (strspn(text + i, "= \t\r\n") == length - i) break; }   /* only the end can be = */
        const char *place = c == '=' || c == '\0' ? NULL : strchr(BASE64, c);   /* strchr would find the 0 at the end of BASE64 */
        if (!place) {
            free(bytes);
            rt_error(rt, CALLER, "base64_to_bytes: at position %zu there's a character that base64 doesn't have", i);
            return 0;
        }
        group = group << 6 | (uint32_t)(place - BASE64);
        if (++letters < 4) continue;
        bytes[made++] = (char)(group >> 16);
        bytes[made++] = (char)(group >> 8);
        bytes[made++] = (char)group;
        group = 0;
        letters = 0;
    }
    if (letters == 1) {
        free(bytes);
        rt_error(rt, CALLER, "base64_to_bytes: the end is missing: one letter alone is less than a byte");
        return 0;
    }
    if (letters == 2) bytes[made++] = (char)(group >> 4);
    if (letters == 3) { bytes[made++] = (char)(group >> 10); bytes[made++] = (char)(group >> 2); }
    int64_t word = new_binary(bytes, made);
    free(bytes);
    return word;
}

/* xor with the same key again gives the data back. Malware often hides its texts like this. key: a text or binary, used again and
 * again, or a number from 0 to 255. */
int64_t rt_builtin_xor_bytes(Runtime *rt, int64_t data, int64_t key) {
    const uint8_t *bytes, *keys;
    size_t length, key_length;
    uint8_t one = (uint8_t)key;
    if (!need_data(rt, CALLER, "xor_bytes", data, &bytes, &length)) return 0;
    if (rt_is_text(key)) { if (!need_data(rt, CALLER, "xor_bytes", key, &keys, &key_length)) return 0; }
    else if (key >= 0 && key <= 255) { keys = &one; key_length = 1; }
    else { rt_error(rt, CALLER, "xor_bytes: the key is a text, a binary, or a number from 0 to 255"); return 0; }
    if (key_length == 0) { rt_error(rt, CALLER, "xor_bytes: the key is empty"); return 0; }
    char *made = rt_take_memory(length + 1);
    for (size_t i = 0; i < length; i++) made[i] = (char)(bytes[i] ^ keys[i % key_length]);
    made[length] = '\0';
    return rt_hand_out(made, HANDED_BYTES, length);
}

/* ---------- Looking at bytes: entropy, compare_bytes, find_wide_texts, find_pattern ---------- */

/* How much disorder there is, from 0.0 (always the same byte) to 8.0 (every byte equally often). English text is about 4.5, machine
 * code 6; above 7.9 it's packed or encrypted. Shannon's formula: the sum of -p * log2(p), where p is how often a byte comes. */
int64_t rt_builtin_entropy(Runtime *rt, int64_t data) {
    const uint8_t *bytes;
    size_t length, counts[256] = { 0 };
    if (!need_data(rt, CALLER, "entropy", data, &bytes, &length)) return 0;
    for (size_t i = 0; i < length; i++) counts[bytes[i]]++;
    double sum = 0;
    for (int i = 0; i < 256; i++) {
        if (!counts[i]) continue;
        double part = (double)counts[i] / (double)length;
        sum -= part * log2(part);
    }
    return word_of(sum > 0 ? sum : 0);   /* > 0: not the -0.0 that data with only one kind of byte would give */
}

/* A list with a map for each run of bytes that differ. What one of them has more at its end is a difference too. */
int64_t rt_builtin_compare_bytes(Runtime *rt, int64_t left, int64_t right) {
    const uint8_t *a, *b;
    size_t a_length, b_length;
    if (!need_data(rt, CALLER, "compare_bytes", left, &a, &a_length) || !need_data(rt, CALLER, "compare_bytes", right, &b, &b_length)) return 0;
    size_t both = a_length < b_length ? a_length : b_length, most = a_length < b_length ? b_length : a_length;
    int64_t list = rt_list_new();
    for (size_t i = 0; i < most;) {
        if (i < both && a[i] == b[i]) { i++; continue; }
        size_t start = i;
        while (i < most && (i >= both || a[i] != b[i])) i++;
        int64_t run = rt_map_new();
        rt_map_put(rt, run, "offset", (int64_t)start);
        rt_map_put(rt, run, "length", (int64_t)(i - start));
        rt_builtin_list_add(rt, list, run);
        if (rt_stop_wanted()) break;
    }
    return list;
}

/* find_texts, for the way Windows writes texts: two bytes for each letter, and the second is 0 in English (UTF-16, lowest byte first) */
static int64_t find_wide_texts(Runtime *rt, void *caller, int64_t data, int64_t shortest) {
    const uint8_t *bytes;
    size_t length;
    if (!need_data(rt, caller, "find_wide_texts", data, &bytes, &length)) return 0;
    if (shortest < 1) { rt_error(rt, caller, "find_wide_texts: the shortest text has 1 letter or more, not %lld", (long long)shortest); return 0; }
    int64_t map = rt_map_new();
    for (size_t i = 0; i + 1 < length;) {
        size_t letters = 0;
        while (i + letters * 2 + 1 < length && bytes[i + letters * 2] >= 0x20 && bytes[i + letters * 2] < 0x7f && bytes[i + letters * 2 + 1] == 0) letters++;
        if (letters >= (size_t)shortest) {
            char *text = rt_take_memory(letters + 1);
            for (size_t k = 0; k < letters; k++) text[k] = (char)bytes[i + k * 2];
            text[letters] = '\0';
            rt_builtin_map_set(rt, map, (int64_t)i, rt_hand_out(text, HANDED_TEXT, 0));
        }
        i += letters ? letters * 2 : 1;   /* one byte on, not two: a text can start at an odd place */
        if ((i & 0xffff) < 2 && rt_stop_wanted()) break;
    }
    return map;
}

/* find_wide_texts(data), with 4 letters or more. */
int64_t rt_builtin_find_wide_texts(Runtime *rt, int64_t data)                        { return find_wide_texts(rt, CALLER, data, 4); }
int64_t rt_builtin_find_wide_texts_from(Runtime *rt, int64_t data, int64_t shortest) { return find_wide_texts(rt, CALLER, data, shortest); }

/* "7f 45 ?? 4?" as bytes to compare with, and for each byte which of its bits count: ?? is 00, 4? is f0 */
#define PATTERN_MOST 1024
typedef struct { uint8_t bytes[PATTERN_MOST], counts[PATTERN_MOST]; size_t length; } Pattern;   /* fixed arrays: nothing to free */

/* Turns "7f ?? 4?" into bytes, and a mask that says which digits have to be the same. false if it isn't a pattern. */
static bool read_pattern(const char *text, Pattern *pattern) {
    int half = 0;   /* whether the first digit of a byte has been read */
    bool any = false;
    pattern->length = 0;
    for (const char *c = text; *c; c++) {
        if (isspace((unsigned char)*c) && !half) continue;
        int digit = *c == '?' ? 0 : digit_value(*c), counts = *c == '?' ? 0 : 15;
        if (digit < 0 || pattern->length == PATTERN_MOST) return false;
        any |= counts != 0;
        uint8_t *byte = &pattern->bytes[pattern->length], *mask = &pattern->counts[pattern->length];
        if (!half) { *byte = (uint8_t)(digit << 4); *mask = (uint8_t)(counts << 4); }
        else { *byte |= (uint8_t)digit; *mask |= (uint8_t)counts; pattern->length++; }
        half = !half;
    }
    return !half && any;   /* only ?? would be found everywhere */
}

/* A list of every place where the pattern is */
int64_t rt_builtin_find_pattern(Runtime *rt, int64_t file, const char *text) {
    Pattern pattern;
    Evidence evidence;
    if (!read_pattern(text, &pattern)) {
        rt_error(rt, CALLER, "find_pattern: a pattern is hex bytes, where ? is any digit: \"7f 45 4c 46 ?? 01\" (at most %d bytes, and not only ?)", PATTERN_MOST);
        return 0;
    }
    if (!evidence_from_word(rt, CALLER, "find_pattern", file, &evidence)) return 0;
    /* memchr is very fast at finding one byte. So look for the first byte of the pattern that has no ? in it, and then compare the rest. */
    size_t sure = 0;
    while (sure < pattern.length && pattern.counts[sure] != 0xff) sure++;
    int64_t list = rt_list_new();
    for (size_t at = 0; evidence.length >= pattern.length && at <= evidence.length - pattern.length; at++) {
        if (sure < pattern.length) {
            const uint8_t *next = memchr(evidence.bytes + at + sure, pattern.bytes[sure], evidence.length - pattern.length - at + 1);
            if (!next) break;
            at = (size_t)(next - evidence.bytes) - sure;
        }
        size_t same = 0;
        while (same < pattern.length && ((evidence.bytes[at + same] ^ pattern.bytes[same]) & pattern.counts[same]) == 0) same++;
        if (same == pattern.length) rt_builtin_list_add(rt, list, (int64_t)at);
        if (rt_stop_wanted()) break;
    }
    evidence_close(&evidence);
    return list;
}

/* ---------- Files: file_type, find_files, file_info ---------- */

/* file_type(file). The work is in file_types.c. */
int64_t rt_builtin_file_type(Runtime *rt, int64_t file) {
    Evidence evidence;
    if (!evidence_from_word(rt, CALLER, "file_type", file, &evidence)) return 0;
    const char *type = file_type_of(evidence.bytes, evidence.length);
    evidence_close(&evidence);
    return rt_new_text(type);
}

/* Every file that starts somewhere in the data. After one with a known end the search goes on behind it: the small picture inside
 * a photo isn't a file that got lost. */
int64_t rt_builtin_find_files(Runtime *rt, int64_t file) {
    Evidence evidence;
    if (!evidence_from_word(rt, CALLER, "find_files", file, &evidence)) return 0;
    int64_t list = rt_list_new();
    for (size_t at = 0; at < evidence.length;) {
        size_t size;
        const char *type = embedded_file_at(evidence.bytes + at, evidence.length - at, &size);
        if (type) {
            int64_t found = rt_map_new();
            rt_map_put(rt, found, "offset", (int64_t)at);
            rt_map_put(rt, found, "length", (int64_t)size);
            rt_map_put(rt, found, "type", rt_literal(type));
            rt_builtin_list_add(rt, list, found);
        }
        at += type && size ? size : 1;
        if ((type || (at & 0xfffff) == 0) && rt_stop_wanted()) break;
    }
    evidence_close(&evidence);
    return list;
}

/* -rwxr-xr-x, as ls writes it. The s and t: run as the owner, run as the group, and only the owner may delete.
 * A mode_t is one number with a flag in each bit. 0400 is octal, because each group of three rights is then one digit: rwxr-xr-x is 0755.
 * "text" needs room for 11: ten letters and the 0. */
static void rights_text(mode_t mode, char *text) {
    char kind = S_ISDIR(mode) ? 'd' : S_ISLNK(mode) ? 'l' : S_ISBLK(mode) ? 'b' : S_ISCHR(mode) ? 'c' : S_ISFIFO(mode) ? 'p' : S_ISSOCK(mode) ? 's' : '-';
    text[0] = kind;
    for (int i = 0; i < 9; i++) text[i + 1] = mode & (0400 >> i) ? "rwx"[i % 3] : '-';
    if (mode & S_ISUID) text[3] = mode & S_IXUSR ? 's' : 'S';
    if (mode & S_ISGID) text[6] = mode & S_IXGRP ? 's' : 'S';
    if (mode & S_ISVTX) text[9] = mode & S_IXOTH ? 't' : 'T';
    text[10] = '\0';
}

/* A time and, apart, what's behind its seconds. Programs that fake a time often leave the nanoseconds at 0. */
static void put_time(Runtime *rt, int64_t map, const char *name, const char *fine_name, struct statx_timestamp time) {
    rt_map_put(rt, map, name, time.tv_sec);
    rt_map_put(rt, map, fine_name, time.tv_nsec);
}

/* What Linux knows about a file, without opening it. A link is looked at itself, and not what it leads to. */
int64_t rt_builtin_file_info(Runtime *rt, const char *path) {
    struct statx about;
    /* statx is the newer stat, which also knows when a file was made. By its number, because the C library of older Androids doesn't have it. */
    if (syscall(SYS_statx, AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS | STATX_BTIME, &about) != 0) {
        rt_error(rt, CALLER, "file_info: %.200s: %s", path, strerror(errno));
        return 0;
    }
    mode_t mode = about.stx_mode;
    char text[4096];
    int64_t map = rt_map_new();
    rt_map_put(rt, map, "path", rt_new_text(path));
    rt_map_put(rt, map, "kind", rt_literal(S_ISREG(mode) ? "file" : S_ISDIR(mode) ? "folder" : S_ISLNK(mode) ? "link" : S_ISFIFO(mode) ? "pipe" : S_ISSOCK(mode) ? "socket" : "device"));
    rt_map_put(rt, map, "size", (int64_t)about.stx_size);
    rights_text(mode, text);
    rt_map_put(rt, map, "rights", rt_new_text(text));
    const struct passwd *owner = getpwuid(about.stx_uid);
    const struct group *group = getgrgid(about.stx_gid);
    snprintf(text, sizeof(text), "%u", about.stx_uid);   /* a number, when this computer has nobody with it */
    rt_map_put(rt, map, "owner", rt_new_text(owner ? owner->pw_name : text));
    snprintf(text, sizeof(text), "%u", about.stx_gid);
    rt_map_put(rt, map, "group", rt_new_text(group ? group->gr_name : text));
    rt_map_put(rt, map, "inode", (int64_t)about.stx_ino);
    rt_map_put(rt, map, "links", about.stx_nlink);
    put_time(rt, map, "modified", "modified_nanoseconds", about.stx_mtime);
    put_time(rt, map, "accessed", "accessed_nanoseconds", about.stx_atime);
    put_time(rt, map, "changed", "changed_nanoseconds", about.stx_ctime);
    if (!(about.stx_mask & STATX_BTIME)) memset(&about.stx_btime, 0, sizeof(about.stx_btime));   /* not every file system writes this one down */
    put_time(rt, map, "created", "created_nanoseconds", about.stx_btime);
    if (S_ISLNK(mode)) {
        ssize_t length = readlink(path, text, sizeof(text) - 1);
        text[length > 0 ? length : 0] = '\0';
        rt_map_put(rt, map, "target", rt_new_text(text));
    }
    return map;
}

/* ---------- disk_partitions: how a disk is divided ---------- */

/* A number of "size" bytes, the lowest first. The caller checks that they're there. One function for every width: the widest, 8 bytes,
 * needs a uint64_t, and the sums of the callers (a sector number of 32 bits, times 512) then have room too. Reading "at" as a uint32_t *
 * would be shorter, but C allows that only at addresses that can be divided by 4, and the result would depend on the order in which this
 * processor stores bytes. */
static uint64_t little_number(const uint8_t *at, int size) {
    uint64_t value = 0;
    for (int i = size; i-- > 0;) value = value << 8 | at[i];
    return value;
}

/* Adds a map about one partition to the list. */
static void add_partition(Runtime *rt, int64_t list, int64_t number, uint64_t start, uint64_t length, const char *type, const char *name) {
    int64_t map = rt_map_new();
    rt_map_put(rt, map, "number", number);
    rt_map_put(rt, map, "start", (int64_t)start);
    rt_map_put(rt, map, "length", (int64_t)length);
    rt_map_put(rt, map, "type", rt_new_text(type));
    rt_map_put(rt, map, "name", rt_new_text(name));
    rt_builtin_list_add(rt, list, map);
}

/* The old way (MBR, 1983): the type is one byte */
static const char *old_type(uint8_t type, char *buffer, size_t size) {
    static const struct { uint8_t type; const char *name; } NAMES[] = {
        { 0x01, "fat" }, { 0x04, "fat" }, { 0x06, "fat" }, { 0x0b, "fat" }, { 0x0c, "fat" }, { 0x0e, "fat" }, { 0x07, "ntfs or exfat" }, { 0x27, "windows recovery" },
        { 0x82, "linux swap" }, { 0x83, "linux" }, { 0x8e, "linux lvm" }, { 0xfd, "linux raid" }, { 0xa5, "freebsd" }, { 0xa6, "openbsd" }, { 0xaf, "apple hfs" }, { 0xef, "efi" },
    };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) if (NAMES[i].type == type) return NAMES[i].name;
    snprintf(buffer, size, "0x%02x", type);
    return buffer;
}

/* The new way (GPT): the type is a number of 16 bytes. It's written in groups, and the bytes of the first three are turned around. */
static const char *new_type(const uint8_t *at, char *buffer, size_t size) {
    static const struct { const char *id, *name; } NAMES[] = {
        { "c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "efi" },               { "21686148-6449-6e6f-744e-656564454649", "bios boot" },
        { "0fc63daf-8483-4772-8e79-3d69d8477de4", "linux" },             { "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", "linux swap" },
        { "e6d6d379-f507-44c2-a23c-238f2a3df928", "linux lvm" },         { "a19d880f-05fc-4d3b-a006-743f0f84911e", "linux raid" },
        { "ca7d7ccb-63ed-4c53-861c-1742536059cc", "linux luks" },        { "933ac7e1-2eb4-4f13-b844-0e14e2aef915", "linux home" },
        { "4f68bce3-e8cd-4db1-96e7-fbcaf984b709", "linux root" },        { "b921b045-1df0-41c3-af44-4c6f280d3fae", "linux root" },
        { "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", "windows data" },      { "e3c9e316-0b5c-4db8-817d-f92df00215ae", "windows reserved" },
        { "de94bba4-06d1-4d40-a16a-bfd50179d6ac", "windows recovery" },  { "7c3457ef-0000-11aa-aa11-00306543ecac", "apple apfs" },
        { "48465300-0000-11aa-aa11-00306543ecac", "apple hfs" },
    };
    snprintf(buffer, size, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", (unsigned)little_number(at, 4), (unsigned)little_number(at + 4, 2),
             (unsigned)little_number(at + 6, 2), at[8], at[9], at[10], at[11], at[12], at[13], at[14], at[15]);
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) if (strcmp(NAMES[i].id, buffer) == 0) return NAMES[i].name;
    return buffer;
}

/* GPT, the table on disks since about 2010. Its header says where the list is, how long it is, and how big each entry is. None of that is
 * believed before it's checked. */
static bool read_new_table(Runtime *rt, int64_t list, const Evidence *disk) {
    for (uint64_t sector = 512; sector <= 4096; sector += 3584) {   /* disks count in pieces of 512 bytes, and some new ones in 4096 */
        const uint8_t *header = disk->bytes + sector;
        if (disk->length < sector + 92 || memcmp(header, "EFI PART", 8) != 0) continue;
        uint64_t table = little_number(header + 72, 8), count = little_number(header + 80, 4), each = little_number(header + 84, 4);
        if (each < 128 || each > 4096 || count > 1024 || table > disk->length / sector) return true;
        for (uint64_t i = 0; i < count && table * sector + (i + 1) * each <= disk->length; i++) {
            const uint8_t *entry = disk->bytes + table * sector + i * each;
            char type[40], name[37];
            uint64_t first = little_number(entry + 32, 8), last = little_number(entry + 40, 8);
            if (little_number(entry, 8) == 0 && little_number(entry + 8, 8) == 0) continue;   /* an empty line of the table */
            size_t letters = 0;
            for (; letters < 36 && little_number(entry + 56 + letters * 2, 2); letters++) {
                uint64_t letter = little_number(entry + 56 + letters * 2, 2);
                name[letters] = letter >= 0x20 && letter < 0x7f ? (char)letter : '?';
            }
            name[letters] = '\0';
            /* A broken or faked table can have any numbers in it. If a place doesn't even fit in 64 bits, multiplying would make a small and
             * believable one of it. The partition is still shown, with -1 as its start. */
            uint64_t most = INT64_MAX / sector, start = first <= most ? first * sector : UINT64_MAX;
            uint64_t length = first <= last && last < most ? (last - first + 1) * sector : 0;
            add_partition(rt, list, (int64_t)i + 1, start, length, new_type(entry, type, sizeof(type)), name);
        }
        return true;
    }
    return false;
}

/* The four lines of the old table are at 446, 16 bytes each. A disk that needed more has an "extended" one, with a chain of small
 * tables inside: each has one partition, and where the next table is. A broken disk could make that chain a circle: hence "most". */
static void read_old_table(Runtime *rt, int64_t list, const Evidence *disk) {
    if (disk->length < 512 || disk->bytes[510] != 0x55 || disk->bytes[511] != 0xaa) return;
    uint64_t extended = 0;
    char buffer[8];
    for (int i = 0; i < 4; i++) if (disk->bytes[446 + i * 16] & 0x7f) return;   /* it's 00 or 80, or this is something else: the start of a file system */
    for (int i = 0; i < 4; i++) {
        const uint8_t *entry = disk->bytes + 446 + i * 16;
        uint64_t start = little_number(entry + 8, 4), count = little_number(entry + 12, 4);
        if (entry[4] == 0 || count == 0) continue;
        if (entry[4] == 0x05 || entry[4] == 0x0f || entry[4] == 0x85) { extended = start; add_partition(rt, list, i + 1, start * 512, count * 512, "extended", ""); continue; }
        add_partition(rt, list, i + 1, start * 512, count * 512, old_type(entry[4], buffer, sizeof(buffer)), "");
    }
    uint64_t table = extended;
    for (int64_t number = 5, most = 128; table && number < most; number++) {
        if (table * 512 + 512 > disk->length) return;
        const uint8_t *sector = disk->bytes + table * 512, *entry = sector + 446, *next = sector + 462;
        if (sector[510] != 0x55 || sector[511] != 0xaa) return;
        if (entry[4]) add_partition(rt, list, number, (table + little_number(entry + 8, 4)) * 512, little_number(entry + 12, 4) * 512, old_type(entry[4], buffer, sizeof(buffer)), "");
        table = next[4] ? extended + little_number(next + 8, 4) : 0;
    }
}

/* disk_partitions(file): the new kind of table first. A disk with that one also has an old one, which only says "keep off". */
int64_t rt_builtin_disk_partitions(Runtime *rt, int64_t file) {
    Evidence disk;
    if (!evidence_from_word(rt, CALLER, "disk_partitions", file, &disk)) return 0;
    int64_t list = rt_list_new();
    if (!read_new_table(rt, list, &disk)) read_old_table(rt, list, &disk);
    evidence_close(&disk);
    return list;
}

/* ---------- A program that's running: memory_regions and read_memory ---------- */

/* Linux shows each running program as a folder /proc/PID. The file "maps" in it has a line for each piece of its memory:
 *   7f0c8a228000-7f0c8a38d000 r-xp 00028000 08:01 1835027    /usr/lib/x86_64-linux-gnu/libc.so.6 */
static int64_t memory_regions(Runtime *rt, void *caller, const char *process) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%s/maps", process);
    FILE *from = fopen(path, "re");
    if (!from) {
        rt_error(rt, caller, "memory_regions: process %s: %s%s", process, errno == ENOENT ? "it isn't running" : strerror(errno), errno == EACCES ? " (only its owner and root may see that)" : "");
        return 0;
    }
    int64_t list = rt_list_new();
    char *line = NULL;
    size_t size = 0;
    while (getline(&line, &size, from) > 0) {
        unsigned long long start, end, offset;   /* what %llx writes to: sscanf only gets addresses, and can't see their types */
        char rights[5];                          /* "r-xp" and the 0: %4s reads at most 4 */
        int name = 0;                            /* %n writes how many letters were read so far, as an int: where the path starts */
        if (sscanf(line, "%llx-%llx %4s %llx %*s %*s %n", &start, &end, rights, &offset, &name) < 4 || !name) continue;
        line[strcspn(line, "\n")] = '\0';
        char kept[4];
        size_t count = 0;
        for (int i = 0; i < 3; i++) if (rights[i] != '-') kept[count++] = rights[i];   /* "rx", as elf_info writes it */
        kept[count] = '\0';
        int64_t map = rt_map_new();
        rt_map_put(rt, map, "address", (int64_t)start);
        rt_map_put(rt, map, "length", (int64_t)(end - start));
        rt_map_put(rt, map, "rights", rt_new_text(kept));
        rt_map_put(rt, map, "offset", (int64_t)offset);
        rt_map_put(rt, map, "path", rt_new_text(strlen(line) > (size_t)name ? line + name : ""));
        rt_builtin_list_add(rt, list, map);
    }
    free(line);
    int failed = ferror(from);
    fclose(from);
    if (failed) { rt_error(rt, caller, "memory_regions: process %s ended in the meantime", process); return 0; }
    return list;
}

/* memory_regions(): this program itself. */
int64_t rt_builtin_memory_regions_own(Runtime *rt) { return memory_regions(rt, CALLER, "self"); }
int64_t rt_builtin_memory_regions(Runtime *rt, int64_t pid) {
    char process[24];
    snprintf(process, sizeof(process), "%lld", (long long)pid);
    return memory_regions(rt, CALLER, process);
}

/* The bytes at an address of another program, as a new binary. Linux decides who may: usually root, or its own user if the
 * program is one that you started from this one. It's shorter than asked for where the memory ends.
 *
 * pread wants an off_t: /proc/PID/mem is a file, and a place in it is an address. The sum is worked out as a uint64_t, because "address"
 * can be any word, and a signed sum that gets too big is undefined. */
int64_t rt_builtin_read_memory(Runtime *rt, int64_t pid, int64_t address, int64_t length) {
    char path[64];
    if (length < 1 || length > (int64_t)1 << 40) { rt_error(rt, CALLER, "read_memory: %lld isn't a number of bytes to read", (long long)length); return 0; }
    snprintf(path, sizeof(path), "/proc/%lld/mem", (long long)pid);
    int memory = open(path, O_RDONLY | O_CLOEXEC);
    if (memory < 0) {
        rt_error(rt, CALLER, "read_memory: process %lld: %s", (long long)pid, errno == ENOENT ? "it isn't running" : errno == EACCES ? "Linux doesn't allow it (try it as root)" : strerror(errno));
        return 0;
    }
    char *bytes = rt_take_memory((size_t)length + 1);
    size_t done = 0;
    int why = 0;
    while (done < (size_t)length && !rt_stop_wanted()) {
        ssize_t count = pread(memory, bytes + done, (size_t)length - done, (off_t)((uint64_t)address + done));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { why = count < 0 ? errno : 0; break; }
        done += (size_t)count;
    }
    close(memory);
    if (done == 0) {
        free(bytes);
        rt_error(rt, CALLER, "read_memory: process %lld has nothing to read at 0x%llx%s%s", (long long)pid, (unsigned long long)address, why && why != EIO ? ": " : "", why && why != EIO ? strerror(why) : "");
        return 0;
    }
    int64_t word = new_binary(bytes, done);
    free(bytes);
    return word;
}

/* ---------- network_connections ---------- */

/* Which program has a connection? /proc/net knows a connection by a number (its inode), and each program's open files are links
 * like "socket:[12345]" in /proc/PID/fd. So: read them all once, and look the numbers up.
 * The types are those of the functions that make the numbers: %llu of sscanf writes an unsigned long long, atoll gives a long long. */
typedef struct { unsigned long long inode; long long pid; } Owner;
typedef struct { Owner *items; size_t count, capacity; } Owners;

/* Which program does a connection belong to? /proc/net only gives a number (the inode of the socket). So this looks at the open files of every
 * process, and notes where it finds which number. */
static void find_owners(Owners *owners) {
    DIR *processes = opendir("/proc");
    if (!processes) return;
    for (const struct dirent *process; (process = readdir(processes)) && !rt_stop_wanted();) {
        char path[300], target[64];
        if (!isdigit((unsigned char)process->d_name[0])) continue;
        snprintf(path, sizeof(path), "/proc/%.20s/fd", process->d_name);
        DIR *files = opendir(path);
        if (!files) continue;   /* another user's program: only root sees its files */
        for (const struct dirent *file; (file = readdir(files));) {
            snprintf(path, sizeof(path), "/proc/%.20s/fd/%.20s", process->d_name, file->d_name);
            ssize_t length = readlink(path, target, sizeof(target) - 1);
            unsigned long long inode;
            if (length <= 0) continue;
            target[length] = '\0';
            if (sscanf(target, "socket:[%llu]", &inode) != 1) continue;
            if (owners->count == owners->capacity) {
                size_t capacity = owners->capacity ? owners->capacity * 2 : 256;
                Owner *bigger = realloc(owners->items, capacity * sizeof(Owner));
                if (!bigger) break;
                owners->items = bigger;
                owners->capacity = capacity;
            }
            owners->items[owners->count++] = (Owner){ inode, atoll(process->d_name) };
        }
        closedir(files);
    }
    closedir(processes);
}

/* "0100007F" is 127.0.0.1: groups of 4 bytes, each as this computer's number for it. So each group is read as a uint32_t, and in memory
 * its bytes are in the order of the network again, as inet_ntop wants them. An IPv4 address is one group, an IPv6 address four. */
static void read_net_address(const char *hex, char *text, size_t size) {
    uint32_t parts[4];
    size_t count = strlen(hex) / 8;
    for (size_t i = 0; i < count && i < 4; i++) {
        char part[9];
        memcpy(part, hex + i * 8, 8);
        part[8] = '\0';
        parts[i] = (uint32_t)strtoul(part, NULL, 16);
    }
    if (!inet_ntop(count == 4 ? AF_INET6 : AF_INET, parts, text, (socklen_t)size)) snprintf(text, size, "?");
}

/* Reads one of the lists in /proc/net: a line for each connection, with addresses in hex. */
static void read_connections(Runtime *rt, int64_t list, const char *protocol, const Owners *owners) {
    static const char *const STATES[] = { "", "connected", "connecting", "answering", "closing", "closing", "just closed", "closed", "closed by the other side", "closing", "listening", "closing" };
    char path[64], line[1024];
    snprintf(path, sizeof(path), "/proc/net/%s", protocol);
    FILE *from = fopen(path, "re");
    if (!from) return;   /* no IPv6 here, or Android, which shows them to nobody */
    while (fgets(line, sizeof(line), from)) {
        char local[33], remote[33], text[64];
        unsigned local_port, remote_port, state, user;
        unsigned long long inode;
        if (sscanf(line, " %*d: %32[0-9A-Fa-f]:%x %32[0-9A-Fa-f]:%x %x %*s %*s %*s %u %*s %llu", local, &local_port, remote, &remote_port, &state, &user, &inode) != 7) continue;
        bool udp = protocol[0] == 'u';
        int64_t map = rt_map_new();
        rt_map_put(rt, map, "protocol", rt_literal(protocol));
        read_net_address(local, text, sizeof(text));
        rt_map_put(rt, map, "address", rt_new_text(text));
        rt_map_put(rt, map, "port", local_port);
        read_net_address(remote, text, sizeof(text));
        rt_map_put(rt, map, "remote_address", rt_new_text(text));
        rt_map_put(rt, map, "remote_port", remote_port);
        rt_map_put(rt, map, "state", rt_literal(udp ? (state == 1 ? "connected" : "open") : state < sizeof(STATES) / sizeof(STATES[0]) ? STATES[state] : ""));
        const struct passwd *who = getpwuid(user);
        snprintf(text, sizeof(text), "%u", user);
        rt_map_put(rt, map, "user", rt_new_text(who ? who->pw_name : text));
        long long pid = 0;
        for (size_t i = 0; i < owners->count && inode && !pid; i++) if (owners->items[i].inode == inode) pid = owners->items[i].pid;
        rt_map_put(rt, map, "pid", pid);
        rt_builtin_list_add(rt, list, map);
    }
    fclose(from);
}

/* network_connections(). */
int64_t rt_builtin_network_connections(Runtime *rt) {
    Owners owners = { 0 };
    find_owners(&owners);
    int64_t list = rt_list_new();
    static const char *const PROTOCOLS[] = { "tcp", "tcp6", "udp", "udp6" };
    for (int i = 0; i < 4; i++) read_connections(rt, list, PROTOCOLS[i], &owners);
    free(owners.items);
    return list;
}

/* ---------- time_from: times as other systems write them ---------- */

/* Rounds down, also below 0: -1 second and a half is second -2 */
static int64_t divide_down(int64_t value, int64_t by) { return value / by - (value % by < 0); }

/* Everything here becomes what time() gives: seconds since the start of 1970, in UTC. The table needs 64 bits, and a sign: 1601 is
 * 11644473600 seconds before 1970, which is more than 32 bits hold. */
int64_t rt_builtin_time_from(Runtime *rt, int64_t value, int64_t system) {
    static const struct { const char *name; int64_t in_a_second, start; } SYSTEMS[] = {   /* start: its second 0, in ours */
        { "windows",      10000000,   -11644473600 },   /* FILETIME: steps of 100 nanoseconds since 1601 */
        { "chrome",       1000000,    -11644473600 },   /* Chrome's history: microseconds since 1601 */
        { "firefox",      1000000,    0 },              /* microseconds since 1970 */
        { "apple",        1,          978307200 },      /* macOS and iOS: seconds since 2001 */
        { "mac",          1,          -2082844800 },    /* old Macs (HFS+): seconds since 1904 */
        { "milliseconds", 1000,       0 },              /* Java, JavaScript, Android */
        { "nanoseconds",  1000000000, 0 },
    };
    const char *name = rt_is_text(system) ? (const char *)(uintptr_t)system : "";
    for (size_t i = 0; i < sizeof(SYSTEMS) / sizeof(SYSTEMS[0]); i++) {
        if (strcmp(SYSTEMS[i].name, name) != 0) continue;
        int64_t seconds;   /* the sum can be too big for 64 bits, if the value isn't a time at all. Then there's no right answer */
        if (__builtin_add_overflow(divide_down(value, SYSTEMS[i].in_a_second), SYSTEMS[i].start, &seconds)) {
            rt_error(rt, CALLER, "time_from: %lld can't be a time of \"%s\"", (long long)value, name);
            return 0;
        }
        return seconds;
    }
    if (strcmp(name, "dos") == 0) {   /* FAT and zip: the date in the upper 16 bits, the time in the lower ones, in steps of 2 seconds */
        struct tm parts = { .tm_year = (int)(value >> 25 & 127) + 80, .tm_mon = (int)(value >> 21 & 15) - 1, .tm_mday = (int)(value >> 16 & 31),
                            .tm_hour = (int)(value >> 11 & 31), .tm_min = (int)(value >> 5 & 63), .tm_sec = (int)(value & 31) * 2 };
        return timegm(&parts);
    }
    rt_error(rt, CALLER, "time_from: the second value says whose time it is: \"windows\", \"chrome\", \"firefox\", \"apple\", \"mac\", \"dos\", \"milliseconds\" or \"nanoseconds\"");
    return 0;
}
