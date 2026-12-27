/* Builtins that need nothing from the engine but memory: lists, maps, text, time, and the system.
 *
 * This file, library.c, is used by arm64.c, builtins.c, codegen.c, disassemble.c, elf.c, forensics.c, hardware.c, image.c, json.c,
 * outside.c, patterns.c, processes.c, prompt.c, runtime.c and web.c. What they use is declared in edit.h. */
#include "edit.h"
#include "image.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CALLER __builtin_return_address(0)

/* A list. It only holds words, so it doesn't know whether an item is a number, a text or another list; rt_kind_of finds that out. "items"
 * is memory of its own, because it has to move when it grows. The List itself never moves: the program holds its address. */
typedef struct { int64_t *items; size_t count, capacity; } List;

/* A map keeps its pairs in the order they came. index[] leads from a key's hash to its pair.
 *
 *   uint64_t hash    it's kept, although it could be worked out again from the key: when the index is made new, no text has to be read
 *                    again, and two different texts nearly always have different hashes, so they needn't be compared letter by letter
 *   bool used        a field of its own, because every key and every value is allowed, also 0: none is left to mean "removed"
 *   int32_t *index   the number of a pair and not its address, because the pairs move when they grow. It has a sign for the -1. 32 bits
 *                    and not 64, because then twice as many fit in the processor's cache; the numbers would run out at 2 billion pairs,
 *                    or 64 GB */
typedef struct { int64_t key, value; uint64_t hash; bool used; } Pair;
typedef struct {
    Pair    *pairs;
    size_t   pair_count, pair_capacity;   /* with the removed ones that are still in between */
    size_t   count;
    int32_t *index;                       /* a pair, or -1 */
    size_t   index_capacity;              /* a power of two, or 0 */
} Map;

/* realloc that never gives NULL: without memory there's no way to go on. */
static void *grow(void *memory, size_t size) {
    void *next = realloc(memory, size);
    if (!next) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    return next;
}

/* ---------- Comparing words: texts by what they say, everything else as a number ---------- */

/* Are two words the same for a list or map? Two texts are when they say the same, even if they're in different places in memory. Everything else
 * is compared as a number. */
static bool same_value(int64_t a, int64_t b) {
    if (a == b) return true;
    if (!rt_is_text(a) || !rt_is_text(b)) return false;
    const char *left = (const char *)(uintptr_t)a, *right = (const char *)(uintptr_t)b;
    size_t length = rt_text_length(left);
    return length == rt_text_length(right) && memcmp(left, right, length) == 0;
}

/* A number that's the same for equal values, and spread out for different ones: maps use it to find a key without looking at all of them. For
 * texts it's the FNV-1a hash. */
static uint64_t hash_value(int64_t word) {
    if (rt_is_text(word)) {
        const unsigned char *text = (const unsigned char *)(uintptr_t)word;   /* FNV-1a wants 0 to 255. A char can be negative */
        uint64_t hash = 0xcbf29ce484222325u;
        for (size_t i = 0, length = rt_text_length((const char *)text); i < length; i++) hash = (hash ^ text[i]) * 0x100000001b3u;
        return hash ^ (hash >> 32);
    }
    uint64_t hash = (uint64_t)word * 0x9e3779b97f4a7c15u;
    return hash ^ (hash >> 32);
}

/* For sorting: numbers first, from low to high, then texts by their bytes.
 *
 * qsort sorts anything, so it only knows addresses without a type: hence const void *. Behind each is an item of the list, not a text.
 * (left > right) - (left < right) is 1, 0 or -1. left - right would be shorter, but the distance between two 64-bit numbers can be more
 * than 64 bits with a sign hold, and an int, the answer, has only 32. */
static int compare_values(const void *a, const void *b) {
    int64_t left = *(const int64_t *)a, right = *(const int64_t *)b;
    bool left_text = rt_is_text(left), right_text = rt_is_text(right);
    if (left_text != right_text) return left_text ? 1 : -1;
    if (!left_text) return (left > right) - (left < right);
    size_t left_length = rt_text_length((const char *)(uintptr_t)left), right_length = rt_text_length((const char *)(uintptr_t)right);
    int order = memcmp((const void *)(uintptr_t)left, (const void *)(uintptr_t)right, left_length < right_length ? left_length : right_length);
    return order ? order : (left_length > right_length) - (left_length < right_length);
}

/* "5", or what kind of thing it is: for "list_get: 5 isn't a list"
 *
 *   char *buffer    the caller's room for the digits, so there's nothing to free. The callers have char number[24]: the longest number,
 *                   -9223372036854775808, is 20 characters and the 0. For a list or a text the answer is a fixed text instead
 *   (long long)     %lld wants exactly this type. int64_t has the same 64 bits, but on Linux it's a "long", and gcc would warn */
static const char *describe_word(int64_t word, char *buffer, size_t size) {
    switch (rt_kind_of(word)) {
        case HANDED_TEXT: case HANDED_LITERAL: return "a text";
        case HANDED_BYTES:  return "a binary";
        case HANDED_LIST:   return "a list";
        case HANDED_MAP:    return "a map";
        case HANDED_MEMORY: return "memory from allocate";
        case HANDED_FUNCTION: return "a function";
        default: snprintf(buffer, size, "%lld", (long long)word); return buffer;
    }
}

/* ---------- Lists ---------- */

/* Makes an empty list and hands it to the program. What the program holds is just the address of this List; rt_hand_out writes down that a list
 * is there, so that edit can tell it from a number later. */
int64_t rt_list_new(void) {
    List *list = rt_take_memory(sizeof(List));
    memset(list, 0, sizeof(*list));
    return rt_hand_out(list, HANDED_LIST, 0);
}

/* Every list builtin calls this first: it checks that the word is a list, and stops with an error that says what it is instead. "caller" is the
 * place in the edit program, for the line number in the message. */
static List *need_list(Runtime *rt, void *caller, const char *who, int64_t word) {
    if (rt_kind_of(word) == HANDED_LIST) return (List *)(uintptr_t)word;
    char number[24];
    rt_error(rt, caller, "%s: this isn't a list, but %s", who, describe_word(word, number, sizeof(number)));
    return NULL;
}

/* Checks that item n is there. Items count from 0. */
static bool need_item(Runtime *rt, void *caller, const char *who, const List *list, int64_t n) {
    if (n >= 0 && (size_t)n < list->count) return true;
    if (list->count == 0) rt_error(rt, caller, "%s: there's no item %lld, the list is empty", who, (long long)n);
    else rt_error(rt, caller, "%s: there's no item %lld, the list has 0 to %zu", who, (long long)n, list->count - 1);
    return false;
}

/* Adds an item. When the list is full its room is doubled, so adding is quick however long the list gets. */
static void list_push(List *list, int64_t value) {
    if (list->count == list->capacity) {
        list->capacity = list->capacity ? list->capacity * 2 : 8;
        list->items = grow(list->items, list->capacity * sizeof(int64_t));
    }
    list->items[list->count++] = value;
}

/* list_add(list, value). It gives the list back, so calls can go in a row with |>. */
int64_t rt_builtin_list_add(Runtime *rt, int64_t word, int64_t value) {
    List *list = need_list(rt, CALLER, "list_add", word);
    if (list) list_push(list, value);
    return word;
}

/* n can be the length too: then it's list_add */
int64_t rt_builtin_list_insert(Runtime *rt, int64_t word, int64_t n, int64_t value) {
    List *list = need_list(rt, CALLER, "list_insert", word);
    if (!list) return word;
    if (n < 0 || (size_t)n > list->count) {
        rt_error(rt, CALLER, "list_insert: %lld isn't a place in this list, which has 0 to %zu", (long long)n, list->count);
        return word;
    }
    list_push(list, 0);
    memmove(list->items + n + 1, list->items + n, (list->count - 1 - (size_t)n) * sizeof(int64_t));
    list->items[n] = value;
    return word;
}

/* list_reverse(list): swaps the first with the last, and so on to the middle. It changes the list itself. */
int64_t rt_builtin_list_reverse(Runtime *rt, int64_t word) {
    List *list = need_list(rt, CALLER, "list_reverse", word);
    for (size_t i = 0; list && i < list->count / 2; i++) {
        int64_t first = list->items[i];
        list->items[i] = list->items[list->count - 1 - i];
        list->items[list->count - 1 - i] = first;
    }
    return word;
}

/* list_get(list, n), and also list[n]: after rt_error in need_item nothing here goes on, the 0 is only for the compiler. */
int64_t rt_builtin_list_get(Runtime *rt, int64_t word, int64_t n) {
    List *list = need_list(rt, CALLER, "list_get", word);
    return list && need_item(rt, CALLER, "list_get", list, n) ? list->items[n] : 0;
}

/* list_set(list, n, value). The old value isn't freed: it could be in use somewhere else. */
int64_t rt_builtin_list_set(Runtime *rt, int64_t word, int64_t n, int64_t value) {
    List *list = need_list(rt, CALLER, "list_set", word);
    if (list && need_item(rt, CALLER, "list_set", list, n)) list->items[n] = value;
    return word;
}

/* list_remove(list, n): takes an item out and gives it. The items after it move one place forward. */
int64_t rt_builtin_list_remove(Runtime *rt, int64_t word, int64_t n) {
    List *list = need_list(rt, CALLER, "list_remove", word);
    if (!list || !need_item(rt, CALLER, "list_remove", list, n)) return 0;
    int64_t value = list->items[n];
    list->count--;
    memmove(list->items + n, list->items + n + 1, (list->count - (size_t)n) * sizeof(int64_t));
    return value;
}

/* list_length(list). */
int64_t rt_builtin_list_length(Runtime *rt, int64_t word) {
    List *list = need_list(rt, CALLER, "list_length", word);
    return list ? (int64_t)list->count : 0;
}

