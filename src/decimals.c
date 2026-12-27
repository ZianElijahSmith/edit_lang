/* Decimals: print_float, float_round and the others. A decimal is a word that holds a double, the 64-bit float of the
 * processor. +. and the other operators are instructions, and are in codegen.c and arm64.c.
 *
 * This file, decimals.c, is used by builtins.c. What they use is declared in edit.h. */
#include "edit.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CALLER __builtin_return_address(0)
#define MOST_DIGITS 20   /* behind the point */

/* print_float(x): prints a decimal and gives it back. A decimal comes in as a word like everything else; float_of reads its bits.
 *
 * Why int64_t, and not double? A double goes to a function in another register: xmm0 on x86-64, v0 on ARM64. The machine code of edit
 * puts all its arguments in the ordinary ones, and expects the answer in one. So with a double, this would read a register that
 * nobody has written to. */
int64_t rt_builtin_print_float(int64_t number) {
    char text[40];
    float_to_text(float_of(number), text, sizeof(text));
    rt_line_ended();
    puts(text);
    fflush(stdout);
    return number;
}

/* A text for the program: it gets memory that edit keeps count of, so that free(x) works and nothing is freed twice. */
static int64_t new_text(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = rt_take_memory(length);
    memcpy(copy, text, length);
    return rt_hand_out(copy, HANDED_TEXT, 0);
}

/* float_to_string(x): the same digits that print_float shows. */
int64_t rt_builtin_float_to_string(int64_t number) {
    char text[40];
    float_to_text(float_of(number), text, sizeof(text));
    return new_text(text);
}

/* The number with this many digits behind the point. A half goes away from 0, as people do it: 0.125 is 0.13, and not 0.12
 * as printf has it. number * 2^(digits + 1) is an odd whole number exactly when the number ends in the middle. */
static void round_to_text(double number, int digits, char *text, size_t size) {
    if (fabs(fmod(ldexp(number, digits + 1), 2)) == 1) {
        snprintf(text, size, "%.*f", digits + 1, fabs(number));   /* exact: "0.125", and always with a 5 at the end */
        size_t last = strlen(text) - 1;
        text[last--] = '\0';
        if (text[last] == '.') text[last--] = '\0';
        size_t at = last + 1;
        bool carry = true;
        while (carry && at-- > 0) {
            if (text[at] == '.') continue;
            carry = text[at] == '9';
            text[at] = carry ? '0' : (char)(text[at] + 1);
        }
        const char *front = carry ? (number < 0 ? "-1" : "1") : number < 0 ? "-" : "";   /* 9.5 has become 0, and is 10 */
        size_t more = strlen(front);
        memmove(text + more, text, strlen(text) + 1);
        memcpy(text, front, more);
        return;
    }
    snprintf(text, size, "%.*f", digits, number);
    if (strtod(text, NULL) == 0) snprintf(text, size, "%.*f", digits, 0.0);   /* not -0.00 */
}

/* Checks how many digits someone asked for. "digits" is still the whole word here. Only after this check do the callers make an int of
 * it, which is what the * in "%.*f" takes: before, 4294967298 would have become 2. */
static bool need_digits(Runtime *rt, void *caller, const char *who, int64_t digits) {
    if (digits >= 0 && digits <= MOST_DIGITS) return true;
    rt_error(rt, caller, "%s: 0 to %d digits behind the point, not %lld", who, MOST_DIGITS, (long long)digits);
    return false;
}

/* float_to_string(2.5, 2) is "2.50" */
int64_t rt_builtin_float_to_string_digits(Runtime *rt, int64_t word, int64_t digits) {
    if (!need_digits(rt, CALLER, "float_to_string", digits)) return 0;
    double number = float_of(word);
    if (!isfinite(number)) return rt_builtin_float_to_string(word);
    char text[DBL_MAX_10_EXP + MOST_DIGITS + 10];   /* DBL_MAX_10_EXP is 308: a double has up to 309 digits. 10: sign, point, 0 */
    round_to_text(number, (int)digits, text, sizeof(text));
    return new_text(text);
}

/* float_round(x, digits). It rounds the number as it's written, not as it's stored: so 2.675 to 2 digits is 2.68, as on paper, although the
 * stored number is a tiny bit below 2.675. */
int64_t rt_builtin_float_round_digits(Runtime *rt, int64_t word, int64_t digits) {
    if (!need_digits(rt, CALLER, "float_round", digits)) return 0;
    double number = float_of(word);
    if (!isfinite(number)) return word;
    char text[DBL_MAX_10_EXP + MOST_DIGITS + 10];
    round_to_text(number, (int)digits, text, sizeof(text));
    return word_of(strtod(text, NULL));
}

