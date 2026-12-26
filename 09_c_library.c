/* The C half of 09_c_library.edit. EXTENDING.txt explains every step.
 *
 *     cc -shared -fPIC -O2 -o 09_c_library.so 09_c_library.c
 *     edit_lang 09_c_library.edit
 *
 * Every value edit gives is one 64-bit word, and so is every answer: int64_t for a number, a pointer for an address. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Numbers in, a number out. */
int64_t add(int64_t a, int64_t b) { return a + b; }

/* A text of edit is a C string: the address of its bytes, with a 0 after the last one. */
int64_t count_letter(const char *text, int64_t letter) {
    int64_t count = 0;
    for (; *text; text++) if (*text == (char)letter) count++;
    return count;
}

/* New memory from C. Whoever made it gives it back: that's forget() here, not edit's free(). */
char *repeat(const char *text, int64_t times) {
    size_t length = strlen(text);
    char *result = malloc(length * (size_t)times + 1);
    if (!result) return NULL;   /* 0 in edit */
    for (int64_t i = 0; i < times; i++) memcpy(result + (size_t)i * length, text, length);
    result[length * (size_t)times] = '\0';
    return result;
}

void forget(void *memory) { free(memory); }

/* A struct is bytes: <<x::32-little, y::32-little>> makes one, and takes one apart. */
struct point { int32_t x, y; };

void move_point(struct point *point, int64_t x, int64_t y) {
    point->x += (int32_t)x;
    point->y += (int32_t)y;
}

/* C calls a function of edit: a func, or code_address(:name). */
int64_t sum_of(int64_t (*function)(int64_t), int64_t count) {
    int64_t sum = 0;
    for (int64_t i = 0; i < count; i++) sum += function(i);
    return sum;
}

/* An int is only 32 bits, so edit needs signed_32 to see that this is below 0. */
int below_zero(void) { return -5; }
