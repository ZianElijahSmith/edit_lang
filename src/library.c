/* Builtins that need nothing from the engine but memory: lists, maps, text, time, and the system. */
#include "edit.h"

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

typedef struct { int64_t *items; size_t count, capacity; } List;

/* A map keeps its pairs in the order they came. index[] leads from a key's hash to its pair. */
typedef struct { int64_t key, value; uint64_t hash; bool used; } Pair;
typedef struct {
    Pair    *pairs;
    size_t   pair_count, pair_capacity;   /* with the removed ones that are still in between */
    size_t   count;
    int32_t *index;                       /* a pair, or -1 */
    size_t   index_capacity;              /* a power of two, or 0 */
} Map;

static void *grow(void *memory, size_t size) {
    void *next = realloc(memory, size);
    if (!next) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    return next;
}

/* ---------- Comparing words: texts by what they say, everything else as a number ---------- */

static bool same_value(int64_t a, int64_t b) {
    if (a == b) return true;
    if (!rt_is_text(a) || !rt_is_text(b)) return false;
    const char *left = (const char *)(uintptr_t)a, *right = (const char *)(uintptr_t)b;
    size_t length = rt_text_length(left);
    return length == rt_text_length(right) && memcmp(left, right, length) == 0;
}

static uint64_t hash_value(int64_t word) {
    if (rt_is_text(word)) {
        const unsigned char *text = (const unsigned char *)(uintptr_t)word;
        uint64_t hash = 0xcbf29ce484222325u;
        for (size_t i = 0, length = rt_text_length((const char *)text); i < length; i++) hash = (hash ^ text[i]) * 0x100000001b3u;
        return hash ^ (hash >> 32);
    }
    uint64_t hash = (uint64_t)word * 0x9e3779b97f4a7c15u;
    return hash ^ (hash >> 32);
}

/* For sorting: numbers first, from low to high, then texts by their bytes. */
static int compare_values(const void *a, const void *b) {
    int64_t left = *(const int64_t *)a, right = *(const int64_t *)b;
    bool left_text = rt_is_text(left), right_text = rt_is_text(right);
    if (left_text != right_text) return left_text ? 1 : -1;
    if (!left_text) return (left > right) - (left < right);
    size_t left_length = rt_text_length((const char *)(uintptr_t)left), right_length = rt_text_length((const char *)(uintptr_t)right);
    int order = memcmp((const void *)(uintptr_t)left, (const void *)(uintptr_t)right, left_length < right_length ? left_length : right_length);
    return order ? order : (left_length > right_length) - (left_length < right_length);
}

/* "5", or what kind of thing it is: for "list_get: 5 isn't a list" */
static const char *describe_word(int64_t word, char *buffer, size_t size) {
    switch (rt_kind_of(word)) {
        case HANDED_TEXT: case HANDED_LITERAL: return "a text";
        case HANDED_BYTES:  return "a binary";
        case HANDED_LIST:   return "a list";
        case HANDED_MAP:    return "a map";
        case HANDED_MEMORY: return "memory from allocate";
        default: snprintf(buffer, size, "%lld", (long long)word); return buffer;
    }
}

/* ---------- Lists ---------- */

int64_t rt_list_new(void) {
    List *list = rt_take_memory(sizeof(List));
    memset(list, 0, sizeof(*list));
    return rt_hand_out(list, HANDED_LIST, 0);
}

static List *need_list(Runtime *rt, void *caller, const char *who, int64_t word) {
    if (rt_kind_of(word) == HANDED_LIST) return (List *)(uintptr_t)word;
    char number[24];
    rt_error(rt, caller, "%s: this isn't a list, but %s", who, describe_word(word, number, sizeof(number)));
    return NULL;
}

static bool need_item(Runtime *rt, void *caller, const char *who, const List *list, int64_t n) {
    if (n >= 0 && (size_t)n < list->count) return true;
    if (list->count == 0) rt_error(rt, caller, "%s: there's no item %lld, the list is empty", who, (long long)n);
    else rt_error(rt, caller, "%s: there's no item %lld, the list has 0 to %zu", who, (long long)n, list->count - 1);
    return false;
}