/* list_find(list, value): the place of the first item like this, or -1. */
int64_t rt_builtin_list_find(Runtime *rt, int64_t word, int64_t value) {
    List *list = need_list(rt, CALLER, "list_find", word);
    for (size_t i = 0; list && i < list->count; i++) if (same_value(list->items[i], value)) return (int64_t)i;
    return -1;
}

/* list_sort(list): numbers by size, texts by the alphabet. qsort is C's own sorting function. */
int64_t rt_builtin_list_sort(Runtime *rt, int64_t word) {
    List *list = need_list(rt, CALLER, "list_sort", word);
    if (list && list->count > 1) qsort(list->items, list->count, sizeof(int64_t), compare_values);
    return word;
}

/* ---------- Lists and functions ---------- */

/* A function of the program, called from C: one or two words go in, one comes out. The answer is a word also where only yes or no
 * matters. With bool, C would look at its lowest byte alone, and 256 would count as false. A cast needs the detour through uintptr_t,
 * because C has no direct way from an address of data to one of a function. */
typedef int64_t (*Function1)(int64_t);
typedef int64_t (*Function2)(int64_t, int64_t);

/* The function may change the list, or even free it, so every round looks at it again. */
static bool next_item(int64_t word, size_t i, int64_t *item) {
    if (rt_kind_of(word) != HANDED_LIST) return false;
    const List *list = (const List *)(uintptr_t)word;
    if (i >= list->count) return false;
    *item = list->items[i];
    return true;
}

/* A new list of what the function gives for each item */
int64_t rt_builtin_list_map(Runtime *rt, int64_t word, int64_t function) {
    if (!need_list(rt, CALLER, "list_map", word)) return 0;
    Function1 call = (Function1)(uintptr_t)rt_need_function(rt, CALLER, "list_map", function, 1);
    if (!call) return 0;
    int64_t made = rt_list_new(), item;
    for (size_t i = 0; next_item(word, i, &item); i++) list_push((List *)(uintptr_t)made, call(item));
    return made;
}

/* A new list of the items for which the function gives true */
int64_t rt_builtin_list_filter(Runtime *rt, int64_t word, int64_t function) {
    if (!need_list(rt, CALLER, "list_filter", word)) return 0;
    Function1 call = (Function1)(uintptr_t)rt_need_function(rt, CALLER, "list_filter", function, 1);
    if (!call) return 0;
    int64_t made = rt_list_new(), item;
    for (size_t i = 0; next_item(word, i, &item); i++) if (call(item)) list_push((List *)(uintptr_t)made, item);
    return made;
}

/* start, then f.(start, item 0), then f.(that, item 1), ... */
int64_t rt_builtin_list_reduce(Runtime *rt, int64_t word, int64_t start, int64_t function) {
    if (!need_list(rt, CALLER, "list_reduce", word)) return 0;
    Function2 call = (Function2)(uintptr_t)rt_need_function(rt, CALLER, "list_reduce", function, 2);
    if (!call) return 0;
    int64_t total = start, item;
    for (size_t i = 0; next_item(word, i, &item); i++) total = call(total, item);
    return total;
}

/* Merge sort: items that go in either order stay as they were, and a function that contradicts itself does no harm. */
static void merge_sort(int64_t *items, int64_t *spare, size_t count, Function2 goes_first) {
    if (count < 2) return;
    size_t half = count / 2, left = 0, right = half;
    merge_sort(items, spare, half, goes_first);
    merge_sort(items + half, spare, count - half, goes_first);
    for (size_t i = 0; i < count; i++) {
        bool take_right = left == half || (right < count && goes_first(items[right], items[left]));
        spare[i] = take_right ? items[right++] : items[left++];
    }
    memcpy(items, spare, count * sizeof(int64_t));
}

/* Sorts it in place: the function says whether its first value goes before its second. */
int64_t rt_builtin_list_sort_by(Runtime *rt, int64_t word, int64_t function) {
    List *list = need_list(rt, CALLER, "list_sort", word);
    if (!list) return 0;
    Function2 goes_first = (Function2)(uintptr_t)rt_need_function(rt, CALLER, "list_sort", function, 2);
    if (!goes_first || list->count < 2) return word;
    /* on a copy: the function could do anything to the list. An error in it leaves the list as it was */
    size_t count = list->count;
    int64_t copy = rt_list_new();
    List *work = (List *)(uintptr_t)copy;
    work->items = grow(NULL, 2 * count * sizeof(int64_t));
    work->count = count;
    work->capacity = 2 * count;
    memcpy(work->items, list->items, count * sizeof(int64_t));
    merge_sort(work->items, work->items + count, count, goes_first);
    if (rt_kind_of(word) == HANDED_LIST && list->count == count) memcpy(list->items, work->items, count * sizeof(int64_t));
    rt_collection_release(HANDED_LIST, work);
    rt_take_back(copy);
    free(work);
    return word;
}

/* The next item of a for. The list may have changed since the last one, so everything is checked again. */
static void cant_go_through(Runtime *rt, void *caller, int64_t word, bool started) {
    char number[24];
    const char *what = describe_word(word, number, sizeof(number));
    if (started) rt_error(rt, caller, "for: the list was freed while for went through it");
    else if (rt_is_text(word)) rt_error(rt, caller, "for goes through a list or a map, and this is %s (string_split(x, \"\") is a list of its letters)", what);
    else rt_error(rt, caller, "for goes through a list or a map, and this is %s (for x in range(5) counts from 0 to 4)", what);
}

/* The next pair that wasn't removed, from *place on; NULL past the end. "place" is the address of a variable in the machine code of the
 * loop, and those are all words: so it's an int64_t *, although it's a place, which would be a size_t anywhere else. */
static const Pair *next_pair(const Map *map, int64_t *place) {
    while ((size_t)*place < map->pair_count && !map->pairs[*place].used) ++*place;
    return (size_t)*place < map->pair_count ? &map->pairs[*place] : NULL;
}

/* "for x in list" calls this before every turn. It gives the address of the next item, or 0 at the end (not the item: that can be 0 itself).
 * "place" is where the loop is, and this moves it on. The length is looked at each time, so the list may change during the loop. */
int64_t rt_for_item(Runtime *rt, int64_t word, int64_t *place) {
    HandedKind kind = rt_kind_of(word);
    if (kind == HANDED_LIST) {
        const List *list = (const List *)(uintptr_t)word;
        return (size_t)*place < list->count ? (int64_t)(uintptr_t)&list->items[*place] : 0;
    }
    if (kind == HANDED_MAP) {
        const Pair *pair = next_pair((const Map *)(uintptr_t)word, place);
        return pair ? (int64_t)(uintptr_t)&pair->key : 0;
    }
    cant_go_through(rt, CALLER, word, *place > 0);
    return 0;
}

/* "for key, value in map" (or place, item in a list): the next pair goes into two of the function's variables. 0 at the end. */
int64_t rt_for_pair(Runtime *rt, int64_t word, int64_t *slots) {
    HandedKind kind = rt_kind_of(word);
    if (kind == HANDED_LIST) {
        const List *list = (const List *)(uintptr_t)word;
        if ((size_t)slots[0] >= list->count) return 0;
        slots[1] = slots[0];
        slots[2] = list->items[slots[0]];
        return 1;
    }
    if (kind == HANDED_MAP) {
        const Pair *pair = next_pair((const Map *)(uintptr_t)word, &slots[0]);
        if (!pair) return 0;
        slots[1] = pair->key;
        slots[2] = pair->value;
        return 1;
    }
    cant_go_through(rt, CALLER, word, slots[0] > 0);
    return 0;
}

#define RANGE_MOST 100000000   /* 800 MB: more is surely a mistake, and could fill the computer's memory */

/* How many numbers a range has. The distance between two numbers can be bigger than the biggest signed number, so it's worked out without a
 * sign. 0 - (uint64_t)step is the step without its minus: for the smallest number, which has no positive twin, -step would be
 * undefined. */
static int64_t range_count(Runtime *rt, void *caller, int64_t min, int64_t max, int64_t step) {
    if (step == 0) { rt_error(rt, caller, "range: a step of 0 never gets anywhere"); return 0; }
    uint64_t distance = step > 0 ? (max > min ? (uint64_t)max - (uint64_t)min : 0) : (min > max ? (uint64_t)min - (uint64_t)max : 0);
    uint64_t size = step > 0 ? (uint64_t)step : 0 - (uint64_t)step;
    return (int64_t)(distance / size + (distance % size != 0));   /* as an unsigned number */
}
int64_t rt_range_count(Runtime *rt, int64_t min, int64_t max, int64_t step) { return range_count(rt, CALLER, min, max, step); }

/* The numbers from min up to, but not with, max. A for with range(...) in it never comes here: it counts by itself. */
static int64_t range_list(Runtime *rt, void *caller, int64_t min, int64_t max, int64_t step) {
    uint64_t count = (uint64_t)range_count(rt, caller, min, max, step);
    if (count > RANGE_MOST) {
        rt_error(rt, caller, "range: a list of %llu numbers is too long (for x in range(...) can count that far, because it makes no list)",
                 (unsigned long long)count);
        return 0;
    }
    int64_t word = rt_list_new();
    if (count == 0) return word;
    List *list = (List *)(uintptr_t)word;
    list->items = grow(NULL, count * sizeof(int64_t));
    list->count = list->capacity = count;
    for (uint64_t i = 0; i < count; i++) list->items[i] = (int64_t)((uint64_t)min + i * (uint64_t)step);
    return word;
}
int64_t rt_builtin_range(Runtime *rt, int64_t min, int64_t max) { return range_list(rt, CALLER, min, max, 1); }
int64_t rt_builtin_range_to(Runtime *rt, int64_t max) { return range_list(rt, CALLER, 0, max, 1); }
int64_t rt_builtin_range_step(Runtime *rt, int64_t min, int64_t max, int64_t step) { return range_list(rt, CALLER, min, max, step); }

