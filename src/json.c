/* JSON: json_to_value makes lists, maps, texts and numbers of it, and value_to_json writes them again.
 *
 * This file, json.c, is used by builtins.c. What they use is declared in edit.h. */
#include "edit.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define CALLER __builtin_return_address(0)
#define DEEPEST 1000   /* lists in lists */

/* What a word can't say: 1 is 1, and not true. These three texts have an address of their own, that value_to_json knows.
 * That's why they're arrays: for a const char * to "true", the compiler may use the same bytes as for another "true" in the program. */
static char TRUE_WORD[] = "true", FALSE_WORD[] = "false", NULL_WORD[] = "null";

/* true, false and null in JSON are three fixed words. They're handed out as if written in the program, so nothing ever frees them. */
static int64_t json_word(char *word) {
    int64_t address = (int64_t)(uintptr_t)word;
    return rt_kind_of(address) == HANDED_LITERAL ? address : rt_hand_out(word, HANDED_LITERAL, 0);
}
int64_t rt_builtin_json_true(void)  { return json_word(TRUE_WORD); }
int64_t rt_builtin_json_false(void) { return json_word(FALSE_WORD); }
int64_t rt_builtin_json_null(void)  { return json_word(NULL_WORD); }

/* ---------- Reading ---------- */

/* Where the reading is. It moves with "at", an address and not a number, because the text stays where it is. "why" is a fixed array: a
 * message that would be longer is cut off, and there's nothing to free when the reading ends in the middle. */
typedef struct { Runtime *rt; const char *at; char why[160]; } Reader;

static bool wrong(Reader *in, const char *format, ...) __attribute__((format(printf, 2, 3)));
/* Notes the first thing that's wrong, and gives false, so that "return wrong(...)" ends the reading. */
static bool wrong(Reader *in, const char *format, ...) {
    if (in->why[0]) return false;
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(in->why, sizeof(in->why), format, arguments);
    va_end(arguments);
    return false;
}

/* The same for "something else should be here", with the letter that is. A letter can have up to 4 bytes in UTF-8. */
static bool expected(Reader *in, const char *what) {
    char here[8] = { 0 };
    for (size_t i = 0; i < 4 && in->at[i] && (i == 0 || ((unsigned char)in->at[i] & 0xc0) == 0x80); i++) here[i] = in->at[i];
    return *in->at ? wrong(in, "expected %s, but here is '%s'", what, *in->at == '\n' ? "\\n" : here) : wrong(in, "expected %s, but the text ends here", what);
}

/* Skips spaces and new lines, which may be between any two things in JSON. */
static void skip_blank(Reader *in) { in->at += strspn(in->at, " \t\r\n"); }

/* Writes a letter's number (its Unicode code point) as UTF-8: 1 to 4 bytes. The highest number is 10ffff, 21 bits: so 32 are enough, and
 * 16, as in a \u, are not. */
static size_t put_letter(char *out, uint32_t code) {
    if (code < 0x80) { out[0] = (char)code; return 1; }
    if (code < 0x800) { out[0] = (char)(0xc0 | code >> 6); out[1] = (char)(0x80 | (code & 0x3f)); return 2; }
    if (code < 0x10000) { out[0] = (char)(0xe0 | code >> 12); out[1] = (char)(0x80 | (code >> 6 & 0x3f)); out[2] = (char)(0x80 | (code & 0x3f)); return 3; }
    out[0] = (char)(0xf0 | code >> 18); out[1] = (char)(0x80 | (code >> 12 & 0x3f)); out[2] = (char)(0x80 | (code >> 6 & 0x3f)); out[3] = (char)(0x80 | (code & 0x3f));
    return 4;
}

/* Reads the four hex digits of \u00e9. The answer goes to *code, because every number, also 0, can be one: the bool says whether it is.
 * isxdigit and its family take 0 to 255, and a char can be negative: hence (unsigned char). */
