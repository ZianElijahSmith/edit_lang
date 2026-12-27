/* What Tab can add at the prompt: names of functions and variables, words of the language, commands, file names.
 *
 * This file, complete.c, is used by line_editor.c. What they use is declared in prompt.h. */
#include "prompt.h"
#include "builtins.h"

#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* What "offer" needs besides a name. help_each_name can only pass on one address, so it's all in one struct. The typed word has a length,
 * because it's a piece in the middle of the text and has no 0 behind it. */
typedef struct {
    Choices    *choices;
    const char *typed;       /* the word before the cursor */
    size_t      length;
} Offer;

/* Adds a name to the choices if it starts with what was typed. */
/* context is always an Offer. It's void * so that "offer" fits what help_each_name wants to call. The const below is about the Offer
 * itself: the choices that it points to do change. */
static void offer(void *context, const char *name) {
    const Offer *to = context;
    Choices *choices = to->choices;
    if (strncmp(name, to->typed, to->length) != 0) return;
    if (choices->count == choices->capacity) {
        size_t capacity = choices->capacity ? choices->capacity * 2 : 32;
        char **items = realloc(choices->items, capacity * sizeof(char *));
        if (!items) return;
        choices->items = items;
        choices->capacity = capacity;
    }
    choices->items[choices->count++] = copy_string(name);
}

/* Frees the list of choices and every name in it. */
void choices_free(Choices *choices) {
    for (size_t i = 0; i < choices->count; i++) free(choices->items[i]);
    free(choices->items);
    *choices = (Choices){ 0 };
}

/* For qsort: alphabetical. */
/* qsort knows nothing about what it sorts, so it gives the addresses of two items as const void *. An item is a char *, so its address is a
 * char **, here with the const in the middle: the item isn't changed. The * in front then takes the item. */