/* ---------- Text that grows ---------- */

/* "bytes" says that a binary went into it. It has to be written down, because the bytes don't tell: not every binary has a 0 in it. */
typedef struct { char *text; size_t length, capacity; bool bytes; } Text;

/* Adds bytes to a text that's being put together. There's always a 0 behind it, so it's a proper C text at every moment. */
static void text_add(Text *text, const char *part, size_t length) {
    if (text->length + length + 1 > text->capacity) {
        text->capacity = (text->length + length + 1) * 2;
        text->text = grow(text->text, text->capacity);
    }
    memcpy(text->text + text->length, part, length);
    text->length += length;
    text->text[text->length] = '\0';
}

/* Hands the finished text to the program. If a binary went into it, it's one too: then the length is written down, because a 0 can be inside. */
static int64_t text_done(Text *text) {
    text_add(text, "", 0);
    return rt_hand_out(text->text, text->bytes ? HANDED_BYTES : HANDED_TEXT, text->bytes ? text->length : 0);
}

/* Is it a binary? A text ends at its first 0; a binary knows its length. */
static bool is_bytes(const char *text) { return rt_kind_of((int64_t)(uintptr_t)text) == HANDED_BYTES; }

/* list_join(list, ", "): one text of all the items, with the second text between them. */
int64_t rt_builtin_list_join(Runtime *rt, int64_t word, const char *separator) {
    List *list = need_list(rt, CALLER, "list_join", word);
    if (!list) return 0;
    if (!separator) separator = "";
    Text text = { .bytes = is_bytes(separator) };
    for (size_t i = 0; i < list->count; i++) {
        if (i > 0) text_add(&text, separator, rt_text_length(separator));
        int64_t item = list->items[i];
        char number[24];
        const char *part = number;
        if (rt_is_text(item)) { part = (const char *)(uintptr_t)item; if (is_bytes(part)) text.bytes = true; }
        else snprintf(number, sizeof(number), "%lld", (long long)item);
        text_add(&text, part, rt_text_length(part));
    }
    return text_done(&text);
}

/* "a #{x} b" is one new text. What's between its parts leaves nothing behind that the program would have to free. The answer is the
 * address of a Text, but as a word: machine code carries it from here to rt_text_add and rt_text_end, and knows no other type. */
int64_t rt_text_start(void) {
    Text *text = rt_take_memory(sizeof(Text));
    memset(text, 0, sizeof(*text));
    return (int64_t)(uintptr_t)text;
}

/* "a #{b} c" becomes: make a builder, add each part, finish it. This adds one part. A list can't go in, and the error says what to write
 * instead. */
void rt_text_add(Runtime *rt, int64_t builder, int64_t value) {
    Text *text = (Text *)(uintptr_t)builder;
    HandedKind kind = rt_kind_of(value);
    if (rt_is_text(value)) {
        const char *part = (const char *)(uintptr_t)value;
        if (kind == HANDED_BYTES) text->bytes = true;
        text_add(text, part, rt_text_length(part));
    } else if (kind == HANDED_LIST || kind == HANDED_MAP || kind == HANDED_FUNCTION) {
        free(text->text);
        free(text);
        rt_error(rt, CALLER, "#{...} puts a number or a text in, and this is %s", kind == HANDED_LIST ? "a list (list_join(x, \", \") makes a text of it)" :
                 kind == HANDED_MAP ? "a map (print_value shows it)" : "a function (f.(...) calls it)");
    } else {
        char number[24];
        text_add(text, number, (size_t)snprintf(number, sizeof(number), "%lld", (long long)value));
    }
}

/* Finishes such a text. */
int64_t rt_text_end(int64_t builder) {
    Text text = *(Text *)(uintptr_t)builder;
    free((void *)(uintptr_t)builder);
    return text_done(&text);
}

/* ---------- Taking a binary apart ---------- */

/* What <<...>> = x looks for: one BytesPart for each item. PART_SKIP is 0, so a part that nobody fills in is one for _.
 *
 *   uint16_t format    the same as in Expr: the number of bits is at most 64 and has the lower 8 bits, the flags are in the upper 8
 *   parts[]            an array without a length at the end of a struct: its items are in the same piece of memory, right behind "count".
 *                      So there's one malloc and one free, and the machine code needs only one address */
typedef enum { PART_SKIP, PART_NAME, PART_NUMBER, PART_TEXT } PartKind;
typedef struct {
    PartKind    kind;
    uint16_t    format;
    size_t      size_slot;   /* BYTES_SIZED: where the number of bytes is */
    int64_t     number;      /* PART_NUMBER: what has to be there */
    const char *text;        /* PART_TEXT: this has to be there; PART_NAME: its name */
} BytesPart;
struct BytesPattern { size_t count; BytesPart parts[]; };

/* Gets <<a::16, rest::binary>> = x ready when the code is compiled: a flat list of parts, so that nothing has to be looked up in the tree when
 * it runs. */
const BytesPattern *rt_make_bytes_pattern(Runtime *rt, const Expr *pattern) {
    size_t count = pattern->as.bytes.items.count;
    BytesPattern *made = grow(NULL, sizeof(BytesPattern) + count * sizeof(BytesPart));
    made->count = count;
    for (size_t i = 0; i < count; i++) {
        const Expr *item = pattern->as.bytes.items.items[i], *size = pattern->as.bytes.sizes[i];
        BytesPart *part = &made->parts[i];
        *part = (BytesPart){ .format = pattern->as.bytes.formats[i], .size_slot = i };
        if (item->kind == EXPR_INT) { part->kind = PART_NUMBER; part->number = item->as.int_value; }
        else if (item->kind == EXPR_STRING) { part->kind = PART_TEXT; part->text = (const char *)(uintptr_t)rt_intern_string(rt, item->as.string_value); }
        else if (strcmp(item->as.var.name, "_") != 0) { part->kind = PART_NAME; part->text = (const char *)(uintptr_t)rt_intern_string(rt, item->as.var.name); }
        int earlier = size && size->kind == EXPR_VAR ? bytes_name_index(pattern, i, size->as.var.name) : -1;
        if (earlier >= 0) part->size_slot = (size_t)earlier;
    }
    if (rt->image) image_add_pattern(rt, pattern);
    rt->patterns = grow(rt->patterns, (rt->pattern_count + 1) * sizeof(BytesPattern *));
    rt->patterns[rt->pattern_count++] = made;
    return made;
}

/* A number of "bits" bits that starts at bit "at"
 *
 * It's put together as a uint64_t, and only the finished one gets a sign. Each byte becomes a uint64_t before it's shifted: C makes an
 * int of a byte by itself, and that has 32 bits, too few for << 56. */
static int64_t read_bits(const unsigned char *bytes, size_t at, uint16_t format) {
    int bits = format & BYTES_BITS;
    uint64_t value = 0;
    if (at % 8 == 0 && bits % 8 == 0) {
        for (int i = 0; i < bits / 8; i++) {
            if (format & BYTES_LITTLE) value |= (uint64_t)bytes[at / 8 + (size_t)i] << (i * 8);
            else value = value << 8 | bytes[at / 8 + (size_t)i];
        }
    } else {
        for (int i = 0; i < bits; i++) {   /* the same order as in <<x::12>> */
            int to = format & BYTES_LITTLE ? (i / 8) * 8 + 7 - i % 8 : bits - 1 - i;
            size_t from = at + (size_t)i;
            value |= (uint64_t)((bytes[from / 8] >> (7 - from % 8)) & 1) << to;
        }
    }
    if ((format & BYTES_FLOAT) && bits == 32) {
        uint32_t half = (uint32_t)value;
        float number;
        memcpy(&number, &half, sizeof(number));   /* the same bits, as a float. (float)half would turn the number 1 into 1.0 */
        return word_of(number);
    }
    if ((format & BYTES_SIGNED) && bits < 64 && (value >> (bits - 1) & 1)) value |= ~0ull << bits;
    return (int64_t)value;
}

/* What to do when a binary doesn't fit. In "case" that's no error (0: try the next one), but in <<...>> = x it is ("must"). The pragmas are
 * there because the format isn't written in the call itself, which gcc warns about. */
static int64_t no_match(Runtime *rt, void *caller, int64_t must, const char *format, long long a, long long b) {
    if (!must) return 0;
    char why[200];
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
    snprintf(why, sizeof(why), format, a, b);
#pragma GCC diagnostic pop
    rt_error(rt, caller, "<<...>> = x doesn't fit: %s", why);
    return 0;
}

typedef struct { size_t start, length; } Stretch;   /* a part of a binary, in bytes */

/* First everything is compared, and only then the parts get their memory: a pattern that doesn't fit leaves nothing behind.
 *
 *   int64_t *slots      places in the stack frame of the edit code: this writes the values into them. A size like the n in
 *                       binary-size(n) comes in the same way
 *   int64_t must        yes or no, but machine code gives it, and that puts a whole word in the register
 *   found               where the parts are. static: it stays for the next pattern and only grows, so an error can jump out and nothing has
 *                       to be freed. On the stack a very long pattern wouldn't fit */
