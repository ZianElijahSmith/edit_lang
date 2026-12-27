/* Text patterns (regular expressions): string_match, string_matches, string_replace_match and string_split_match.
 *
 * A pattern becomes a small program, and match_at runs it. That program can be at several places at once: at every letter of the text, each
 * place that fits goes one step on, and the others are dropped. So a text is read once, from start to end, whatever the pattern is. The other
 * way to do it, trying one possibility and going back if it was wrong, needs years for (a+)+$ and a text of 40 letters. What can't be done
 * this way are patterns that look back at what a group found, like (.)\1.
 *
 * This file, patterns.c, is used by builtins.c. What they use is declared in edit.h. */
#include "edit.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define CALLER __builtin_return_address(0)
#define MOST_STEPS  20000   /* (a{1000}){1000} would be a million */
#define MOST_DEPTH  200     /* parentheses in parentheses: read_choice calls itself for each */
#define MOST_GROUPS 32
#define NO_PLACE    SIZE_MAX

/* ---------- Reading a pattern: from its text to a tree ---------- */

typedef enum { NODE_NOTHING, NODE_SET, NODE_ANY, NODE_ROW, NODE_CHOICE, NODE_REPEAT, NODE_GROUP, NODE_START, NODE_END, NODE_WORD_EDGE, NODE_NO_WORD_EDGE } NodeKind;

/* [a-z] and \d are ranges. One letter is a range too, from itself to itself. uint32_t: a letter of Unicode has up to 21 bits. */
typedef struct { uint32_t from, to; } Range;
typedef struct { Range *ranges; size_t count, capacity; bool turned; } Set;   /* turned: [^...], everything but these */

/* Nodes call each other by their number in one list, and not by address: the list moves when it grows. -1: there's none. */
typedef struct {
    NodeKind kind;
    int      left, right;    /* ROW, CHOICE: both. REPEAT, GROUP: left */
    int      least, most;    /* REPEAT; most -1: no limit */
    bool     lazy;           /* REPEAT with a ? behind it: as few as possible */
    int      number;         /* GROUP: which one. SET: its place in the list of sets */
} Node;

typedef enum { STEP_SET, STEP_ANY, STEP_BOTH, STEP_JUMP, STEP_SAVE, STEP_START, STEP_END, STEP_WORD_EDGE, STEP_NO_WORD_EDGE, STEP_FOUND } StepKind;
typedef struct { StepKind kind; int first, second; } Step;   /* BOTH goes on at first and at second, and prefers first. JUMP: first. SET, SAVE: first is a number */

typedef struct {
    char  *source;           /* with its length, because a binary can have a 0 in it */
    size_t source_length;
    bool   bytes;            /* a "letter" is one byte: for binaries */
    bool   any_case, lines, dot_all;   /* (?i) (?m) (?s) */
    Set   *sets;
    size_t set_count;
    Step  *steps;
    int    step_count;
    int    group_count;      /* with the whole match, which is number 0 */
    bool   first_bytes[256]; /* the bytes that a match can start with. The others needn't be tried */
    bool   can_be_empty;     /* then first_bytes says nothing */
} Pattern;

typedef struct {
    Pattern *made;
    const unsigned char *text;
    size_t   length, at;
    Node    *nodes;
    int      node_count, node_capacity;
    int      depth;
    char     error[160];     /* the first thing that's wrong, or "" */
} Reader;

static void *grown(void *memory, size_t size) {
    void *next = realloc(memory, size);
    if (!next) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    return next;
}

static int fail(Reader *r, const char *what) {
    if (!*r->error) snprintf(r->error, sizeof(r->error), "%s, at position %zu", what, r->at);
    return -1;
}

static int new_node(Reader *r, Node node) {
    if (r->node_count == r->node_capacity) {
        r->node_capacity = r->node_capacity ? r->node_capacity * 2 : 32;
        r->nodes = grown(r->nodes, (size_t)r->node_capacity * sizeof(Node));
    }
    r->nodes[r->node_count] = node;
    return r->node_count++;
}

/* The letter at this place, and how many bytes it has. Bytes that aren't UTF-8 count as one letter each, with a number above all of Unicode,
 * so that they're never taken for a real letter. */
static size_t letter_at(const unsigned char *text, size_t left, bool bytes, uint32_t *letter) {
    unsigned char first = text[0];
    *letter = first;
    if (bytes || first < 0x80) return 1;
    size_t length = first >= 0xf0 && first < 0xf5 ? 4 : first >= 0xe0 ? 3 : first >= 0xc2 ? 2 : 0;
    if (first >= 0xf5 || length == 0 || length > left) { *letter = 0x200000u + first; return 1; }
    uint32_t value = first & (0xffu >> (length + 1));
    for (size_t i = 1; i < length; i++) {
        if ((text[i] & 0xc0) != 0x80) { *letter = 0x200000u + first; return 1; }
        value = value << 6 | (text[i] & 0x3fu);
    }
    *letter = value;
    return length;
}

static bool more(const Reader *r) { return r->at < r->length; }
static bool next_is(const Reader *r, char letter) { return more(r) && r->text[r->at] == (unsigned char)letter; }
static bool take(Reader *r, char letter) {
    if (!next_is(r, letter)) return false;
    r->at++;
    return true;
}
static uint32_t take_letter(Reader *r) {
    uint32_t letter;
    r->at += letter_at(r->text + r->at, r->length - r->at, r->made->bytes, &letter);
    return letter;
}