static bool four_digits(const char *at, uint32_t *code) {
    *code = 0;
    for (int i = 0; i < 4; i++) {
        if (!isxdigit((unsigned char)at[i])) return false;
        *code = *code * 16 + (uint32_t)(isdigit((unsigned char)at[i]) ? at[i] - '0' : tolower((unsigned char)at[i]) - 'a' + 10);
    }
    return true;
}

/* Reads "...". First it finds the end, to know how much memory it needs at most, then it copies and turns \n and the like into what they mean. */
static bool read_text(Reader *in, int64_t *out) {
    const char *end = ++in->at;   /* the text is never longer than what it's written with */
    while (*end && *end != '"') end += *end == '\\' && end[1] ? 2 : 1;
    if (!*end) return wrong(in, "this text has no \" at its end");
    char *text = rt_take_memory((size_t)(end - in->at) + 1);
    size_t length = 0;
    while (*in->at != '"') {
        char c = *in->at;
        if ((unsigned char)c < 32) { free(text); return wrong(in, "a line end or tab in a text is written as \\n or \\t"); }
        if (c != '\\') { text[length++] = c; in->at++; continue; }
        static const char LETTERS[] = "\"\\/bfnrt", MEANS[] = "\"\\/\b\f\n\r\t";
        const char *known = strchr(LETTERS, in->at[1]);
        if (known) { text[length++] = MEANS[known - LETTERS]; in->at += 2; continue; }
        uint32_t code, second;
        if (in->at[1] != 'u' || !four_digits(in->at + 2, &code)) { free(text); return wrong(in, "\\%c means nothing in JSON", in->at[1]); }
        in->at += 6;
        if (code >= 0xd800 && code < 0xdc00 && in->at[0] == '\\' && in->at[1] == 'u' && four_digits(in->at + 2, &second) && second >= 0xdc00 && second < 0xe000) {
            code = 0x10000 + ((code - 0xd800) << 10) + (second - 0xdc00);   /* a letter in two halves, like an emoji */
            in->at += 6;
        } else if (code >= 0xd800 && code < 0xe000) code = 0xfffd;          /* half a letter */
        length += put_letter(text + length, code);
    }
    in->at++;
    text[length] = '\0';
    *out = rt_hand_out_read(text, length);
    return true;
}

/* Reads a number. With a point or an e it becomes a decimal, else a whole number. *out is a word in both cases: a decimal goes in with
 * its bits as they are (word_of), and one that's too long as the address of a text. */
static bool read_number(Reader *in, int64_t *out) {
    const char *c = in->at + (*in->at == '-');
    size_t digits = strspn(c, "0123456789");
    if (digits == 0 || (digits > 1 && c[0] == '0')) return wrong(in, digits ? "a number doesn't start with a 0" : "a - needs a number after it");
    c += digits;
    bool whole = true;
    if (*c == '.') { whole = false; digits = strspn(++c, "0123456789"); if (!digits) return wrong(in, "a decimal needs a digit after its point"); c += digits; }
    if (*c == 'e' || *c == 'E') {
        whole = false;
        c++;
        if (*c == '+' || *c == '-') c++;
        digits = strspn(c, "0123456789");
        if (!digits) return wrong(in, "after the e of a number comes its exponent");
        c += digits;
    }
    if (whole) {
        errno = 0;
        *out = strtoll(in->at, NULL, 10);
        if (errno == ERANGE) {   /* it doesn't fit in 64 bits. A decimal would lose its last digits, and it may be the number of an account */
            size_t length = (size_t)(c - in->at);
            char *text = rt_take_memory(length + 1);
            memcpy(text, in->at, length);
            text[length] = '\0';
            *out = rt_hand_out_read(text, length);
        }
    }
    if (!whole) {
        double number = strtod(in->at, NULL);
        if (number - number != 0) return wrong(in, "this number is too big");
        *out = word_of(number);
    }
    in->at = c;
    return true;
}