int64_t rt_bytes_match(Runtime *rt, const BytesPattern *pattern, int64_t *slots, int64_t value, int64_t must) {
    if (!rt_is_text(value)) {
        char number[24];
        if (must) rt_error(rt, CALLER, "<<...>> = x takes a text or a binary apart, and this is %s (bytes_at(address, length) makes a binary from memory)",
                           describe_word(value, number, sizeof(number)));
        return 0;
    }
    const char *source = (const char *)(uintptr_t)value;
    const unsigned char *bytes = (const unsigned char *)source;
    size_t total = rt_text_length(source) * 8, at = 0;
    static Stretch *found = NULL;
    static size_t room = 0;
    if (pattern->count > room) {
        free(found);
        found = rt_take_memory(pattern->count * sizeof(*found));
        room = pattern->count;
    }
    for (size_t i = 0; i < pattern->count; i++) {
        const BytesPart *part = &pattern->parts[i];
        size_t left = total - at;
        if (part->format & BYTES_BINARY) {
            size_t length = left / 8;
            if (part->kind == PART_TEXT) {
                length = strlen(part->text);
                if (length > left / 8 || memcmp(bytes + at / 8, part->text, length) != 0) return no_match(rt, CALLER, must, "at byte %lld there isn't the text that has to be there", (long long)(at / 8), 0);
            } else if (part->format & BYTES_SIZED) {
                int64_t size = slots[part->size_slot];
                if (size < 0 || (uint64_t)size > left / 8) return no_match(rt, CALLER, must, "it wants %lld bytes, and there are %lld left", (long long)size, (long long)(left / 8));
                length = (size_t)size;
            }
            found[i] = (Stretch){ .start = at / 8, .length = length };
            at += length * 8;
            continue;
        }
        size_t bits = part->format & BYTES_BITS;
        if (bits > left) return no_match(rt, CALLER, must, "it's too short, only %lld bytes", (long long)(total / 8), 0);
        int64_t number = read_bits(bytes, at, part->format);
        if (part->kind == PART_NUMBER) {
            uint64_t mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
            if (((uint64_t)number & mask) != ((uint64_t)part->number & mask)) return no_match(rt, CALLER, must, "there's a %lld where %lld has to be", (long long)number, (long long)part->number);
        } else if (part->kind == PART_NAME) slots[i] = number;
        at += bits;
    }
    if (at != total) {
        return no_match(rt, CALLER, must, total - at == 8 ? "1 byte is left over (rest::binary at the end takes it, or _::binary)" :
                        "%lld bytes are left over (rest::binary at the end takes them, or _::binary)", (long long)((total - at) / 8), 0);
    }
    for (size_t i = 0; i < pattern->count; i++) {
        if (pattern->parts[i].kind != PART_NAME || !(pattern->parts[i].format & BYTES_BINARY)) continue;
        size_t length = found[i].length;
        char *copy = rt_take_memory(length + 1);
        memcpy(copy, source + found[i].start, length);
        copy[length] = '\0';
        slots[i] = rt_hand_out_like(source, copy, length);
    }
    return 1;
}

/* ---------- [a, b] = x, [first | rest] ---------- */

/* "tree" isn't const, because the pattern owns this copy and frees it. The names are const char *: they're interned texts, which live as
 * long as edit runs, so nobody here frees them. names[] is right behind the struct, like parts[] in BytesPattern. */
struct ListPattern { Expr *tree; size_t count; struct { const char *name; bool is_rest; } names[]; };

/* What add_pattern_name needs. pattern_visit_names passes it on as void *context, and doesn't have to know what's in it. */
typedef struct { Runtime *rt; ListPattern *made; size_t capacity; } NamesOfPattern;

/* The number of a name in a pattern. If it isn't there: the count. */
static size_t name_index(const ListPattern *pattern, const char *name) {
    size_t i = 0;
    while (i < pattern->count && strcmp(pattern->names[i].name, name) != 0) i++;
    return i;
}

/* Notes a name of the pattern, once. */
static void add_pattern_name(void *context, const char *name, bool is_rest) {
    NamesOfPattern *to = context;
    if (name_index(to->made, name) < to->made->count) return;   /* [x, x]: the same thing twice */
    if (to->made->count == to->capacity) {
        to->capacity *= 2;
        to->made = grow(to->made, sizeof(ListPattern) + to->capacity * sizeof(to->made->names[0]));
    }
    to->made->names[to->made->count].name = (const char *)(uintptr_t)rt_intern_string(to->rt, name);
    to->made->names[to->made->count++].is_rest = is_rest;
}

/* Gets [a, b] = x or [first | rest] = x ready when the code is compiled. The tree is copied, because the function that it's in can be freed
 * later while old code still runs. The names get numbers: those are their places in "slots" below. */
const ListPattern *rt_make_list_pattern(Runtime *rt, const Expr *pattern) {
    NamesOfPattern names = { .rt = rt, .capacity = 8 };
    names.made = grow(NULL, sizeof(ListPattern) + names.capacity * sizeof(names.made->names[0]));
    names.made->count = 0;
    names.made->tree = expr_clone(pattern);
    pattern_visit_names(pattern, add_pattern_name, &names);
    if (rt->image) image_add_pattern(rt, pattern);
    rt->list_patterns = grow(rt->list_patterns, (rt->list_pattern_count + 1) * sizeof(ListPattern *));
    rt->list_patterns[rt->list_pattern_count++] = names.made;
    return names.made;
}

/* Frees all patterns when edit ends. */
void rt_free_list_patterns(Runtime *rt) {
    for (size_t i = 0; i < rt->list_pattern_count; i++) { expr_free(rt->list_patterns[i]->tree); free(rt->list_patterns[i]); }
    free(rt->list_patterns);
}

size_t rt_list_pattern_count(const ListPattern *pattern) { return pattern->count; }
const char *rt_list_pattern_name(const ListPattern *pattern, size_t index, bool *is_rest) {
    *is_rest = pattern->names[index].is_rest;
    return pattern->names[index].name;
}

/* Does a value fit a text in a pattern, as in def f("yes")? */
int64_t rt_text_fits(int64_t value, int64_t text) {
    if (value == text) return 1;
    HandedKind kind = rt_kind_of(value);
    if (rt_is_text(value)) return same_value(value, text);
    /* a word edit knows nothing about can be the address of a text, from a C library for example. A small number or a decimal can't. */
    if (kind != HANDED_NONE && kind != HANDED_MEMORY) return 0;
    if ((uint64_t)value < 65536 || !rt_could_be_address(value)) return 0;
    return rt_builtin_string_equal((const char *)(uintptr_t)value, (const char *)(uintptr_t)text);
}

/* What stays the same while match_item calls itself, as one struct: then it's one argument instead of five.
 *
 *   int64_t *slots    the variables that get the values: one for each name
 *   bool *known       which of them have theirs already. A value alone can't tell, because every word can be one */
typedef struct { const ListPattern *pattern; int64_t *slots; bool *known; char *why; size_t why_size; } ListMatch;

/* "why" says what doesn't fit; NULL when nobody asks. A size_t can't be -1, so SIZE_MAX, the biggest one, is the "position" of what isn't
 * in a list: the whole value. */
static bool match_item(ListMatch *match, const Expr *part, int64_t value, size_t position) {
    char number[24];
    switch (part->kind) {
        case EXPR_VAR: {
            if (strcmp(part->as.var.name, "_") == 0) return true;
            size_t index = name_index(match->pattern, part->as.var.name);
            if (match->known[index] && !same_value(match->slots[index], value)) {
                if (match->why) snprintf(match->why, match->why_size, "%s is there twice, for two different things", part->as.var.name);
                return false;
            }
            match->known[index] = true;
            match->slots[index] = value;
            return true;
        }
        case EXPR_INT: case EXPR_FLOAT:
            if (value == part->as.int_value) return true;
            break;
        case EXPR_STRING: case EXPR_ATOM: {
            const char *text = (const char *)(uintptr_t)value;
            if (rt_is_text(value) && rt_text_length(text) == strlen(part->as.string_value) && memcmp(text, part->as.string_value, strlen(part->as.string_value)) == 0) return true;
            break;
        }
        case EXPR_LIST: {
            if (rt_kind_of(value) != HANDED_LIST) {
                if (match->why) snprintf(match->why, match->why_size, "%s isn't a list, but %s", position == SIZE_MAX ? "this" : "an item", describe_word(value, number, sizeof(number)));
                return false;
            }
            const List *list = (const List *)(uintptr_t)value;
            const ExprList *parts = &part->as.collection.items;
            bool rest = parts->count > 0 && parts->items[parts->count - 1]->kind == EXPR_BINARY;
            if (list->count < parts->count || (!rest && list->count > parts->count)) {
                if (match->why) snprintf(match->why, match->why_size, "the list has %zu item%s, and the pattern takes %zu%s", list->count, list->count == 1 ? "" : "s", parts->count, rest ? " or more" : "");
                return false;
            }
            for (size_t i = 0; i < parts->count; i++) {
                const Expr *item = parts->items[i];
                if (!match_item(match, item->kind == EXPR_BINARY ? item->as.binary.left : item, list->items[i], i)) return false;
            }
            return true;
        }
        default: break;
    }
    if (match->why) {
        char *wanted = expr_to_text(part);
        snprintf(match->why, match->why_size, "item %zu is %s, and the pattern has %.60s there", position,
                 rt_is_text(value) ? "another text" : describe_word(value, number, sizeof(number)), wanted);
        free(wanted);
    }
    return false;
}

/* Tries a list pattern. Each name's value goes into its slot. 1 if it fits; if not, 0, or an error when it "must" fit. */
int64_t rt_list_match(Runtime *rt, const ListPattern *pattern, int64_t *slots, int64_t value, int64_t must) {
    char why[200];
    bool known[pattern->count + 1];
    memset(known, 0, sizeof(known));
    ListMatch match = { .pattern = pattern, .slots = slots, .known = known, .why = must ? why : NULL, .why_size = sizeof(why) };
    if (match_item(&match, pattern->tree, value, SIZE_MAX)) return 1;
    if (must) {
        char *shown = expr_to_text(pattern->tree);
        char text[80];
        snprintf(text, sizeof(text), "%.70s%s", shown, strlen(shown) > 70 ? "..." : "");
        free(shown);
        rt_error(rt, CALLER, "%s = x doesn't fit: %s", text, why);
    }
    return 0;
}