static void add_range(Set *set, uint32_t from, uint32_t to) {
    if (set->count == set->capacity) {
        set->capacity = set->capacity ? set->capacity * 2 : 4;
        set->ranges = grown(set->ranges, set->capacity * sizeof(Range));
    }
    set->ranges[set->count++] = (Range){ from, to };
}

/* \d \w \s, and in capitals everything else. In a text, every letter beyond a to z belongs to \w, so that \w+ finds all of "café". */
static bool add_class(const Reader *r, Set *set, char name) {
    static const Range DIGITS[] = { { '0', '9' } }, WORDS[] = { { '0', '9' }, { 'A', 'Z' }, { '_', '_' }, { 'a', 'z' }, { 0x80, UINT32_MAX } }, SPACES[] = { { '\t', '\r' }, { ' ', ' ' } };
    const Range *ranges;
    size_t count;
    switch (tolower((unsigned char)name)) {
        case 'd': ranges = DIGITS; count = 1; break;
        case 'w': ranges = WORDS; count = r->made->bytes ? 4 : 5; break;
        case 's': ranges = SPACES; count = 2; break;
        default: return false;
    }
    if (islower((unsigned char)name)) { for (size_t i = 0; i < count; i++) add_range(set, ranges[i].from, ranges[i].to); return true; }
    uint32_t from = 0;                       /* the gaps between them: they're in order */
    for (size_t i = 0; i < count; i++) {
        if (ranges[i].from > from) add_range(set, from, ranges[i].from - 1);
        if (ranges[i].to == UINT32_MAX) return true;
        from = ranges[i].to + 1;
    }
    add_range(set, from, UINT32_MAX);
    return true;
}

/* What comes behind a backslash and stands for one letter: \n, \x41, \. */
static uint32_t read_escape(Reader *r) {
    unsigned char c = r->text[r->at];
    static const char NAMES[] = "ntrefv0", VALUES[] = "\n\t\r\033\f\v";   /* the 0 at the end is the value of \0 */
    const char *name = strchr(NAMES, c);
    if (c && name) { r->at++; return (unsigned char)VALUES[name - NAMES]; }
    if (c == 'x') {
        if (r->length - r->at < 3 || !isxdigit(r->text[r->at + 1]) || !isxdigit(r->text[r->at + 2])) { fail(r, "\\x takes two hex digits, like \\x41"); return 0; }
        char digits[3] = { (char)r->text[r->at + 1], (char)r->text[r->at + 2], '\0' };
        r->at += 3;
        return (uint32_t)strtoul(digits, NULL, 16);
    }
    if (isdigit(c)) { fail(r, "\\1 and the like (the same text again) can't be used in a pattern"); return 0; }
    if (isalpha(c)) { fail(r, "there's no such letter behind a \\ in a pattern (\\d \\w \\s \\b \\n \\t \\r \\e \\xNN)"); return 0; }
    return take_letter(r);
}

static int add_set(Reader *r, Set set) {
    Pattern *made = r->made;
    if (made->any_case) {
        for (size_t i = 0, count = set.count; i < count; i++) {    /* the part of each range that's in A-Z also as a-z, and the other way around */
            uint32_t from = set.ranges[i].from, to = set.ranges[i].to;
            uint32_t low = from > 'A' ? from : 'A', high = to < 'Z' ? to : 'Z';
            if (low <= high) add_range(&set, low + 32, high + 32);
            low = from > 'a' ? from : 'a'; high = to < 'z' ? to : 'z';
            if (low <= high) add_range(&set, low - 32, high - 32);
        }
    }
    made->sets = grown(made->sets, (made->set_count + 1) * sizeof(Set));
    made->sets[made->set_count] = set;
    return new_node(r, (Node){ .kind = NODE_SET, .number = (int)made->set_count++ });
}

/* [a-z_], behind its [ */
static int read_set(Reader *r) {
    Set set = { .turned = take(r, '^') };
    bool first = true;
    while (!*r->error && (first || !next_is(r, ']'))) {
        if (!more(r)) { fail(r, "a [ has no ]"); break; }
        first = false;                       /* []abc]: a ] in the first place is an ordinary one */
        uint32_t from;
        if (take(r, '\\')) {
            if (!more(r)) { fail(r, "there's nothing behind the last \\"); break; }
            if (add_class(r, &set, (char)r->text[r->at])) { r->at++; continue; }
            from = read_escape(r);
        } else from = take_letter(r);
        uint32_t to = from;
        if (next_is(r, '-') && r->at + 1 < r->length && r->text[r->at + 1] != ']') {
            r->at++;
            if (take(r, '\\')) { if (!more(r)) { fail(r, "there's nothing behind the last \\"); break; } to = read_escape(r); }
            else to = take_letter(r);
            if (to < from) fail(r, "a range in [] goes from a lower letter to a higher one, like a-z");
        }
        add_range(&set, from, to);
    }
    r->at++;                                 /* the ] */
    if (*r->error) { free(set.ranges); return -1; }
    return add_set(r, set);
}

static int read_choice(Reader *r);