/* Reads any value. A list or map has values in it, so this calls itself. "depth" stops a text with a million [ from using up the stack. */
static bool read_value(Reader *in, int64_t *out, int depth) {
    skip_blank(in);
    char c = *in->at;
    if (c == '"') return read_text(in, out);
    if (c == '-' || isdigit((unsigned char)c)) return read_number(in, out);
    if (c == '[' || c == '{') {
        bool map = c == '{';
        char close = map ? '}' : ']';
        if (depth >= DEEPEST) return wrong(in, "this is more than %d lists and maps inside each other", DEEPEST);
        int64_t all = map ? rt_map_new() : rt_list_new();
        in->at++;
        skip_blank(in);
        bool ok = true, first = true;
        while (ok && *in->at != close) {
            int64_t key = 0, value;
            if (!first) {
                if (*in->at != ',') { ok = expected(in, map ? "',' or '}'" : "',' or ']'"); break; }
                in->at++;
                skip_blank(in);
            }
            first = false;
            if (map) {
                if (*in->at != '"') { ok = expected(in, "a key in double quotes"); break; }
                if (!read_text(in, &key)) { ok = false; break; }
                skip_blank(in);
                if (*in->at != ':') { ok = expected(in, "a ':' and the value"); rt_builtin_free(in->rt, key); break; }
                in->at++;
            }
            ok = read_value(in, &value, depth + 1);
            if (ok && map) {
                int64_t before = rt_builtin_map_get(in->rt, all, key);
                rt_builtin_map_set(in->rt, all, key, value);   /* the map has a copy of the key */
                if (rt_kind_of(before) != HANDED_NONE) rt_builtin_free_all(in->rt, before);   /* a key that's there twice */
            } else if (ok) rt_builtin_list_add(in->rt, all, value);
            if (key) rt_builtin_free(in->rt, key);
            if (ok) skip_blank(in);
        }
        if (!ok) { rt_builtin_free_all(in->rt, all); return false; }
        in->at++;
        *out = all;
        return true;
    }
    static const struct { const char *word; int64_t value; } WORDS[] = { { "true", 1 }, { "false", 0 }, { "null", 0 } };
    for (size_t i = 0; i < 3; i++) {
        size_t length = strlen(WORDS[i].word);
        if (strncmp(in->at, WORDS[i].word, length) != 0 || isalnum((unsigned char)in->at[length])) continue;
        in->at += length;
        *out = WORDS[i].value;
        return true;
    }
    return expected(in, "a value");
}

/* json_to_value(text). After the value nothing but spaces may follow. If something's wrong, what was made so far is freed before the error. */
int64_t rt_builtin_json_to_value(Runtime *rt, const char *text) {
    if (!rt_is_text((int64_t)(uintptr_t)text)) { rt_error(rt, CALLER, "json_to_value takes a text"); return 0; }
    Reader in = { .rt = rt, .at = text };
    int64_t value = 0;
    bool ok = read_value(&in, &value, 0);
    if (ok) {
        skip_blank(&in);
        if (*in.at || (size_t)(in.at - text) != rt_text_length(text)) {
            if (rt_kind_of(value) != HANDED_NONE) rt_builtin_free_all(rt, value);
            ok = expected(&in, "the end");
        }
    }
    if (ok) return value;
    int line = 1;
    for (const char *c = text; c < in.at; c++) if (*c == '\n') line++;
    rt_error(rt, CALLER, "json_to_value: line %d of the text: %s", line, in.why);
    return 0;
}

/* ---------- Writing ---------- */

/* Where the writing is. "map" and "first" belong to the list or map that's being written now, so write_value has to put "map" back after
 * an inner one. "out" is a FILE *, although nothing goes to a file: with that, fprintf and fputs can write into memory. */
typedef struct { FILE *out; char why[160]; int depth; bool map, first; } Writer;

static void write_value(Writer *to, int64_t value);