/* A new list with some of the items of another one. */
static int64_t list_part(const List *from, size_t start, size_t count) {
    int64_t word = rt_list_new();
    List *list = (List *)(uintptr_t)word;
    if (count == 0) return word;
    list->items = grow(NULL, count * sizeof(int64_t));
    memcpy(list->items, from->items + start, count * sizeof(int64_t));
    list->count = list->capacity = count;
    return word;
}

/* [first | rest]: makes the lists for "rest". This comes after the matching, so no list is made for a pattern that didn't fit. */
static void make_rests(const ListPattern *pattern, int64_t *slots, const Expr *part, int64_t value) {
    if (part->kind != EXPR_LIST) return;
    const List *list = (const List *)(uintptr_t)value;
    for (size_t i = 0; i < part->as.collection.items.count; i++) {
        const Expr *item = part->as.collection.items.items[i];
        make_rests(pattern, slots, item->kind == EXPR_BINARY ? item->as.binary.left : item, list->items[i]);
        if (item->kind != EXPR_BINARY || strcmp(item->as.binary.right->as.var.name, "_") == 0) continue;
        slots[name_index(pattern, item->as.binary.right->as.var.name)] = list_part(list, i + 1, list->count - i - 1);
    }
}

/* The same limits as string_slice: what isn't there is left out */
int64_t rt_builtin_list_slice(Runtime *rt, int64_t word, int64_t start, int64_t length) {
    const List *list = need_list(rt, CALLER, "list_slice", word);
    if (!list) return 0;
    if (start < 0) start = 0;
    size_t first = (uint64_t)start < list->count ? (size_t)start : list->count, left = list->count - first;
    return list_part(list, first, length <= 0 ? 0 : (uint64_t)length < left ? (size_t)length : left);
}

/* list_concat(a, b): a new list; a and b stay as they are. */
int64_t rt_builtin_list_concat(Runtime *rt, int64_t left, int64_t right) {
    const List *first = need_list(rt, CALLER, "list_concat", left), *second = first ? need_list(rt, CALLER, "list_concat", right) : NULL;
    if (!second) return 0;
    int64_t word = list_part(first, 0, first->count);
    for (size_t i = 0; i < second->count; i++) list_push((List *)(uintptr_t)word, second->items[i]);
    return word;
}

/* The generated code calls this after rt_list_match said yes. */
int64_t rt_list_rests(Runtime *rt, const ListPattern *pattern, int64_t *slots, int64_t value) {
    (void)rt;
    make_rests(pattern, slots, pattern->tree, value);
    return 0;
}

/* A clause can fit and its guard ("when") still say no. Then the rests that were made for it are freed again. */
int64_t rt_list_drop_rests(Runtime *rt, const ListPattern *pattern, const int64_t *slots) {
    for (size_t i = 0; i < pattern->count; i++) if (pattern->names[i].is_rest) rt_builtin_free(rt, slots[i]);
    return 0;
}

/* A new binary with the bytes that are in memory there */
int64_t rt_builtin_bytes_at(Runtime *rt, int64_t address, int64_t length) {
    if (address == 0 || length < 0) {
        rt_error(rt, CALLER, address ? "bytes_at: the length can't be %lld" : "bytes_at: there's no memory at address %lld", (long long)(address ? length : address));
        return 0;
    }
    char *copy = rt_take_memory((size_t)length + 1);
    memcpy(copy, (const void *)(uintptr_t)address, (size_t)length);
    copy[length] = '\0';
    return rt_hand_out(copy, HANDED_BYTES, (size_t)length);
}

/* ---------- Maps ---------- */

/* Makes an empty map and hands it to the program, as rt_list_new does with a list. */
int64_t rt_map_new(void) {
    Map *map = rt_take_memory(sizeof(Map));
    memset(map, 0, sizeof(*map));
    return rt_hand_out(map, HANDED_MAP, 0);
}

/* need_list, for maps. */
static Map *need_map(Runtime *rt, void *caller, const char *who, int64_t word) {
    if (rt_kind_of(word) == HANDED_MAP) return (Map *)(uintptr_t)word;
    char number[24];
    rt_error(rt, caller, "%s: this isn't a map, but %s", who, describe_word(word, number, sizeof(number)));
    return NULL;
}

/* The place in index[] for this key: that of its pair, or an empty one. How many places there are is a power of two, so
 * "& (index_capacity - 1)" keeps the lowest bits of the hash. For a number without a sign that's the same as %, and much quicker. */
static size_t map_place(const Map *map, int64_t key, uint64_t hash) {
    size_t place = (size_t)hash & (map->index_capacity - 1);
    while (map->index[place] >= 0) {
        const Pair *pair = &map->pairs[map->index[place]];
        if (pair->used && pair->hash == hash && same_value(pair->key, key)) break;
        place = (place + 1) & (map->index_capacity - 1);
    }
    return place;
}

/* Finds the pair with this key, or NULL. "index" says where in "pairs" it is; the hash says where in "index" to look. */
static Pair *map_find(const Map *map, int64_t key) {
    if (map->count == 0) return NULL;
    int32_t at = map->index[map_place(map, key, hash_value(key))];
    return at >= 0 ? &map->pairs[at] : NULL;
}

/* Leaves out the removed pairs, and makes the index new, at most half full. */
static void map_rebuild(Map *map) {
    size_t kept = 0;
    for (size_t i = 0; i < map->pair_count; i++) if (map->pairs[i].used) map->pairs[kept++] = map->pairs[i];
    map->pair_count = kept;
    size_t capacity = 16;
    while (capacity < (kept + 1) * 4) capacity *= 2;
    map->index = grow(map->index, capacity * sizeof(int32_t));
    map->index_capacity = capacity;
    memset(map->index, 0xff, capacity * sizeof(int32_t));   /* memset only knows bytes, but four times ff is -1 as an int32_t */
    for (size_t i = 0; i < kept; i++) {
        size_t place = (size_t)map->pairs[i].hash & (capacity - 1);
        while (map->index[place] >= 0) place = (place + 1) & (capacity - 1);
        map->index[place] = (int32_t)i;
    }
}

/* A map has its own copies of the texts that are its keys. This frees one, unless it's a text written in the program. */
static void free_key(int64_t key) {
    if (!rt_is_text(key) || rt_kind_of(key) == HANDED_LITERAL) return;
    rt_take_back(key);
    free((void *)(uintptr_t)key);
}

/* map_set(map, key, value). A known key just gets the new value. For a new one the index must stay at most half full, or searching gets slow;
 * map_rebuild makes it bigger. */
int64_t rt_builtin_map_set(Runtime *rt, int64_t word, int64_t key, int64_t value) {
    Map *map = need_map(rt, CALLER, "map_set", word);
    if (!map) return 0;
    Pair *pair = map_find(map, key);
    if (pair) { pair->value = value; return word; }
    if ((map->pair_count + 1) * 2 > map->index_capacity) map_rebuild(map);
    if (map->pair_count >= INT32_MAX) { rt_error(rt, CALLER, "map_set: a map can't have more than %d keys", INT32_MAX); return 0; }   /* the index holds int32_t */
    if (map->pair_count == map->pair_capacity) {
        map->pair_capacity = map->pair_capacity ? map->pair_capacity * 2 : 8;
        map->pairs = grow(map->pairs, map->pair_capacity * sizeof(Pair));
    }
    uint64_t hash = hash_value(key);
    if (rt_is_text(key) && rt_kind_of(key) != HANDED_LITERAL) {   /* a copy, so the program can free its own */
        const char *text = (const char *)(uintptr_t)key;
        size_t length = rt_text_length(text);
        char *copy = rt_take_memory(length + 1);
        memcpy(copy, text, length);
        copy[length] = '\0';
        key = rt_hand_out_key(copy, is_bytes(text) ? HANDED_BYTES : HANDED_TEXT, is_bytes(text) ? length : 0);
    }
    map->index[map_place(map, key, hash)] = (int32_t)map->pair_count;
    map->pairs[map->pair_count++] = (Pair){ .key = key, .value = value, .hash = hash, .used = true };
    map->count++;
    return word;
}

/* map_get(map, key), and also map["key"]: 0 if there's no such key. map_has tells that apart from a value that is 0. */
int64_t rt_builtin_map_get(Runtime *rt, int64_t word, int64_t key) {
    Map *map = need_map(rt, CALLER, "map_get", word);
    const Pair *pair = map ? map_find(map, key) : NULL;
    return pair ? pair->value : 0;
}

/* map_has(map, key). */
int64_t rt_builtin_map_has(Runtime *rt, int64_t word, int64_t key) {
    Map *map = need_map(rt, CALLER, "map_has", word);
    return map && map_find(map, key) ? 1 : 0;
}

/* map_remove(map, key): gives the value that was there. The pair is only marked as unused, so that the order of the others stays. */
int64_t rt_builtin_map_remove(Runtime *rt, int64_t word, int64_t key) {
    Map *map = need_map(rt, CALLER, "map_remove", word);
    Pair *pair = map ? map_find(map, key) : NULL;
    if (!pair) return 0;
    int64_t value = pair->value;
    free_key(pair->key);
    *pair = (Pair){ 0 };
    map->count--;
    return value;
}

/* map_length(map). */
int64_t rt_builtin_map_length(Runtime *rt, int64_t word) {
    Map *map = need_map(rt, CALLER, "map_length", word);
    return map ? (int64_t)map->count : 0;
}