/* One letter, one set, or something in parentheses */
static int read_atom(Reader *r) {
    if (take(r, '(')) {
        int number = 0;
        if (take(r, '?')) {
            if (!take(r, ':')) return fail(r, "behind (? comes a : (a group that isn't kept), and (?i) (?m) (?s) only go at the very start");
        } else {
            if (r->made->group_count == MOST_GROUPS) return fail(r, "that's too many groups (at most 31). (?:...) is one that isn't kept");
            number = r->made->group_count++;
        }
        if (++r->depth > MOST_DEPTH) return fail(r, "the parentheses are nested too deeply");
        int inside = read_choice(r);
        r->depth--;
        if (*r->error) return -1;
        if (!take(r, ')')) return fail(r, "a ( has no )");
        return number ? new_node(r, (Node){ .kind = NODE_GROUP, .left = inside, .number = number }) : inside;
    }
    if (take(r, '[')) return read_set(r);
    if (take(r, '.')) return new_node(r, (Node){ .kind = NODE_ANY });
    if (take(r, '^')) return new_node(r, (Node){ .kind = NODE_START });
    if (take(r, '$')) return new_node(r, (Node){ .kind = NODE_END });
    if (next_is(r, '*') || next_is(r, '+') || next_is(r, '?')) return fail(r, "there's nothing in front of this that could be repeated (\\* is a star itself)");
    Set set = { 0 };
    uint32_t letter;
    if (take(r, '\\')) {
        if (!more(r)) return fail(r, "there's nothing behind the last \\");
        if (take(r, 'b')) return new_node(r, (Node){ .kind = NODE_WORD_EDGE });
        if (take(r, 'B')) return new_node(r, (Node){ .kind = NODE_NO_WORD_EDGE });
        if (add_class(r, &set, (char)r->text[r->at])) { r->at++; return add_set(r, set); }
        letter = read_escape(r);
        if (*r->error) return -1;
    } else letter = take_letter(r);
    add_range(&set, letter, letter);
    return add_set(r, set);
}

/* The number in {2,5}. -1: there's none */
static int read_count(Reader *r) {
    if (!more(r) || !isdigit(r->text[r->at])) return -1;
    int number = 0;
    while (more(r) && isdigit(r->text[r->at])) { number = number * 10 + (r->text[r->at++] - '0'); if (number > MOST_STEPS) number = MOST_STEPS; }
    return number;
}

/* An atom and what's behind it: * + ? {2} {2,} {2,5}, and a ? for as few as possible */
static int read_repeat(Reader *r) {
    int node = read_atom(r);
    while (!*r->error && more(r)) {
        int least, most;
        size_t start = r->at;
        if (take(r, '*')) { least = 0; most = -1; }
        else if (take(r, '+')) { least = 1; most = -1; }
        else if (take(r, '?')) { least = 0; most = 1; }
        else if (take(r, '{')) {
            least = most = read_count(r);
            if (least >= 0 && take(r, ',')) most = read_count(r);
            if (least < 0 || !take(r, '}')) { r->at = start; return fail(r, "{ takes numbers, like {2}, {2,} or {2,5} (\\{ is a { itself)"); }
            if (most >= 0 && most < least) return fail(r, "in {2,5} the lower number comes first");
        } else break;
        if (start && r->text[start - 1] == '}' && r->nodes[node].kind == NODE_REPEAT) { r->at = start; return fail(r, "this repeats something that's repeated already: put parentheses around it"); }
        bool lazy = take(r, '?');
        if (next_is(r, '*') || next_is(r, '+') || next_is(r, '?')) return fail(r, "this repeats something that's repeated already: put parentheses around it");
        node = new_node(r, (Node){ .kind = NODE_REPEAT, .left = node, .least = least, .most = most, .lazy = lazy });
    }
    return *r->error ? -1 : node;
}

/* a|b|c. A loop for the rows, so that a long pattern isn't a deep one; the tree of it leans to the left. */
static int read_choice(Reader *r) {
    int choice = -1;
    for (;;) {
        int row = -1;
        while (!*r->error && more(r) && !next_is(r, '|') && !next_is(r, ')')) {
            int next = read_repeat(r);
            row = row < 0 ? next : new_node(r, (Node){ .kind = NODE_ROW, .left = row, .right = next });
        }
        if (*r->error) return -1;
        if (row < 0) row = new_node(r, (Node){ .kind = NODE_NOTHING });
        choice = choice < 0 ? row : new_node(r, (Node){ .kind = NODE_CHOICE, .left = choice, .right = row });
        if (!take(r, '|')) return choice;
    }
}

/* ---------- From the tree to steps ---------- */

static int add_step(Reader *r, Step step) {
    Pattern *made = r->made;
    if (made->step_count == MOST_STEPS) { if (!*r->error) snprintf(r->error, sizeof(r->error), "it's too big: {} makes a copy for each time"); return 0; }
    if (made->step_count % 64 == 0) made->steps = grown(made->steps, (size_t)(made->step_count + 64) * sizeof(Step));
    made->steps[made->step_count] = step;
    return made->step_count++;
}

/* Fills in where a step goes that was made before anybody knew it. "again" is the way back into a loop, "on" the one out of it. */
static void aim(Pattern *made, int step, int again, int on, bool lazy) {
    made->steps[step].first = lazy ? on : again;
    made->steps[step].second = lazy ? again : on;
}