static void list_push(List *list, int64_t value) {
    if (list->count == list->capacity) {
        list->capacity = list->capacity ? list->capacity * 2 : 8;
        list->items = grow(list->items, list->capacity * sizeof(int64_t));
    }
    list->items[list->count++] = value;
}

int64_t rt_builtin_list_add(Runtime *rt, int64_t word, int64_t value) {
    List *list = need_list(rt, CALLER, "list_add", word);
    if (list) list_push(list, value);
    return word;
}

int64_t rt_builtin_list_get(Runtime *rt, int64_t word, int64_t n) {
    List *list = need_list(rt, CALLER, "list_get", word);
    return list && need_item(rt, CALLER, "list_get", list, n) ? list->items[n] : 0;
}

int64_t rt_builtin_list_set(Runtime *rt, int64_t word, int64_t n, int64_t value) {
    List *list = need_list(rt, CALLER, "list_set", word);
    if (list && need_item(rt, CALLER, "list_set", list, n)) list->items[n] = value;
    return word;
}

int64_t rt_builtin_list_remove(Runtime *rt, int64_t word, int64_t n) {
    List *list = need_list(rt, CALLER, "list_remove", word);
    if (!list || !need_item(rt, CALLER, "list_remove", list, n)) return 0;
    int64_t value = list->items[n];
    list->count--;
    memmove(list->items + n, list->items + n + 1, (list->count - (size_t)n) * sizeof(int64_t));
    return value;
}

int64_t rt_builtin_list_length(Runtime *rt, int64_t word) {
    List *list = need_list(rt, CALLER, "list_length", word);
    return list ? (int64_t)list->count : 0;
}

int64_t rt_builtin_list_find(Runtime *rt, int64_t word, int64_t value) {
    List *list = need_list(rt, CALLER, "list_find", word);
    for (size_t i = 0; list && i < list->count; i++) if (same_value(list->items[i], value)) return (int64_t)i;
    return -1;
}

int64_t rt_builtin_list_sort(Runtime *rt, int64_t word) {
    List *list = need_list(rt, CALLER, "list_sort", word);
    if (list && list->count > 1) qsort(list->items, list->count, sizeof(int64_t), compare_values);
    return word;
}

/* The next item of a for. The list may have changed since the last one, so everything is checked again. */
int64_t rt_for_item(Runtime *rt, int64_t word, int64_t n) {
    HandedKind kind = rt_kind_of(word);
    if (kind == HANDED_LIST) {
        const List *list = (const List *)(uintptr_t)word;
        return (size_t)n < list->count ? (int64_t)(uintptr_t)&list->items[n] : 0;
    }
    char number[24];
    const char *what = describe_word(word, number, sizeof(number));
    if (n > 0) rt_error(rt, CALLER, "for: the list was freed while for went through it");
    else if (kind == HANDED_MAP) rt_error(rt, CALLER, "for goes through a list, and this is a map (map_keys(x) is a list of its keys)");
    else if (rt_is_text(word)) rt_error(rt, CALLER, "for goes through a list, and this is %s (string_split(x, \"\") is a list of its letters)", what);
    else rt_error(rt, CALLER, "for goes through a list, and this is %s (for x in range(0, 5) counts from 0 to 4)", what);
    return 0;
}

#define RANGE_MOST 100000000   /* 800 MB: more is surely a mistake, and could fill the computer's memory */