/* The keys, as a new list. Its texts are copies, so they stay when the map goes. */
int64_t rt_builtin_map_keys(Runtime *rt, int64_t word) {
    Map *map = need_map(rt, CALLER, "map_keys", word);
    int64_t keys = rt_list_new();
    for (size_t i = 0; map && i < map->pair_count; i++) {
        if (!map->pairs[i].used) continue;
        int64_t key = map->pairs[i].key;
        if (rt_is_text(key) && rt_kind_of(key) != HANDED_LITERAL) {
            const char *text = (const char *)(uintptr_t)key;
            Text copy = { .bytes = is_bytes(text) };
            text_add(&copy, text, rt_text_length(text));
            key = text_done(&copy);
        }
        list_push((List *)(uintptr_t)keys, key);
    }
    return keys;
}

/* ---------- Both ---------- */

/* Frees what a list or map has inside. The values in it stay: only free_all frees those too. void *, because it can be a List or a Map;
 * other files know neither of these types, and "kind" says which one it is. */
void rt_collection_release(HandedKind kind, void *collection) {
    if (kind == HANDED_LIST) { free(((List *)collection)->items); return; }
    Map *map = collection;
    for (size_t i = 0; i < map->pair_count; i++) if (map->pairs[i].used) free_key(map->pairs[i].key);
    free(map->pairs);
    free(map->index);
}

/* How many things are in a list or map. */
size_t rt_collection_count(int64_t word) {
    return rt_kind_of(word) == HANDED_MAP ? ((Map *)(uintptr_t)word)->count : ((List *)(uintptr_t)word)->count;
}

/* Calls "visit" for everything in a list or map. For a list, the key is the place. */
void rt_visit_collection(int64_t word, void (*visit)(void *context, int64_t key, int64_t value), void *context) {
    if (rt_kind_of(word) == HANDED_LIST) {
        const List *list = (List *)(uintptr_t)word;
        for (size_t i = 0; i < list->count; i++) visit(context, (int64_t)i, list->items[i]);
    } else {
        const Map *map = (Map *)(uintptr_t)word;
        for (size_t i = 0; i < map->pair_count; i++) if (map->pairs[i].used) visit(context, map->pairs[i].key, map->pairs[i].value);
    }
}

/* The values, as a new list. They are the map's own ones, no copies. */
int64_t rt_builtin_map_values(Runtime *rt, int64_t word) {
    const Map *map = need_map(rt, CALLER, "map_values", word);
    int64_t values = rt_list_new();
    for (size_t i = 0; map && i < map->pair_count; i++) if (map->pairs[i].used) list_push((List *)(uintptr_t)values, map->pairs[i].value);
    return values;
}

/* Lists with the same items in the same order, maps with the same keys and values. What still has to be compared waits
 * in a list, so it doesn't matter how deep they are; and no pair of them is compared twice, so one that's inside itself is fine too. */
static bool same_contents(int64_t left, int64_t right) {
    List work = { 0 }, seen = { 0 };
    list_push(&work, left);
    list_push(&work, right);
    bool same = true;
    while (same && work.count > 0) {
        int64_t b = work.items[--work.count], a = work.items[--work.count];
        if (same_value(a, b)) continue;
        HandedKind kind = rt_kind_of(a);
        if (kind != rt_kind_of(b) || (kind != HANDED_LIST && kind != HANDED_MAP)) { same = false; break; }
        bool known = false;
        for (size_t i = 0; i + 1 < seen.count && !known; i += 2) known = seen.items[i] == a && seen.items[i + 1] == b;
        if (known) continue;
        if (seen.count < 2048) { list_push(&seen, a); list_push(&seen, b); }
        if (rt_collection_count(a) != rt_collection_count(b)) { same = false; break; }
        if (kind == HANDED_LIST) {
            const List *x = (const List *)(uintptr_t)a, *y = (const List *)(uintptr_t)b;
            for (size_t i = 0; i < x->count; i++) { list_push(&work, x->items[i]); list_push(&work, y->items[i]); }
        } else {
            const Map *x = (const Map *)(uintptr_t)a, *y = (const Map *)(uintptr_t)b;
            for (size_t i = 0; i < x->pair_count && same; i++) {
                if (!x->pairs[i].used) continue;
                const Pair *other = map_find(y, x->pairs[i].key);
                if (!other) { same = false; break; }
                list_push(&work, x->pairs[i].value);
                list_push(&work, other->value);
            }
        }
    }
    free(work.items);
    free(seen.items);
    return same;
}

/* list_equal(a, b): do they hold the same, also in lists inside them? (== only asks whether they're the same list.) */
int64_t rt_builtin_list_equal(Runtime *rt, int64_t left, int64_t right) {
    return need_list(rt, CALLER, "list_equal", left) && need_list(rt, CALLER, "list_equal", right) && same_contents(left, right);
}

/* map_equal(a, b): the same for maps. The order doesn't matter. */
int64_t rt_builtin_map_equal(Runtime *rt, int64_t left, int64_t right) {
    return need_map(rt, CALLER, "map_equal", left) && need_map(rt, CALLER, "map_equal", right) && same_contents(left, right);
}

/* free_all(x): x, and if it's a list or map, everything in it. The work list keeps this flat, however deep x is;
 * what's in there twice, or not from edit, is left alone. */
int64_t rt_builtin_free_all(Runtime *rt, int64_t word) {
    List work = { 0 };
    list_push(&work, word);
    while (work.count > 0) {
        int64_t next = work.items[--work.count];
        HandedKind kind = rt_kind_of(next);
        if (kind == HANDED_NONE || kind == HANDED_LITERAL) continue;
        void *memory = (void *)(uintptr_t)next;
        if (kind == HANDED_LIST) {
            const List *list = memory;
            for (size_t i = 0; i < list->count; i++) list_push(&work, list->items[i]);
        } else if (kind == HANDED_MAP) {
            const Map *map = memory;
            for (size_t i = 0; i < map->pair_count; i++) if (map->pairs[i].used) list_push(&work, map->pairs[i].value);
        }
        if (kind == HANDED_LIST || kind == HANDED_MAP) rt_collection_release(kind, memory);
        if (kind == HANDED_FUNCTION) {
            if (rt_func_release(rt, rt_func_value(next))) rt_take_back(next);
            continue;
        }
        rt_take_back(next);
        free(memory);
    }
    free(work.items);
    return 0;
}

/* print_value(x): works out what x is and prints it that way. */
int64_t rt_builtin_print_value(int64_t value) {
    show_value(value, true);
    putchar('\n');
    fflush(stdout);
    rt_line_ended();
    return value;
}

/* ---------- Text ---------- */

/* Finds a text inside another. memmem also works for binaries with zeros in them; strstr would stop there. */
static const char *find_part(const char *text, size_t length, const char *part, size_t part_length) {
    return memmem(text, length, part, part_length);
}

/* string_find(text, part): how many bytes come before it, or -1. A NULL (a 0 in the program) counts as no text. */
int64_t rt_builtin_string_find(const char *text, const char *part) {
    if (!text || !part) return -1;
    const char *found = find_part(text, rt_text_length(text), part, rt_text_length(part));
    return found ? found - text : -1;   /* the distance between two addresses has a sign in C (ptrdiff_t), so -1 fits in too */
}

/* string_replace(text, old, new): a new text. It copies what's between the places found, and puts "new" at each of them. */
int64_t rt_builtin_string_replace(const char *text, const char *old, const char *replacement) {
    if (!text) text = "";
    if (!old) old = "";
    if (!replacement) replacement = "";
    size_t length = rt_text_length(text), old_length = rt_text_length(old), new_length = rt_text_length(replacement);
    Text made = { .bytes = is_bytes(text) || is_bytes(replacement) };
    const char *end = text + length;
    while (old_length > 0) {
        const char *found = find_part(text, (size_t)(end - text), old, old_length);
        if (!found) break;
        text_add(&made, text, (size_t)(found - text));
        text_add(&made, replacement, new_length);
        text = found + old_length;
    }
    text_add(&made, text, (size_t)(end - text));
    return text_done(&made);
}

/* Puts a part of a text into a list, as a text of its own. "like" says whether it becomes a binary. */
static void add_piece(int64_t list, const char *like, const char *part, size_t length) {
    Text piece = { .bytes = is_bytes(like) };
    text_add(&piece, part, length);
    list_push((List *)(uintptr_t)list, text_done(&piece));
}

/* The pieces between the separators, as a list of new texts. With "" it's every letter. */
int64_t rt_builtin_string_split(const char *text, const char *separator) {
    if (!text) text = "";
    if (!separator) separator = "";
    size_t length = rt_text_length(text), separator_length = rt_text_length(separator);
    const char *at = text, *end = text + length;
    int64_t list = rt_list_new();
    if (separator_length == 0) {
        while (at < end) {
            size_t size = 1;
            while (at + size < end && ((unsigned char)at[size] & 0xc0) == 0x80) size++;   /* a letter outside ASCII is 2 to 4 bytes */
            add_piece(list, text, at, size);
            at += size;
        }
        return list;
    }
    for (const char *found; (found = find_part(at, (size_t)(end - at), separator, separator_length)); at = found + separator_length) {
        add_piece(list, text, at, (size_t)(found - at));
    }
    add_piece(list, text, at, (size_t)(end - at));
    return list;
}

/* Large and small letters differ in one bit (0x20) in ASCII. It only changes a to z: letters with accents stay as they are. */
static int64_t change_letters(const char *text, char first, char last) {
    if (!text) text = "";
    size_t length = rt_text_length(text);
    char *made = rt_take_memory(length + 1);
    for (size_t i = 0; i < length; i++) made[i] = text[i] >= first && text[i] <= last ? (char)(text[i] ^ 0x20) : text[i];
    made[length] = '\0';
    return rt_hand_out_like(text, made, length);
}
int64_t rt_builtin_string_upper(const char *text) { return change_letters(text, 'a', 'z'); }
int64_t rt_builtin_string_lower(const char *text) { return change_letters(text, 'A', 'Z'); }