/* It calls itself for each child. A row or choice leans to the left and can be thousands of nodes long, so those are walked in a loop. */
static void add_steps(Reader *r, int index) {
    if (*r->error) return;
    const Node node = r->nodes[index];       /* a copy: it's small */
    switch (node.kind) {
        case NODE_NOTHING: break;
        case NODE_SET: add_step(r, (Step){ .kind = STEP_SET, .first = node.number }); break;
        case NODE_ANY: add_step(r, (Step){ .kind = STEP_ANY }); break;
        case NODE_START: add_step(r, (Step){ .kind = STEP_START }); break;
        case NODE_END: add_step(r, (Step){ .kind = STEP_END }); break;
        case NODE_WORD_EDGE: add_step(r, (Step){ .kind = STEP_WORD_EDGE }); break;
        case NODE_NO_WORD_EDGE: add_step(r, (Step){ .kind = STEP_NO_WORD_EDGE }); break;
        case NODE_GROUP:
            add_step(r, (Step){ .kind = STEP_SAVE, .first = node.number * 2 });
            add_steps(r, node.left);
            add_step(r, (Step){ .kind = STEP_SAVE, .first = node.number * 2 + 1 });
            break;
        case NODE_ROW: case NODE_CHOICE: {
            size_t count = 1;
            for (int at = index; r->nodes[at].kind == node.kind; at = r->nodes[at].left) count++;
            int *parts = grown(NULL, count * sizeof(int));
            size_t place = count;
            int at = index;
            for (; r->nodes[at].kind == node.kind; at = r->nodes[at].left) parts[--place] = r->nodes[at].right;
            parts[0] = at;
            int last_jump = -1;              /* the jumps to the end are a chain until the end is known: each has the one before in "first" */
            for (size_t i = 0; i < count && !*r->error; i++) {
                if (node.kind == NODE_ROW || i + 1 == count) { add_steps(r, parts[i]); continue; }
                int both = add_step(r, (Step){ .kind = STEP_BOTH });
                add_steps(r, parts[i]);
                last_jump = add_step(r, (Step){ .kind = STEP_JUMP, .first = last_jump });
                aim(r->made, both, both + 1, r->made->step_count, false);
            }
            while (last_jump >= 0 && !*r->error) { int before = r->made->steps[last_jump].first; r->made->steps[last_jump].first = r->made->step_count; last_jump = before; }
            free(parts);
            break;
        }
        case NODE_REPEAT: {
            for (int i = 0; i < node.least && !*r->error; i++) add_steps(r, node.left);
            if (node.most < 0) {
                int both = add_step(r, (Step){ .kind = STEP_BOTH });
                add_steps(r, node.left);
                add_step(r, (Step){ .kind = STEP_JUMP, .first = both });
                if (!*r->error) aim(r->made, both, both + 1, r->made->step_count, node.lazy);
            } else {
                int last_both = -1;
                for (int i = node.least; i < node.most && !*r->error; i++) {
                    last_both = add_step(r, (Step){ .kind = STEP_BOTH, .first = last_both });
                    add_steps(r, node.left);
                }
                while (last_both >= 0 && !*r->error) { int before = r->made->steps[last_both].first; aim(r->made, last_both, last_both + 1, r->made->step_count, node.lazy); last_both = before; }
            }
            break;
        }
    }
}

/* ---------- Running it ---------- */

static bool in_set(const Set *set, uint32_t letter) {
    for (size_t i = 0; i < set->count; i++) if (letter >= set->ranges[i].from && letter <= set->ranges[i].to) return !set->turned;
    return set->turned;
}
static bool fits(const Pattern *pattern, const Step *step, uint32_t letter) {
    return step->kind == STEP_SET ? in_set(&pattern->sets[step->first], letter) : pattern->dot_all || letter != '\n';
}

/* Is there a letter of a word right before or behind this place? In a text, every byte from 0x80 on is a part of one. */
static bool is_word(const Pattern *pattern, unsigned char byte) { return isalnum(byte) || byte == '_' || (byte >= 0x80 && !pattern->bytes); }
static bool holds(const Pattern *pattern, StepKind kind, const unsigned char *text, size_t length, size_t at) {
    if (kind == STEP_START) return at == 0 || (pattern->lines && text[at - 1] == '\n');
    if (kind == STEP_END) return at == length || (pattern->lines && text[at] == '\n');
    bool edge = (at > 0 && is_word(pattern, text[at - 1])) != (at < length && is_word(pattern, text[at]));
    return edge == (kind == STEP_WORD_EDGE);
}

/* The places in the steps where the pattern is at the moment, the preferred one first. places[] has the start and end of each group, one row for
 * each step. "where" tells quickly if a step is in the list: list[where[step]] is that step. It's never emptied, only count goes back to 0, and
 * then no old entry fits any more. */
typedef struct { int *list, *where; int count; size_t *places; } Threads;

/* What's still to do in add_thread: go on at a step, or (step -1) put an old place back. */
typedef struct { int step, slot; size_t old; } Todo;

typedef struct { Threads now, next; Todo *todo; size_t *current; size_t slots; } Machine;

static bool has(const Threads *threads, int step) { int at = threads->where[step]; return at < threads->count && threads->list[at] == step; }