/* The numbers from min up to, but not with, max. A for with range(...) in it never comes here: it counts by itself. */
int64_t rt_builtin_range(Runtime *rt, int64_t min, int64_t max) {
    uint64_t count = max > min ? (uint64_t)max - (uint64_t)min : 0;
    if (count > RANGE_MOST) {
        rt_error(rt, CALLER, "range: a list of %llu numbers is too long (for x in range(...) can count that far, because it makes no list)",
                 (unsigned long long)count);
        return 0;
    }
    int64_t word = rt_list_new();
    if (count == 0) return word;
    List *list = (List *)(uintptr_t)word;
    list->items = grow(NULL, count * sizeof(int64_t));
    list->count = list->capacity = count;
    for (uint64_t i = 0; i < count; i++) list->items[i] = min + (int64_t)i;
    return word;
}

/* ---------- Text that grows ---------- */

typedef struct { char *text; size_t length, capacity; bool bytes; } Text;

static void text_add(Text *text, const char *part, size_t length) {
    if (text->length + length + 1 > text->capacity) {
        text->capacity = (text->length + length + 1) * 2;
        text->text = grow(text->text, text->capacity);
    }
    memcpy(text->text + text->length, part, length);
    text->length += length;
    text->text[text->length] = '\0';
}

static int64_t text_done(Text *text) {
    text_add(text, "", 0);
    return rt_hand_out(text->text, text->bytes ? HANDED_BYTES : HANDED_TEXT, text->bytes ? text->length : 0);
}

static bool is_bytes(const char *text) { return rt_kind_of((int64_t)(uintptr_t)text) == HANDED_BYTES; }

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

/* ---------- Maps ---------- */

int64_t rt_map_new(void) {
    Map *map = rt_take_memory(sizeof(Map));
    memset(map, 0, sizeof(*map));
    return rt_hand_out(map, HANDED_MAP, 0);
}

static Map *need_map(Runtime *rt, void *caller, const char *who, int64_t word) {
    if (rt_kind_of(word) == HANDED_MAP) return (Map *)(uintptr_t)word;
    char number[24];
    rt_error(rt, caller, "%s: this isn't a map, but %s", who, describe_word(word, number, sizeof(number)));
    return NULL;
}

/* The place in index[] for this key: that of its pair, or an empty one. */
static size_t map_place(const Map *map, int64_t key, uint64_t hash) {
    size_t place = (size_t)hash & (map->index_capacity - 1);
    while (map->index[place] >= 0) {
        const Pair *pair = &map->pairs[map->index[place]];
        if (pair->used && pair->hash == hash && same_value(pair->key, key)) break;
        place = (place + 1) & (map->index_capacity - 1);
    }
    return place;
}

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
    memset(map->index, 0xff, capacity * sizeof(int32_t));
    for (size_t i = 0; i < kept; i++) {
        size_t place = (size_t)map->pairs[i].hash & (capacity - 1);
        while (map->index[place] >= 0) place = (place + 1) & (capacity - 1);
        map->index[place] = (int32_t)i;
    }
}

static void free_key(int64_t key) {
    if (!rt_is_text(key) || rt_kind_of(key) == HANDED_LITERAL) return;
    rt_take_back(key);
    free((void *)(uintptr_t)key);
}