static int in_order(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Sorts the choices and takes out doubles. After sorting, two that are the same are neighbors. */
static void sort(Choices *choices) {
    if (choices->count == 0) return;
    qsort(choices->items, choices->count, sizeof(char *), in_order);
    size_t kept = 1;
    for (size_t i = 1; i < choices->count; i++) {
        if (strcmp(choices->items[i], choices->items[kept - 1]) == 0) free(choices->items[i]);
        else choices->items[kept++] = choices->items[i];
    }
    choices->count = kept;
}

/* Offers the functions of the program itself. A cell without a tree is only a name that was called before anyone wrote the function. */
static void offer_own_functions(Runtime *rt, Offer *to) {
    for (size_t i = 0; i < rt->cell_count; i++) if (rt->cells[i]->ast) offer(to, rt->cells[i]->name);
}

/* edit's own functions have machine code to look at too: all but the ones that become an instruction where they're used */
static void offer_with_code(void *to, const char *name) {
    if (is_builtin_name(name) && !is_memory_name(name) && !is_byte_swap_name(name)) offer(to, name);
}

/* Is this what stands before a function's name when its machine code is wanted? ":asm " or "inspect_asm(:" */
static bool wants_code(const char *command, const char *text, size_t colon) {
    static const char *const COMMANDS[] = { "asm", "hex", "binary", "all" };
    static const char *const CALLS[] = { "inspect_asm", "inspect_hex", "inspect_binary", "inspect_all", "code_address", "code_length", "read_byte", "peek" };
    for (size_t i = 0; command && i < sizeof(COMMANDS) / sizeof(COMMANDS[0]); i++) if (strcmp(command, COMMANDS[i]) == 0) return true;
    if (command || colon == 0 || text[colon - 1] != '(') return false;
    size_t end = colon - 1, first = end;
    while (first > 0 && (isalnum((unsigned char)text[first - 1]) || text[first - 1] == '_')) first--;
    for (size_t i = 0; i < sizeof(CALLS) / sizeof(CALLS[0]); i++) if (strlen(CALLS[i]) == end - first && strncmp(text + first, CALLS[i], end - first) == 0) return true;
    return false;
}

/* The path typed so far, up to the last slash, and what's in that folder. */
static void offer_files(Offer *to, bool only_code) {
    const char *slash = memrchr(to->typed, '/', to->length);
    size_t folder_length = slash ? (size_t)(slash - to->typed) + 1 : 0;
    /* 4096 is the longest path that Linux takes. The 256 more are for a slash and a name, which has at most 255 bytes. */
    char folder[4096], path[4096 + 256], choice[4096 + 256];
    const char *home = getenv("HOME");
    bool in_home = to->length >= 2 && to->typed[0] == '~' && to->typed[1] == '/' && home;
    int length = snprintf(folder, sizeof(folder), "%s%.*s", in_home ? home : folder_length ? "" : ".",
                          (int)folder_length - in_home, to->typed + in_home);
    if (length < 0 || (size_t)length >= sizeof(folder)) return;
    DIR *files = opendir(folder);
    if (!files) return;
    bool hidden = to->length > folder_length && to->typed[folder_length] == '.';
    for (struct dirent *file; (file = readdir(files));) {
        const char *name = file->d_name, *c = name;
        if (name[0] == '.' && (!hidden || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)) continue;
        while (*c && (unsigned char)*c >= 32 && *c != 127 && *c != '"' && *c != '\\') c++;
        if (*c) continue;   /* it couldn't be typed like that */
        struct stat about;
        snprintf(path, sizeof(path), "%s/%s", folder, name);
        bool is_folder = stat(path, &about) == 0 && S_ISDIR(about.st_mode);
        size_t size = strlen(name);
        if (only_code && !is_folder && !(size > 5 && strcmp(name + size - 5, ".edit") == 0)) continue;
        snprintf(choice, sizeof(choice), "%.*s%s%s", (int)folder_length, to->typed, name, is_folder ? "/" : "");
        offer(to, choice);
    }
    closedir(files);
}

/* These have nothing to do with functions, so there's none to offer after them. */
static bool about_the_computer(const char *command) {
    static const char *const COMMANDS[] = { "clear", "cls", "processes", "process", "ps", "hardware", "locations", "location", "elf" };
    for (size_t i = 0; i < sizeof(COMMANDS) / sizeof(COMMANDS[0]); i++) if (strcmp(COMMANDS[i], command) == 0) return true;
    return false;
}

/* The names used in the text itself: parameters and variables of a function that isn't finished. */
static void offer_words(const char *text, size_t cursor, size_t start, Offer *to) {
    size_t length = strlen(text);
    unsigned char *colors = malloc(length + 1);
    if (!colors) return;
    color_code(text, length, colors);
    for (size_t at = 0; at < length;) {
        size_t first = at;
        while (at < length && (isalnum((unsigned char)text[at]) || text[at] == '_')) at++;
        if (at == first) { at++; continue; }
        if (colors[first] != COLOR_PLAIN || first == start || (first < cursor && at >= cursor) || at - first >= EDIT_MAX_NAME) continue;
        if (first > 0 && (text[first - 1] == ':' || text[first - 1] == '@')) continue;
        char name[EDIT_MAX_NAME];
        snprintf(name, sizeof(name), "%.*s", (int)(at - first), text + first);
        offer(to, name);
    }
    free(colors);
}

/* ":load too": the command, and where its argument starts. 0 if the text doesn't start with a command. */
static size_t find_argument(const char *text, size_t cursor, char *command, size_t size) {
    size_t at = strspn(text, " \t");
    if (text[at] == ':') at++;
    size_t start = at;
    while (at < cursor && (isalnum((unsigned char)text[at]) || text[at] == '_')) at++;
    if (at == start || at >= cursor || !isspace((unsigned char)text[at]) || at - start >= size) return 0;
    snprintf(command, size, "%.*s", (int)(at - start), text + start);
    bool known = false;
    for (size_t i = 0; prompt_command(i); i++) known = known || strcmp(prompt_command(i), command) == 0;
    at += strspn(text + at, " \t");
    return known && at <= cursor ? at : 0;
}

/* What could come at the cursor? It first finds the start of the word there, then looks at what's in front: a command like :help takes other
 * words than code does. */
void find_choices(Runtime *rt, const char *text, size_t cursor, Choices *choices) {
    Offer to = { .choices = choices };
    size_t start = cursor;
    while (start > 0 && (isalnum((unsigned char)text[start - 1]) || text[start - 1] == '_')) start--;
    while (start > 1 && text[start - 1] == '.') {   /* Money.add, with what's in front of the point */
        size_t first = start - 1;
        while (first > 0 && (isalnum((unsigned char)text[first - 1]) || text[first - 1] == '_')) first--;
        if (first == start - 1 || !isupper((unsigned char)text[first])) break;
        start = first;
    }

    char command[EDIT_MAX_NAME];
    size_t argument = find_argument(text, cursor, command, sizeof(command));
    unsigned char *colors = malloc(cursor + 1);
    if (!colors) return;
    size_t quote = color_code(text, cursor, colors);
    bool comment = start > 0 && colors[start - 1] == COLOR_COMMENT;
    free(colors);

    bool a_function = false;   /* the word is one that can be called */
    bool first_word = argument && !strpbrk(text + argument, " \t");
    if (argument && (strcmp(command, "load") == 0 || (strcmp(command, "elf") == 0 && first_word))) {
        start = argument + (text[argument] == '"');
        if (start > cursor) start = cursor;
        to.typed = text + start; to.length = cursor - start;
        offer_files(&to, strcmp(command, "load") == 0);
    } else if (quote < cursor) {
        start = quote + 1;
        to.typed = text + start; to.length = cursor - start;
        offer_files(&to, false);
    } else if (!comment) {
        to.typed = text + start; to.length = cursor - start;
        char before = start > 0 ? text[start - 1] : 0;
        if (argument && start <= argument + 1 && strspn(command, "abcdefghijklmnopqrstuvwxyz_") == strlen(command)) {
            if (strcmp(command, "colors") == 0) { offer(&to, "dark"); offer(&to, "light"); offer(&to, "off"); }
            else if (!about_the_computer(command)) offer_own_functions(rt, &to);
            if (wants_code(command, NULL, 0)) help_each_name(offer_with_code, &to);
            if (strcmp(command, "history") == 0) { offer(&to, "functions"); offer(&to, "variables"); }
            if (strcmp(command, "help") == 0 || strcmp(command, "h") == 0) {
                help_each_name(offer, &to);
                for (size_t i = 0; language_word(i); i++) offer(&to, language_word(i));
                for (size_t i = 0; help_topic(i); i++) offer(&to, help_topic(i));
                offer(&to, "all");
            }
        } else if (before == ':') {
            static const char *const MODES[] = { "read", "write", "append", "read_write", "start", "current", "end" };
            if (start - 1 == strspn(text, " \t")) for (size_t i = 0; prompt_command(i); i++) offer(&to, prompt_command(i));
            else if (wants_code(NULL, text, start - 1)) help_each_name(offer_with_code, &to);
            else for (size_t i = 0; i < sizeof(MODES) / sizeof(MODES[0]); i++) offer(&to, MODES[i]);
            offer_own_functions(rt, &to);
        } else if (before == '@') {
            for (size_t i = 0; i < rt->attr_count; i++) offer(&to, rt->attrs[i]->name);
        } else if (to.length > 0 && !isdigit((unsigned char)*to.typed)) {
            a_function = true;
            help_each_name(offer, &to);
            offer_own_functions(rt, &to);
            for (size_t i = 0; language_word(i); i++) offer(&to, language_word(i));
            for (size_t i = 0; i < rt->variable_count; i++) offer(&to, rt->variables[i]->name);
            offer_words(text, cursor, start, &to);
        }
    }
    choices->start = start;
    sort(choices);

    if (a_function && choices->count == 1 && strlen(choices->items[0]) == to.length) {
        const char *name = choices->items[0];
        const CodeCell *cell = rt_find_cell_by_name(rt, name);
        if (cell && cell->ast) describe_call(cell, choices->note, sizeof(choices->note));
        else if (is_builtin_name(name) || is_special_name(name)) help_describe(name, choices->note, sizeof(choices->note));
    }
}