/* Adds a step to the list, and follows the ones that take no letter until it gets to those that do. It has a list of its own for what's still to
 * do, and doesn't call itself: that could be 20,000 calls deep. */
static void add_thread(const Pattern *pattern, Machine *machine, Threads *to, int start, const unsigned char *text, size_t length, size_t at) {
    size_t count = 0, slots = machine->slots;
    size_t *current = machine->current;
    machine->todo[count++] = (Todo){ .step = start };
    while (count) {
        Todo todo = machine->todo[--count];
        if (todo.step < 0) { current[todo.slot] = todo.old; continue; }
        int index = todo.step;
        while (!has(to, index)) {
            to->where[index] = to->count;
            to->list[to->count++] = index;
            const Step *step = &pattern->steps[index];
            if (step->kind == STEP_JUMP) { index = step->first; continue; }
            if (step->kind == STEP_BOTH) { machine->todo[count++] = (Todo){ .step = step->second }; index = step->first; continue; }
            if (step->kind == STEP_SAVE) {
                machine->todo[count++] = (Todo){ .step = -1, .slot = step->first, .old = current[step->first] };
                current[step->first] = at;
                index++;
                continue;
            }
            if (step->kind >= STEP_START && step->kind <= STEP_NO_WORD_EDGE) {
                if (!holds(pattern, step->kind, text, length, at)) break;
                index++;
                continue;
            }
            memcpy(to->places + (size_t)index * slots, current, slots * sizeof(size_t));
            break;
        }
    }
}

static void machine_make(Machine *machine, const Pattern *pattern) {
    size_t steps = (size_t)pattern->step_count, slots = (size_t)pattern->group_count * 2;
    *machine = (Machine){ .slots = slots };
    for (int i = 0; i < 2; i++) {
        Threads *threads = i ? &machine->next : &machine->now;
        threads->list = grown(NULL, steps * sizeof(int));
        threads->where = calloc(steps, sizeof(int));
        threads->places = grown(NULL, steps * slots * sizeof(size_t));
        if (!threads->where) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    }
    machine->todo = grown(NULL, (steps * 2 + 2) * sizeof(Todo));   /* each step is there once, and leaves at most one behind */
    machine->current = grown(NULL, slots * sizeof(size_t));
}
static void machine_free(Machine *machine) {
    free(machine->now.list); free(machine->now.where); free(machine->now.places);
    free(machine->next.list); free(machine->next.where); free(machine->next.places);
    free(machine->todo); free(machine->current);
}

/* Looks for the first match from "at" on. places: where each group starts and ends, or NO_PLACE; the caller has room for them. */
static bool find_match(const Pattern *pattern, Machine *machine, const unsigned char *text, size_t length, size_t at, size_t *places) {
    bool found = false;
    machine->now.count = 0;
    for (size_t round = 0;; round++) {
        if ((round & 0xffff) == 0xffff && rt_stop_wanted()) return false;
        if (machine->now.count == 0) {
            if (found) break;
            if (!pattern->can_be_empty) while (at < length && !pattern->first_bytes[text[at]]) at++;
        }
        if (!found) {                        /* a match could start here too. It comes last: one that started earlier is better */
            for (size_t i = 0; i < machine->slots; i++) machine->current[i] = NO_PLACE;
            machine->current[0] = at;
            add_thread(pattern, machine, &machine->now, 0, text, length, at);
        }
        uint32_t letter = 0;
        size_t size = at < length ? letter_at(text + at, length - at, pattern->bytes, &letter) : 0;
        machine->next.count = 0;
        for (int i = 0; i < machine->now.count; i++) {
            int index = machine->now.list[i];
            const Step *step = &pattern->steps[index];
            const size_t *mine = machine->now.places + (size_t)index * machine->slots;
            if (step->kind == STEP_FOUND) {  /* the ones behind this in the list are worse, so they're dropped */
                memcpy(places, mine, machine->slots * sizeof(size_t));
                places[1] = at;
                found = true;
                break;
            }
            if (step->kind > STEP_ANY || !size || !fits(pattern, step, letter)) continue;
            memcpy(machine->current, mine, machine->slots * sizeof(size_t));
            add_thread(pattern, machine, &machine->next, index + 1, text, length, at + size);
        }
        if (at >= length) break;
        at += size;
        Threads turn = machine->now; machine->now = machine->next; machine->next = turn;
    }
    return found;
}

/* ---------- Patterns that are ready to use ---------- */

static void pattern_free(Pattern *pattern) {
    for (size_t i = 0; i < pattern->set_count; i++) free(pattern->sets[i].ranges);
    free(pattern->sets);
    free(pattern->steps);
    free(pattern->source);
    free(pattern);
}

/* Which bytes can a match start with? Every step that can be reached without taking a letter says which ones it takes. */
static void note_first_bytes(Pattern *pattern) {
    Machine machine;
    machine_make(&machine, pattern);
    Threads *reached = &machine.now;
    size_t count = 0;
    machine.todo[count++] = (Todo){ .step = 0 };
    while (count) {
        int index = machine.todo[--count].step;
        while (!has(reached, index)) {
            reached->where[index] = reached->count;
            reached->list[reached->count++] = index;
            const Step *step = &pattern->steps[index];
            if (step->kind == STEP_FOUND) { pattern->can_be_empty = true; break; }
            if (step->kind <= STEP_ANY) {
                for (uint32_t byte = 0; byte < 256; byte++) if ((byte >= 0x80 && !pattern->bytes) || fits(pattern, step, byte)) pattern->first_bytes[byte] = true;
                break;
            }
            if (step->kind == STEP_BOTH) machine.todo[count++] = (Todo){ .step = step->second };
            index = step->kind == STEP_JUMP || step->kind == STEP_BOTH ? step->first : index + 1;
        }
    }
    machine_free(&machine);
}