int64_t rt_builtin_map_set(Runtime *rt, int64_t word, int64_t key, int64_t value) {
    Map *map = need_map(rt, CALLER, "map_set", word);
    if (!map) return 0;
    Pair *pair = map_find(map, key);
    if (pair) { pair->value = value; return word; }
    if ((map->pair_count + 1) * 2 > map->index_capacity) map_rebuild(map);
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

int64_t rt_builtin_map_get(Runtime *rt, int64_t word, int64_t key) {
    Map *map = need_map(rt, CALLER, "map_get", word);
    const Pair *pair = map ? map_find(map, key) : NULL;
    return pair ? pair->value : 0;
}

int64_t rt_builtin_map_has(Runtime *rt, int64_t word, int64_t key) {
    Map *map = need_map(rt, CALLER, "map_has", word);
    return map && map_find(map, key) ? 1 : 0;
}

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

void rt_collection_release(HandedKind kind, void *collection) {
    if (kind == HANDED_LIST) { free(((List *)collection)->items); return; }
    Map *map = collection;
    for (size_t i = 0; i < map->pair_count; i++) if (map->pairs[i].used) free_key(map->pairs[i].key);
    free(map->pairs);
    free(map->index);
}

size_t rt_collection_count(int64_t word) {
    return rt_kind_of(word) == HANDED_MAP ? ((Map *)(uintptr_t)word)->count : ((List *)(uintptr_t)word)->count;
}

void rt_visit_collection(int64_t word, void (*visit)(void *context, int64_t key, int64_t value), void *context) {
    if (rt_kind_of(word) == HANDED_LIST) {
        const List *list = (List *)(uintptr_t)word;
        for (size_t i = 0; i < list->count; i++) visit(context, (int64_t)i, list->items[i]);
    } else {
        const Map *map = (Map *)(uintptr_t)word;
        for (size_t i = 0; i < map->pair_count; i++) if (map->pairs[i].used) visit(context, map->pairs[i].key, map->pairs[i].value);
    }
}

/* free_all(x): x, and if it's a list or map, everything in it. The work list keeps this flat, however deep x is;
 * what's in there twice, or not from edit, is left alone. */
int64_t rt_builtin_free_all(int64_t word) {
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
        rt_take_back(next);
        free(memory);
    }
    free(work.items);
    return 0;
}

int64_t rt_builtin_print_value(int64_t value) {
    show_value(value, true);
    putchar('\n');
    fflush(stdout);
    rt_line_ended();
    return value;
}

/* ---------- Text ---------- */

static const char *find_part(const char *text, size_t length, const char *part, size_t part_length) {
    return memmem(text, length, part, part_length);
}

int64_t rt_builtin_string_find(const char *text, const char *part) {
    if (!text || !part) return -1;
    const char *found = find_part(text, rt_text_length(text), part, rt_text_length(part));
    return found ? found - text : -1;
}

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

/* ---------- Input, time, chance ---------- */

/* A line from the keyboard (or a pipe) as new text, without its end; 0 when there's no more. */
int64_t rt_builtin_read_line(void) {
    fflush(stdout);
    char *line = NULL;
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

int64_t rt_builtin_time_milliseconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int64_t rt_builtin_sleep(int64_t milliseconds) {
    fflush(stdout);
    if (milliseconds <= 0) return 0;
    struct timespec left = { .tv_sec = (time_t)(milliseconds / 1000), .tv_nsec = (long)(milliseconds % 1000) * 1000000 };
    while (nanosleep(&left, &left) != 0 && errno == EINTR && !rt_stop_wanted()) { }
    return 0;
}

/* 0 to limit - 1, every one as likely, from the kernel: good enough for passwords too */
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

/* ---------- The system ---------- */

int64_t rt_builtin_environment(const char *name) {
    const char *value = name && *name ? getenv(name) : NULL;
    if (!value) return 0;
    Text text = { 0 };
    text_add(&text, value, strlen(value));
    return text_done(&text);
}

/* What a command ended with: its exit code, or 128 + the signal that stopped it (as in a shell). */
static int64_t exit_code_of(int status) { return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status); }

int64_t rt_builtin_run_command(const char *command) {
    fflush(stdout);
    int status = system(command ? command : "");
    rt_line_ended();
    return status == -1 ? -errno : exit_code_of(status);
}

int64_t rt_builtin_command_output(Runtime *rt, const char *command) {
    fflush(stdout);
    FILE *output = popen(command ? command : "", "r");
    if (!output) { rt_error(rt, CALLER, "command_output: %s", strerror(errno)); return 0; }
    Text text = { 0 };
    char buffer[4096];
    int file = fileno(output);
    for (;;) {
        ssize_t count = read(file, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR && !rt_stop_wanted()) continue;
        if (count <= 0) break;
        if (memchr(buffer, 0, (size_t)count)) text.bytes = true;
        text_add(&text, buffer, (size_t)count);
    }
    pclose(output);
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