/* A new text from a piece of another. If that was a binary, so is this. */
static int64_t part_of(const char *like, const char *start, size_t length) {
    Text part = { .bytes = is_bytes(like) };
    text_add(&part, start, length);
    return text_done(&part);
}

/* Without the spaces, tabs and line ends at both ends. isspace takes an int from 0 to 255 (or EOF). A byte of an é as a char is negative
 * on x86-64, and isspace would look in front of its table: hence (unsigned char). */
int64_t rt_builtin_string_trim(const char *text) {
    if (!text) text = "";
    size_t start = 0, end = rt_text_length(text);
    while (start < end && isspace((unsigned char)text[start])) start++;
    while (end > start && isspace((unsigned char)text[end - 1])) end--;
    return part_of(text, text + start, end - start);
}

/* The letters in a text, not its bytes: "\u00e9" is 2 bytes and 1 letter. An int64_t and not a size_t, because pad subtracts it from a
 * width that can be smaller: that has to give -2, and not the biggest number there is. */
static int64_t letters(const char *text) {
    int64_t count = 0;
    for (size_t i = 0, length = rt_text_length(text); i < length; i++) if (((unsigned char)text[i] & 0xc0) != 0x80) count++;
    return count;
}

#define MOST_ADDED 1000000000   /* bytes: a number like this is a mistake, and the computer has to survive it */

/* Fills a text up until it's as wide as wanted: to the left or right of it. It counts letters, not bytes, so tables with ä or é stay straight. */
static int64_t pad(Runtime *rt, void *caller, const char *who, const char *text, int64_t width, const char *filler, bool left) {
    if (!text) text = "";
    if (!filler || rt_text_length(filler) == 0) { rt_error(rt, caller, "%s: the text to fill up with is empty", who); return 0; }
    if (width > MOST_ADDED) { rt_error(rt, caller, "%s: a width of %lld is too much", who, (long long)width); return 0; }
    if (width < 0) width = 0;   /* below 0 there's nothing to add either, and "width - letters" could go under the smallest number */
    Text made = { .bytes = is_bytes(text) };
    if (!left) text_add(&made, text, rt_text_length(text));
    size_t filler_length = rt_text_length(filler), at = 0;
    for (int64_t missing = width - letters(text); missing > 0; missing--) {   /* a letter of the filler each time */
        size_t size = 1;
        while (at + size < filler_length && ((unsigned char)filler[at + size] & 0xc0) == 0x80) size++;
        text_add(&made, filler + at, size);
        at = at + size < filler_length ? at + size : 0;
    }
    if (left) text_add(&made, text, rt_text_length(text));
    return text_done(&made);
}
int64_t rt_builtin_string_pad(Runtime *rt, const char *text, int64_t width) { return pad(rt, CALLER, "string_pad", text, width, " ", false); }
int64_t rt_builtin_string_pad_with(Runtime *rt, const char *text, int64_t width, const char *filler) { return pad(rt, CALLER, "string_pad", text, width, filler, false); }
int64_t rt_builtin_string_pad_left(Runtime *rt, const char *text, int64_t width) { return pad(rt, CALLER, "string_pad_left", text, width, " ", true); }
int64_t rt_builtin_string_pad_left_with(Runtime *rt, const char *text, int64_t width, const char *filler) { return pad(rt, CALLER, "string_pad_left", text, width, filler, true); }

/* string_repeat(text, times). The limit is checked by dividing, because multiplying two big numbers could go over the biggest one.
 * "length" becomes an int64_t for that: with a size_t in it, C compares without signs, and -1 times would be too many instead of none. */
int64_t rt_builtin_string_repeat(Runtime *rt, const char *text, int64_t times) {
    if (!text) text = "";
    size_t length = rt_text_length(text);
    if (length > 0 && times > MOST_ADDED / (int64_t)length) { rt_error(rt, CALLER, "string_repeat: %lld times is too much", (long long)times); return 0; }
    Text made = { .bytes = is_bytes(text) };
    for (int64_t i = 0; i < times && length > 0; i++) text_add(&made, text, length);
    return text_done(&made);
}

/* string_starts(text, part): the lengths first, so nothing past the end is read. */
int64_t rt_builtin_string_starts(const char *text, const char *part) {
    if (!text || !part) return 0;
    size_t length = rt_text_length(part);
    return length <= rt_text_length(text) && memcmp(text, part, length) == 0;
}

/* string_ends(text, part). */
int64_t rt_builtin_string_ends(const char *text, const char *part) {
    if (!text || !part) return 0;
    size_t length = rt_text_length(part), all = rt_text_length(text);
    return length <= all && memcmp(text + all - length, part, length) == 0;
}

/* ---------- Numbers ---------- */

/* absolute(x). The way through uint64_t is for the smallest number of all: it has no positive twin, and -x would be undefined in C. */
int64_t rt_builtin_absolute(int64_t number) { return number < 0 ? (int64_t)(0 - (uint64_t)number) : number; }
int64_t rt_builtin_minimum(int64_t a, int64_t b) { return b < a ? b : a; }
int64_t rt_builtin_maximum(int64_t a, int64_t b) { return b > a ? b : a; }

/* kind_of(x): what edit knows about this word. A word has no type of its own; edit looks whether it handed out something at this address. So a
 * decimal is a "number", and so is an address that came from C. */
int64_t rt_builtin_kind_of(Runtime *rt, int64_t value) {
    static const char *const NAMES[] = {
        [HANDED_NONE] = "number", [HANDED_MEMORY] = "memory", [HANDED_TEXT] = "text", [HANDED_LITERAL] = "text", [HANDED_BYTES] = "binary",
        [HANDED_LIST] = "list", [HANDED_MAP] = "map", [HANDED_FUNCTION] = "function",
    };
    return rt_intern_string(rt, NAMES[rt_kind_of(value)]);
}

/* ---------- assert ---------- */

/* One side of a failed comparison, for the message. */
static void assert_side(int64_t value, int64_t kind, char *buffer, size_t size) {
    if (kind == ASSERT_FLOATS) { float_to_text(float_of(value), buffer, size); return; }
    if (rt_is_text(value)) snprintf(buffer, size, "\"%.60s\"%s", (const char *)(uintptr_t)value, strlen((const char *)(uintptr_t)value) > 60 ? "..." : "");
    else describe_word(value, buffer, size);
    if (rt_kind_of(value) != HANDED_NONE && !rt_is_text(value)) { char number[24]; snprintf(buffer, size, "%s", describe_word(value, number, sizeof(number))); }
}

/* assert(a == b) failed: shows both sides. If they say the same but are two different texts or lists, == was the mistake, and the message says
 * so. */
int64_t rt_assert_failed(Runtime *rt, const char *condition, int64_t left, int64_t right, int64_t kind) {
    if (kind == ASSERT_PLAIN) { rt_error(rt, CALLER, "assert failed: %.200s", condition); return 0; }
    char first[80], second[80];
    assert_side(left, kind, first, sizeof(first));
    assert_side(right, kind, second, sizeof(second));
    const char *hint = "";
    if (kind == ASSERT_SAME && rt_is_text(left) && same_value(left, right)) hint = " (they say the same, but == compares where they are in memory: string_equal compares texts)";
    else if (kind == ASSERT_SAME && rt_kind_of(left) == rt_kind_of(right) && (rt_kind_of(left) == HANDED_LIST || rt_kind_of(left) == HANDED_MAP))
        hint = rt_kind_of(left) == HANDED_LIST ? " (== compares where they are in memory: list_equal compares lists)" : " (== compares where they are in memory: map_equal compares maps)";
    rt_error(rt, CALLER, "assert failed: %.120s; the left side is %s, the right side %s%s", condition, first, second, hint);
    return 0;
}

/* assert(condition), for a condition that isn't a comparison. */
int64_t rt_builtin_assert(Runtime *rt, int64_t condition) {
    if (!condition) rt_error(rt, CALLER, "assert failed");
    return condition;
}

/* assert(condition, "text"). */
int64_t rt_builtin_assert_message(Runtime *rt, int64_t condition, int64_t message) {
    if (condition) return condition;
    if (rt_is_text(message)) rt_error(rt, CALLER, "assert failed: %.300s", (const char *)(uintptr_t)message);
    else rt_error(rt, CALLER, "assert failed: %lld", (long long)message);
    return 0;
}

/* ---------- Dates ---------- */

/* utc: the time in London in winter, the same for everyone. Otherwise the time where this computer is.
 *
 * gmtime_r and localtime_r want the address of a time_t, C's type for seconds since 1970: hence "when". The _r ones write their answer
 * into "parts"; gmtime without it uses one place for the whole program, which the next call overwrites. */