/* The last patterns that were used stay here, so that a loop over a million lines doesn't read its pattern a million times. */
#define KEPT 16
static Pattern *g_kept[KEPT];
static size_t   g_next_kept;

/* The steps of a pattern, or NULL after an error. The result stays in the table: don't free it. */
static const Pattern *need_pattern(Runtime *rt, void *caller, const char *who, int64_t source, bool bytes) {
    if (!rt_is_text(source)) { rt_error(rt, caller, "%s: the pattern has to be a text, like ~r/[0-9]+/", who); return NULL; }
    const char *text = (const char *)(uintptr_t)source;
    size_t length = rt_text_length(text);
    for (size_t i = 0; i < KEPT; i++) {
        const Pattern *kept = g_kept[i];
        if (kept && kept->bytes == bytes && kept->source_length == length && memcmp(kept->source, text, length) == 0) return kept;
    }
    Pattern *made = calloc(1, sizeof(Pattern));
    if (!made) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    made->source = rt_take_memory(length + 1);
    memcpy(made->source, text, length);
    made->source[length] = '\0';
    made->source_length = length;
    made->bytes = bytes;
    made->group_count = 1;
    Reader r = { .made = made, .text = (const unsigned char *)made->source, .length = length };
    while (r.length - r.at >= 4 && memcmp(r.text + r.at, "(?", 2) == 0 && strchr("ims", r.text[r.at + 2]) && r.text[r.at + 2]) {
        size_t end = r.at + 2;
        while (end < length && r.text[end] && strchr("ims", r.text[end])) end++;
        if (end == length || r.text[end] != ')') break;
        for (size_t i = r.at + 2; i < end; i++) *(r.text[i] == 'i' ? &made->any_case : r.text[i] == 'm' ? &made->lines : &made->dot_all) = true;
        r.at = end + 1;
    }
    int tree = read_choice(&r);
    if (!*r.error && more(&r)) fail(&r, "a ) has no ( (\\) is a ) itself)");
    if (!*r.error) { add_steps(&r, tree); add_step(&r, (Step){ .kind = STEP_FOUND }); }
    free(r.nodes);
    if (*r.error) {
        char shown[80], error[sizeof(r.error)];
        snprintf(shown, sizeof(shown), "%.70s%s", made->source, length > 70 ? "..." : "");
        memcpy(error, r.error, sizeof(error));
        pattern_free(made);
        rt_error(rt, caller, "%s: the pattern %s can't be used: %s", who, shown, error);
        return NULL;
    }
    note_first_bytes(made);
    if (g_kept[g_next_kept]) pattern_free(g_kept[g_next_kept]);
    g_kept[g_next_kept] = made;
    g_next_kept = (g_next_kept + 1) % KEPT;
    return made;
}

/* ---------- The builtins ---------- */

/* All matches, or only the first: each has "slots" places in the list. */
typedef struct { size_t *places; size_t count, slots; } Matches;

static bool find_all(Runtime *rt, void *caller, const char *who, int64_t text_word, int64_t pattern_word, bool all, Matches *found) {
    if (!rt_is_text(text_word)) { rt_error(rt, caller, "%s: the first value has to be a text", who); return false; }
    bool bytes = rt_kind_of(text_word) == HANDED_BYTES || rt_kind_of(pattern_word) == HANDED_BYTES;
    const Pattern *pattern = need_pattern(rt, caller, who, pattern_word, bytes);
    if (!pattern) return false;
    const unsigned char *text = (const unsigned char *)(uintptr_t)text_word;
    size_t length = rt_text_length((const char *)text), capacity = 0, at = 0;
    *found = (Matches){ .slots = (size_t)pattern->group_count * 2 };
    Machine machine;
    machine_make(&machine, pattern);
    while (at <= length) {
        if (found->count == capacity) {
            capacity = capacity ? capacity * 2 : 4;
            found->places = grown(found->places, capacity * found->slots * sizeof(size_t));
        }
        size_t *places = found->places + found->count * found->slots;
        if (!find_match(pattern, &machine, text, length, at, places)) break;
        found->count++;
        if (!all) break;
        at = places[1];
        if (places[0] == places[1]) {        /* an empty one: go on behind the next letter, or it would be found forever */
            uint32_t letter;
            at += at < length ? letter_at(text + at, length - at, pattern->bytes, &letter) : 1;
        }
    }
    machine_free(&machine);
    return true;
}

static int64_t part_of(const char *text, size_t from, size_t to) {
    char *copy = rt_take_memory(to - from + 1);
    memcpy(copy, text + from, to - from);
    copy[to - from] = '\0';
    return rt_hand_out_like(text, copy, to - from);
}