int64_t rt_builtin_float_round(int64_t word) { return word_of(round(float_of(word)) + 0.0); }   /* + 0.0: not -0.0 */

int64_t rt_builtin_float_sqrt(int64_t word) { return word_of(sqrt(float_of(word))); }

int64_t rt_builtin_integer_to_float(int64_t number) { return word_of((double)number); }

/* Leaves out what's behind the point. The two limits are -2^63 and 2^63, as decimals. The biggest int64_t is 2^63 - 1, and no double is
 * exactly that: hence "<" 2^63 at the upper end, and ">=" at the lower. In C it's undefined to turn a decimal outside of them into an
 * int64_t. */
int64_t rt_builtin_float_to_integer(Runtime *rt, int64_t word) {
    double number = float_of(word);
    if (number >= -9223372036854775808.0 && number < 9223372036854775808.0) return (int64_t)number;
    char text[40];
    float_to_text(number, text, sizeof(text));
    rt_error(rt, CALLER, "float_to_integer: %s doesn't fit in a 64-bit whole number", text);
    return 0;
}

/* Reads as far as it's a number, like string_to_integer: "2.5 kg" is 2.5, and a text without one is 0.0 */
int64_t rt_builtin_string_to_float(const char *text) { return word_of(text ? strtod(text, NULL) : 0.0); }

int64_t rt_builtin_float_absolute(int64_t number) { return number & INT64_MAX; }   /* the first bit is the minus sign */
int64_t rt_builtin_float_minimum(int64_t a, int64_t b) { return float_of(b) < float_of(a) ? b : a; }
int64_t rt_builtin_float_maximum(int64_t a, int64_t b) { return float_of(b) > float_of(a) ? b : a; }

/* ---------- Curves, powers and logarithms ----------
 *
 * All of these are C's own functions. Angles are in radians: a whole turn is 2 *. float_pi(). What has no answer, like the logarithm of a
 * number below 0, is nan, as with float_sqrt. */
int64_t rt_builtin_float_pi(void) { return word_of(3.14159265358979323846); }
int64_t rt_builtin_float_sine(int64_t angle) { return word_of(sin(float_of(angle))); }
int64_t rt_builtin_float_cosine(int64_t angle) { return word_of(cos(float_of(angle))); }
int64_t rt_builtin_float_tangent(int64_t angle) { return word_of(tan(float_of(angle))); }
/* The way back: the angle of the point (x, y). With both of them it's right all around; y / x alone couldn't tell (1, 1) from (-1, -1). */
int64_t rt_builtin_float_angle(int64_t y, int64_t x) { return word_of(atan2(float_of(y), float_of(x))); }
int64_t rt_builtin_float_power(int64_t x, int64_t y) { return word_of(pow(float_of(x), float_of(y))); }
int64_t rt_builtin_float_exponential(int64_t x) { return word_of(exp(float_of(x))); }
int64_t rt_builtin_float_logarithm(int64_t x) { return word_of(log(float_of(x))); }
/* log2 and log10 are exact where log(x) / log(base) is off by the last digit: 1000 to the base 10 is 3 */
int64_t rt_builtin_float_logarithm_to(int64_t x, int64_t base) {
    double number = float_of(x), to = float_of(base);
    return word_of(to == 2 ? log2(number) : to == 10 ? log10(number) : log(number) / log(to));
}
int64_t rt_builtin_float_floor(int64_t x) { return word_of(floor(float_of(x))); }
int64_t rt_builtin_float_ceiling(int64_t x) { return word_of(ceil(float_of(x)) + 0.0); }   /* + 0.0: not -0.0 */
int64_t rt_builtin_float_remainder(int64_t x, int64_t y) { return word_of(fmod(float_of(x), float_of(y))); }   /* like %, with the sign of x */

/* integer_power(2, 10): whole numbers. It wraps around at 64 bits like * does, so it multiplies without a sign. */
int64_t rt_builtin_integer_power(Runtime *rt, int64_t base, int64_t exponent) {
    if (exponent < 0) { rt_error(rt, CALLER, "integer_power: %lld is below 0, and the answer would be a fraction (float_power gives one)", (long long)exponent); return 0; }
    uint64_t result = 1, square = (uint64_t)base;
    for (; exponent; exponent >>= 1, square *= square) if (exponent & 1) result *= square;
    return (int64_t)result;
}
int64_t rt_builtin_count_bits(int64_t number) { return __builtin_popcountll((uint64_t)number); }