static int64_t time_as(Runtime *rt, void *caller, const char *who, int64_t seconds, const char *format, bool utc) {
    time_t when = (time_t)seconds;
    struct tm parts;
    if (!format || !*format) return part_of("", "", 0);
    if (!(utc ? gmtime_r(&when, &parts) : localtime_r(&when, &parts))) { rt_error(rt, caller, "%s: %lld seconds is no date (time() gives them, time_milliseconds() a thousand times as many)", who, (long long)seconds); return 0; }
    for (size_t size = 64 + strlen(format) * 2; ; size *= 4) {
        char *made = rt_take_memory(size);
        size_t length = strftime(made, size, format, &parts);
        if (length > 0 || size > 100000) { made[length] = '\0'; return rt_hand_out(made, HANDED_TEXT, 0); }   /* 0 also for a format that gives nothing, like "%p" somewhere */
        free(made);
    }
}
int64_t rt_builtin_format_time(Runtime *rt, int64_t seconds) { return time_as(rt, CALLER, "format_time", seconds, "%Y-%m-%d %H:%M:%S", false); }
int64_t rt_builtin_format_time_as(Runtime *rt, int64_t seconds, const char *format) { return time_as(rt, CALLER, "format_time", seconds, format, false); }
int64_t rt_builtin_format_time_utc(Runtime *rt, int64_t seconds) { return time_as(rt, CALLER, "format_time_utc", seconds, "%Y-%m-%d %H:%M:%S", true); }
int64_t rt_builtin_format_time_utc_as(Runtime *rt, int64_t seconds, const char *format) { return time_as(rt, CALLER, "format_time_utc", seconds, format, true); }

/* The parts of a moment as a map. "weekday" is 1 for Monday to 7 for Sunday, as the international standard counts them; C has 0 for Sunday. */
static int64_t parts_of(Runtime *rt, void *caller, const char *who, int64_t seconds, bool utc) {
    time_t when = (time_t)seconds;
    struct tm parts;
    if (!(utc ? gmtime_r(&when, &parts) : localtime_r(&when, &parts))) { rt_error(rt, caller, "%s: %lld seconds is no date", who, (long long)seconds); return 0; }
    int64_t map = rt_map_new();
    rt_map_put(rt, map, "year", (int64_t)parts.tm_year + 1900);
    rt_map_put(rt, map, "month", parts.tm_mon + 1);
    rt_map_put(rt, map, "day", parts.tm_mday);
    rt_map_put(rt, map, "hour", parts.tm_hour);
    rt_map_put(rt, map, "minute", parts.tm_min);
    rt_map_put(rt, map, "second", parts.tm_sec);
    rt_map_put(rt, map, "weekday", parts.tm_wday ? parts.tm_wday : 7);
    rt_map_put(rt, map, "day_of_year", parts.tm_yday + 1);
    return map;
}
int64_t rt_builtin_time_parts(Runtime *rt, int64_t seconds) { return parts_of(rt, CALLER, "time_parts", seconds, false); }
int64_t rt_builtin_time_parts_utc(Runtime *rt, int64_t seconds) { return parts_of(rt, CALLER, "time_parts_utc", seconds, true); }

/* string_to_time("2026-12-27", "%Y-%m-%d"): the way back from format_time. The whole text has to fit. A day that no month has, like February 30,
 * is an error too: timegm would silently make March 2 of it, so the date is worked out in both directions and compared. */
static int64_t read_time(Runtime *rt, void *caller, const char *who, const char *text, const char *format, bool utc) {
    struct tm parts = { .tm_mday = 1, .tm_year = 70, .tm_isdst = -1 }, again;   /* what the format doesn't have: midnight, January 1, 1970. -1: C finds out about summer time */
    const char *rest = strptime(text, format, &parts);
    if (!rest || *rest) { rt_error(rt, caller, "%s: \"%.60s\" doesn't look like \"%.60s\"", who, text, format); return 0; }
    struct tm asked = parts;
    time_t when = utc ? timegm(&parts) : mktime(&parts);
    if (!(utc ? gmtime_r(&when, &again) : localtime_r(&when, &again)) || again.tm_mday != asked.tm_mday || again.tm_mon != asked.tm_mon) {
        rt_error(rt, caller, "%s: there's no such date: \"%.60s\"", who, text);
        return 0;
    }
    return (int64_t)when;
}
int64_t rt_builtin_string_to_time(Runtime *rt, const char *text, const char *format) { return read_time(rt, CALLER, "string_to_time", text, format, false); }
int64_t rt_builtin_string_to_time_utc(Runtime *rt, const char *text, const char *format) { return read_time(rt, CALLER, "string_to_time_utc", text, format, true); }

/* time_nanoseconds(): a clock that only goes forward, for measuring. Its start means nothing, but nobody can set it back. */
int64_t rt_builtin_time_nanoseconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

/* ---------- Input, time, chance ---------- */

/* A line from the keyboard (or a pipe) as new text, without its end; 0 when there's no more. */
int64_t rt_builtin_read_line(void) {
    fflush(stdout);
    char *line = NULL;     /* getline makes the memory itself. So it wants the addresses of both, to write there where it is and how big */
    size_t capacity = 0;
    ssize_t length = getline(&line, &capacity, stdin);
    if (length < 0) {
        free(line);
        clearerr(stdin);
        return 0;
    }
    rt_line_ended();
    if (length > 0 && line[length - 1] == '\n') line[--length] = '\0';
    if (length > 0 && line[length - 1] == '\r') line[--length] = '\0';
    bool bytes = strlen(line) != (size_t)length;
    return rt_hand_out(line, bytes ? HANDED_BYTES : HANDED_TEXT, bytes ? (size_t)length : 0);
}

int64_t rt_builtin_time(void) { return (int64_t)time(NULL); }

/* time_milliseconds(): for measuring how long something takes. */
int64_t rt_builtin_time_milliseconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* sleep(milliseconds). What was printed is shown first. A signal can wake nanosleep up early; then it sleeps for what's left, unless it was
 * Ctrl+C. */
int64_t rt_builtin_sleep(int64_t milliseconds) {
    fflush(stdout);
    if (milliseconds <= 0) return 0;
    struct timespec left = { .tv_sec = (time_t)(milliseconds / 1000), .tv_nsec = (long)(milliseconds % 1000) * 1000000 };
    while (nanosleep(&left, &left) != 0 && errno == EINTR && !rt_stop_wanted()) { }
    return 0;
}

/* 0 to limit - 1, every one as likely, from the kernel: good enough for passwords too.
 *
 * "value" gets 64 random bits. With a sign, half of them would be negative, and % would give negative answers. "most" is the biggest
 * number that limit divides, so a value from there on is thrown away: otherwise the small answers would come a little more often. */
int64_t rt_builtin_random(Runtime *rt, int64_t limit) {
    if (limit <= 0) {
        rt_error(rt, CALLER, "random(limit) gives a number from 0 to limit - 1, so limit can't be %lld", (long long)limit);
        return 0;
    }
    uint64_t most = UINT64_MAX - UINT64_MAX % (uint64_t)limit, value;
    do {
        ssize_t got;
        do got = syscall(SYS_getrandom, &value, sizeof(value), 0); while (got < 0 && errno == EINTR);
        if (got != (ssize_t)sizeof(value)) { rt_error(rt, CALLER, "random: %s", strerror(errno)); return 0; }
    } while (value >= most);
    return (int64_t)(value % (uint64_t)limit);
}

/* random_bytes(16): a new binary that nobody can guess, for keys and tokens. */
int64_t rt_builtin_random_bytes(Runtime *rt, int64_t count) {
    if (count < 0 || count > 1 << 24) { rt_error(rt, CALLER, "random_bytes: 0 to %d bytes, not %lld", 1 << 24, (long long)count); return 0; }
    char *made = rt_take_memory((size_t)count + 1);
    for (size_t done = 0; done < (size_t)count;) {
        ssize_t got = syscall(SYS_getrandom, made + done, (size_t)count - done, 0);
        if (got > 0) done += (size_t)got;
        else if (errno != EINTR) { free(made); rt_error(rt, CALLER, "random_bytes: %s", strerror(errno)); return 0; }
    }
    made[count] = '\0';
    return rt_hand_out(made, HANDED_BYTES, (size_t)count);
}

/* ---------- The system ---------- */

/* environment("HOME"): a setting of the shell, or 0. */
int64_t rt_builtin_environment(const char *name) {
    const char *value = name && *name ? getenv(name) : NULL;
    if (!value) return 0;
    Text text = { 0 };
    text_add(&text, value, strlen(value));
    return text_done(&text);
}

/* The names in a folder, sorted, as a list of new texts */
int64_t rt_builtin_list_folder(Runtime *rt, const char *path) {
    DIR *folder = opendir(path ? path : "");
    if (!folder) { rt_error(rt, CALLER, "list_folder(\"%.200s\"): %s", path ? path : "", strerror(errno)); return 0; }
    int64_t list = rt_list_new();
    for (const struct dirent *entry; (entry = readdir(folder));) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        add_piece(list, "", entry->d_name, strlen(entry->d_name));
    }
    closedir(folder);
    List *names = (List *)(uintptr_t)list;
    if (names->count > 1) qsort(names->items, names->count, sizeof(int64_t), compare_values);
    return list;
}

/* ---------- Maps that C code makes: process_info, instructions ---------- */

/* A text that's part of edit itself, like "running": free leaves it alone. rt_hand_out takes a void *, because most of what it gets may
 * be changed. The cast through uintptr_t takes the const off without a warning; nothing writes to a literal afterwards. */
int64_t rt_literal(const char *word) {
    int64_t address = (int64_t)(uintptr_t)word;
    return rt_kind_of(address) == HANDED_LITERAL ? address : rt_hand_out((void *)(uintptr_t)word, HANDED_LITERAL, 0);
}

/* A text from C for the program: a copy, that the program can free. */
int64_t rt_new_text(const char *text) {
    size_t length = strlen(text);
    char *copy = rt_take_memory(length + 1);
    memcpy(copy, text, length + 1);
    return rt_hand_out(copy, HANDED_TEXT, 0);   /* 0: only a binary has its length written down */
}

/* Sets one entry in a map that C code makes, like the one file_info gives. "key" must be a text in the C code itself, because it isn't copied
 * here. */
void rt_map_put(Runtime *rt, int64_t map, const char *key, int64_t value) { rt_builtin_map_set(rt, map, rt_literal(key), value); }