/* ["the whole", "first group", ...]. A group that wasn't needed is nil. */
static int64_t match_list(Runtime *rt, const char *text, const size_t *places, size_t slots) {
    int64_t list = rt_list_new();
    for (size_t i = 0; i < slots; i += 2) rt_builtin_list_add(rt, list, places[i] == NO_PLACE || places[i + 1] == NO_PLACE ? 0 : part_of(text, places[i], places[i + 1]));
    return list;
}

/* string_match("born in 1815", ~r/(\d\d)(\d\d)/) is ["1815", "18", "15"], and nil if it isn't there. */
int64_t rt_builtin_string_match(Runtime *rt, int64_t text, int64_t pattern) {
    Matches found;
    if (!find_all(rt, CALLER, "string_match", text, pattern, false, &found)) return 0;
    int64_t list = found.count ? match_list(rt, (const char *)(uintptr_t)text, found.places, found.slots) : 0;
    free(found.places);
    return list;
}

/* string_matches: a list of what string_match gives, for every place. */
int64_t rt_builtin_string_matches(Runtime *rt, int64_t text, int64_t pattern) {
    Matches found;
    if (!find_all(rt, CALLER, "string_matches", text, pattern, true, &found)) return 0;
    int64_t list = rt_list_new();
    for (size_t i = 0; i < found.count; i++) rt_builtin_list_add(rt, list, match_list(rt, (const char *)(uintptr_t)text, found.places + i * found.slots, found.slots));
    free(found.places);
    return list;
}

/* The text between the matches */
int64_t rt_builtin_string_split_match(Runtime *rt, int64_t text, int64_t pattern) {
    Matches found;
    if (!find_all(rt, CALLER, "string_split_match", text, pattern, true, &found)) return 0;
    const char *source = (const char *)(uintptr_t)text;
    size_t length = rt_text_length(source), at = 0;
    int64_t list = rt_list_new();
    for (size_t i = 0; i < found.count; i++) {
        const size_t *places = found.places + i * found.slots;
        if (places[0] == places[1] && (places[0] == 0 || places[0] == length)) continue;   /* an empty match at the edge separates nothing */
        rt_builtin_list_add(rt, list, part_of(source, at, places[0]));
        at = places[1];
    }
    rt_builtin_list_add(rt, list, part_of(source, at, length));
    free(found.places);
    return list;
}

typedef struct { char *text; size_t length, capacity; } Builder;
static void build(Builder *builder, const char *part, size_t length) {
    if (builder->length + length + 1 > builder->capacity) {
        builder->capacity = (builder->length + length + 1) * 2;
        builder->text = grown(builder->text, builder->capacity);
    }
    memcpy(builder->text + builder->length, part, length);
    builder->length += length;
    builder->text[builder->length] = '\0';
}

/* The new text for one match. $1 in it is what the first group found, $0 all of it, and $$ a $. */
static void build_replacement(Builder *builder, const char *new_text, size_t new_length, const char *source, const size_t *places, size_t slots) {
    for (size_t i = 0; i < new_length; i++) {
        if (new_text[i] != '$' || i + 1 == new_length) { build(builder, new_text + i, 1); continue; }
        if (new_text[i + 1] == '$') { build(builder, "$", 1); i++; continue; }
        size_t group = 0, digits = 0;
        while (digits < 2 && i + 1 + digits < new_length && isdigit((unsigned char)new_text[i + 1 + digits])) {
            size_t next = group * 10 + (size_t)(new_text[i + 1 + digits] - '0');
            if (digits && next * 2 >= slots) break;      /* $12 with one group is $1 and a 2 */
            group = next;
            digits++;
        }
        if (!digits || group * 2 >= slots) { build(builder, "$", 1); continue; }
        if (places[group * 2] != NO_PLACE && places[group * 2 + 1] != NO_PLACE) build(builder, source + places[group * 2], places[group * 2 + 1] - places[group * 2]);
        i += digits;
    }
}

/* string_replace_match(text, pattern, new). new is a text, or a function that gets the match as a list and gives the text for it. */
int64_t rt_builtin_string_replace_match(Runtime *rt, int64_t text, int64_t pattern, int64_t replacement) {
    void *caller = CALLER;
    int64_t (*function)(int64_t) = NULL;
    if (!rt_is_text(replacement)) {
        const void *code = rt_need_function(rt, caller, "string_replace_match", replacement, 1);
        if (!code) return 0;
        function = (int64_t (*)(int64_t))(uintptr_t)code;
    }
    Matches found;
    if (!find_all(rt, caller, "string_replace_match", text, pattern, true, &found)) return 0;
    const char *source = (const char *)(uintptr_t)text;
    int64_t made = 0;
    if (function) {
        /* Its answers go in a list first. An error in the function jumps out of here, and then only what belongs to the program is left. So the
         * places are given to the program too, until it's done. */
        rt_hand_out(found.places ? found.places : (found.places = rt_take_memory(1)), HANDED_MEMORY, 0);
        made = rt_list_new();
        for (size_t i = 0; i < found.count; i++) {
            int64_t one = function(match_list(rt, source, found.places + i * found.slots, found.slots));
            if (!rt_is_text(one)) { rt_error(rt, caller, "string_replace_match: the function has to give a text (\"#{x}\" makes one of a number)"); return 0; }
            rt_builtin_list_add(rt, made, one);
        }
        rt_take_back((int64_t)(uintptr_t)found.places);
    }
    Builder builder = { 0 };
    size_t at = 0;
    for (size_t i = 0; i < found.count; i++) {
        const size_t *places = found.places + i * found.slots;
        build(&builder, source + at, places[0] - at);
        const char *new_text = (const char *)(uintptr_t)(function ? rt_builtin_list_get(rt, made, (int64_t)i) : replacement);
        if (function) build(&builder, new_text, rt_text_length(new_text));
        else build_replacement(&builder, new_text, rt_text_length(new_text), source, places, found.slots);
        at = places[1];
    }
    build(&builder, source + at, rt_text_length(source) - at);
    free(found.places);
    if (made) rt_builtin_free(rt, made);     /* the list, and not the texts in it: those are the function's */
    return rt_hand_out_like(source, builder.text, builder.length);
}