/* Writes a text with quotes, and with \n and so on for what can't be in one. Bytes that aren't UTF-8 are an error: JSON can't hold them. */
static void write_text(Writer *to, const char *text, size_t length) {
    fputc('"', to->out);
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];   /* as a char, an é would be negative on x86-64: less than 32, and ffffffc3 with %x */
        if (c == '"' || c == '\\') fprintf(to->out, "\\%c", c);
        else if (c == '\n') fputs("\\n", to->out);
        else if (c == '\t') fputs("\\t", to->out);
        else if (c == '\r') fputs("\\r", to->out);
        else if (c < 32 || c == 127) fprintf(to->out, "\\u%04x", c);
        else if (c < 0x80) fputc(c, to->out);
        else {   /* a whole letter, or else it isn't text at all */
            size_t more = c >= 0xf0 && c < 0xf5 ? 3 : c >= 0xe0 ? 2 : c >= 0xc2 ? 1 : 0;
            bool good = more > 0 && c < 0xf5 && i + more < length;
            for (size_t k = 1; good && k <= more; k++) good = ((unsigned char)text[i + k] & 0xc0) == 0x80;
            if (!good) { snprintf(to->why, sizeof(to->why), "this binary isn't text (byte %zu is 0x%02x), and JSON is only text", i, c); return; }
            fwrite(text + i, 1, more + 1, to->out);
            i += more;
        }
    }
    fputc('"', to->out);
}

/* Writes one item of a list, or one key and its value, with the comma in front. rt_visit_collection calls this, for any kind of visitor,
 * so it passes the Writer on as a void *. For a list "key" is the place, and isn't used. */
static void write_part(void *context, int64_t key, int64_t value) {
    Writer *to = context;
    if (to->why[0]) return;
    if (!to->first) fputc(',', to->out);
    if (to->map) {
        if (rt_is_text(key)) write_text(to, (const char *)(uintptr_t)key, rt_text_length((const char *)(uintptr_t)key));
        else fprintf(to->out, "\"%lld\"", (long long)key);
        fputc(':', to->out);
    }
    write_value(to, value);
    to->first = false;
}

/* Writes any value, and calls itself for what's in a list or map. */
static void write_value(Writer *to, int64_t value) {
    HandedKind kind = rt_kind_of(value);
    if (value == (int64_t)(uintptr_t)TRUE_WORD || value == (int64_t)(uintptr_t)FALSE_WORD || value == (int64_t)(uintptr_t)NULL_WORD) {
        fputs((const char *)(uintptr_t)value, to->out);
    } else if (rt_is_text(value)) {
        write_text(to, (const char *)(uintptr_t)value, rt_text_length((const char *)(uintptr_t)value));
    } else if (kind == HANDED_LIST || kind == HANDED_MAP) {
        if (to->depth >= DEEPEST) { snprintf(to->why, sizeof(to->why), "this is more than %d lists and maps inside each other (or one is inside itself)", DEEPEST); return; }
        bool outer_map = to->map;
        to->map = kind == HANDED_MAP;
        to->first = true;
        to->depth++;
        fputc(to->map ? '{' : '[', to->out);
        rt_visit_collection(value, write_part, to);
        fputc(kind == HANDED_MAP ? '}' : ']', to->out);
        to->depth--;
        to->map = outer_map;
    } else if (kind == HANDED_FUNCTION || kind == HANDED_MEMORY) {
        snprintf(to->why, sizeof(to->why), "%s can't be written as JSON", kind == HANDED_FUNCTION ? "a function" : "memory from allocate");
    } else if (looks_like_float(value)) {
        char number[40];
        float_to_text(float_of(value), number, sizeof(number));
        fputs(number, to->out);
    } else fprintf(to->out, "%lld", (long long)value);
}

/* value_to_json(x). It prints into memory (open_memstream), so there's no limit on the length. */
int64_t rt_builtin_value_to_json(Runtime *rt, int64_t value) {
    char *text = NULL;   /* the stream remembers the addresses of these two, and writes to them until fclose. Only then do they count */
    size_t length = 0;
    Writer to = { .out = open_memstream(&text, &length) };
    if (!to.out) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    write_value(&to, value);
    fclose(to.out);
    if (!to.why[0]) return rt_hand_out(text, HANDED_TEXT, 0);
    free(text);
    rt_error(rt, CALLER, "value_to_json: %s", to.why);
    return 0;
}