/* ---------- Letters and their numbers ---------- */

/* string_letters("café") is 4, where string_length counts 5 bytes. */
int64_t rt_builtin_string_letters(const char *source) {
    const unsigned char *text = (const unsigned char *)source;
    size_t length = rt_text_length(source), count = 0;
    for (size_t at = 0; at < length; count++) { uint32_t letter; at += letter_at(text + at, length - at, false, &letter); }
    return (int64_t)count;
}

/* letter_to_integer("é") is 233, its number in Unicode; -1 for "" and for bytes that are no letter. Only the first letter counts. */
int64_t rt_builtin_letter_to_integer(const char *source) {
    size_t length = rt_text_length(source);
    uint32_t letter;
    if (length == 0) return -1;
    letter_at((const unsigned char *)source, length, false, &letter);
    return letter < 0x200000u ? (int64_t)letter : -1;
}

/* integer_to_letter(233) is "é". The numbers from 0xd800 to 0xdfff aren't letters: UTF-16 uses them for something else. */
int64_t rt_builtin_integer_to_letter(Runtime *rt, int64_t number) {
    if (number < 1 || number > 0x10ffff || (number >= 0xd800 && number <= 0xdfff)) { rt_error(rt, CALLER, "integer_to_letter: no letter has the number %lld", (long long)number); return 0; }
    uint32_t letter = (uint32_t)number;
    char text[5] = "";
    if (letter < 0x80) text[0] = (char)letter;
    else if (letter < 0x800) { text[0] = (char)(0xc0 | letter >> 6); text[1] = (char)(0x80 | (letter & 0x3f)); }
    else if (letter < 0x10000) { text[0] = (char)(0xe0 | letter >> 12); text[1] = (char)(0x80 | (letter >> 6 & 0x3f)); text[2] = (char)(0x80 | (letter & 0x3f)); }
    else { text[0] = (char)(0xf0 | letter >> 18); text[1] = (char)(0x80 | (letter >> 12 & 0x3f)); text[2] = (char)(0x80 | (letter >> 6 & 0x3f)); text[3] = (char)(0x80 | (letter & 0x3f)); }
    return rt_new_text(text);
}

/* ---------- Texts for the web ---------- */

/* url_encode("a b&c") is "a%20b%26c": what can stand in an address, everywhere in it. */
int64_t rt_builtin_url_encode(const char *text) {
    Builder builder = { 0 };
    build(&builder, "", 0);
    for (size_t i = 0, length = rt_text_length(text); i < length; i++) {
        unsigned char byte = (unsigned char)text[i];
        char part[4];
        if ((byte < 0x80 && isalnum(byte)) || (byte && strchr("-._~", byte))) snprintf(part, sizeof(part), "%c", byte);
        else snprintf(part, sizeof(part), "%%%02X", byte);
        build(&builder, part, strlen(part));
    }
    return rt_hand_out(builder.text, HANDED_TEXT, 0);
}

/* The way back. A + is a space, as forms send it. A % without two hex digits stays as it is. */
int64_t rt_builtin_url_decode(const char *text) {
    Builder builder = { 0 };
    build(&builder, "", 0);
    for (size_t i = 0, length = rt_text_length(text); i < length; i++) {
        char byte = text[i] == '+' ? ' ' : text[i];
        if (byte == '%' && length - i > 2 && isxdigit((unsigned char)text[i + 1]) && isxdigit((unsigned char)text[i + 2])) {
            char digits[3] = { text[i + 1], text[i + 2], '\0' };
            byte = (char)strtoul(digits, NULL, 16);
            i += 2;
        }
        build(&builder, &byte, 1);
    }
    return rt_hand_out_read(builder.text, builder.length);
}

/* html_escape("<b>"): text from someone else, so that a web page shows it and doesn't obey it. Also right inside of "..." and '...'. */
int64_t rt_builtin_html_escape(const char *text) {
    Builder builder = { 0 };
    build(&builder, "", 0);
    size_t length = rt_text_length(text);
    for (size_t i = 0; i < length; i++) {
        switch (text[i]) {
            case '&':  build(&builder, "&amp;", 5); break;
            case '<':  build(&builder, "&lt;", 4); break;
            case '>':  build(&builder, "&gt;", 4); break;
            case '"':  build(&builder, "&quot;", 6); break;
            case '\'': build(&builder, "&#39;", 5); break;
            default:   build(&builder, text + i, 1);
        }
    }
    return rt_hand_out_like(text, builder.text, builder.length);
}
