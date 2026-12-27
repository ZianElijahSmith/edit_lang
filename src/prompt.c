/* The prompt: reads a line or a block, runs it, shows what came of it, and keeps going whatever happened.
 *
 * This file, prompt.c, is used by complete.c, library.c, main.c and trace.c. What they use is declared in edit.h and prompt.h. */
#include "own_code.h"
#include "prompt.h"
#include "builtins.h"

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static size_t g_number = 0;   /* of the input that's running, at a terminal; 0: a pipe, or a terminal without cursor keys */
static Runtime *g_debug_rt = NULL;   /* so show_error can keep the message for __debug__ */

/* An error at the prompt. It's also kept in __debug__. */
static void show_error(const char *message) {
    fflush(stdout);
    fprintf(stderr, "%serror: %s%s\n", error_color(), message, error_color_end());
    if (g_debug_rt) rt_set_debug(g_debug_rt, message);
}

/* What edit_lang says itself, next to what the program shows. */
__attribute__((format(printf, 1, 2)))
/* A remark from edit, in another color than what the program prints. */
static void show_info(const char *format, ...) {
    va_list values;
    va_start(values, format);
    fputs(color(COLOR_INFO), stdout);
    vprintf(format, values);
    printf("%s\n", color_end());
    va_end(values);
}

/* What the program wrote may have ended in the middle of a line. */
static void start_new_line(void) {
    if (rt_line_open()) rt_builtin_write_string(NULL, "\n");
}

/* ---------- Commands ---------- */

typedef enum { COMMAND_FUNCTIONS, COMMAND_VARIABLES, COMMAND_BUILTINS, COMMAND_HELP, COMMAND_QUIT, COMMAND_LOAD,
               COMMAND_SOURCE, COMMAND_ASM, COMMAND_HEX, COMMAND_BINARY, COMMAND_ALL, COMMAND_HISTORY, COMMAND_REVERT,
               COMMAND_COLORS, COMMAND_PROCESSES, COMMAND_HARDWARE, COMMAND_LOCATIONS, COMMAND_ELF,
               COMMAND_TRACE, COMMAND_UNTRACE, COMMAND_CLEAR } Command;

/* The first one of each kind is its name. The others are what people try, too. */
/* The struct has no name, because nothing else needs one: this table is the only one of its kind. */
static const struct { const char *name; Command command; } COMMANDS[] = {
    { "functions", COMMAND_FUNCTIONS }, { "function", COMMAND_FUNCTIONS },
    { "variables", COMMAND_VARIABLES }, { "variable", COMMAND_VARIABLES },
    { "builtins", COMMAND_BUILTINS }, { "builtin", COMMAND_BUILTINS },
    { "help", COMMAND_HELP }, { "h", COMMAND_HELP },
    { "quit", COMMAND_QUIT }, { "exit", COMMAND_QUIT }, { "q", COMMAND_QUIT },
    { "load", COMMAND_LOAD },
    { "source", COMMAND_SOURCE }, { "ast", COMMAND_SOURCE }, { "inspect_ast", COMMAND_SOURCE },
    { "asm", COMMAND_ASM }, { "inspect_asm", COMMAND_ASM },
    { "hex", COMMAND_HEX }, { "inspect_hex", COMMAND_HEX },
    { "binary", COMMAND_BINARY }, { "inspect_binary", COMMAND_BINARY },
    { "all", COMMAND_ALL }, { "inspect_all", COMMAND_ALL },
    { "history", COMMAND_HISTORY }, { "versions", COMMAND_HISTORY },
    { "revert", COMMAND_REVERT },
    { "colors", COMMAND_COLORS }, { "color", COMMAND_COLORS },
    { "processes", COMMAND_PROCESSES }, { "process", COMMAND_PROCESSES }, { "ps", COMMAND_PROCESSES },
    { "hardware", COMMAND_HARDWARE },
    { "locations", COMMAND_LOCATIONS }, { "location", COMMAND_LOCATIONS },
    { "elf", COMMAND_ELF },
    { "trace", COMMAND_TRACE }, { "untrace", COMMAND_UNTRACE },
    { "clear", COMMAND_CLEAR }, { "cls", COMMAND_CLEAR },
};
#define COMMAND_COUNT (sizeof(COMMANDS) / sizeof(COMMANDS[0]))

/* Every command at the prompt, one by one, for Tab. */
const char *prompt_command(size_t index) { return index < COMMAND_COUNT ? COMMANDS[index].name : NULL; }

/* The command with this name. */
static bool find_command(const char *word, Command *command) {
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        if (strcmp(COMMANDS[i].name, word) == 0) { *command = COMMANDS[i].command; return true; }
    }
    return false;
}

/* Its full name: h and help are the same command. */
static const char *command_name(Command command) {
    for (size_t i = 0; i < COMMAND_COUNT; i++) if (COMMANDS[i].command == command) return COMMANDS[i].name;
    return "help";
}

/* Cuts off spaces at the end. */
static void trim_end(char *text) {
    size_t length = strlen(text);
    while (length > 0 && isspace((unsigned char)text[length - 1])) text[--length] = '\0';
}

/* Takes the first word out of line: "asm" from ":asm add". rest is what follows it. */
/* char **rest: the answer is a place in "line", and not a copy. The commands cut their argument into pieces there, so it isn't const. */
static bool take_word(char *line, char *word, size_t size, char **rest) {
    size_t length = 0;
    while (isalnum((unsigned char)line[length]) || line[length] == '_') length++;
    if (length == 0 || length >= size) return false;
    memcpy(word, line, length);
    word[length] = '\0';
    *rest = line + length;
    return true;
}

/* One word that could name a function or a file: add, :add, add/2, "tools.edit", ../tools.edit */
static bool is_plain_name(const char *text) {
    if (!isalpha((unsigned char)text[0]) && !strchr("_:./~\"", text[0])) return false;
    return text[strcspn(text, " \t()|=,")] == '\0';
}

/* add from add, :add, "add", add(x, y) and add() */
static char *plain_name(char *text) {
    if (*text == '"') {
        text++;
        text[strcspn(text, "\"")] = '\0';
    }
    if (*text == ':') text++;
    text[strcspn(text, "( \t")] = '\0';
    return text;
}

/* :history functions */
static void list_functions(Runtime *rt) {
    int count = 0;
    for (size_t i = 0; i < rt->cell_count; i++) {
        CodeCell *cell = rt->cells[i];
        if (!cell->ast) continue;
        char who[EDIT_MAX_NAME + 16];
        snprintf(who, sizeof(who), "%s/%d", cell->name, cell->arity);
        /* The casts are for printf, which can't see types and believes its format. %llu means unsigned long long, and uint64_t is another
         * type of the same size on 64-bit Linux (unsigned long). %p means void *. */
        printf("  %-20s %sv%-4llu (%zu older) %5zu bytes @ %p%s%s\n",
               who, color(COLOR_INFO), (unsigned long long)cell->version, cell->history_count, cell->code_length, (void *)cell->code,
               cell->raw_patched ? " [raw-patched]" : "", color_end());
        count++;
    }
    if (count == 0) show_info("(no functions of yours yet: def add(x, y) do: x + y makes one. :functions lists edit's own)");
}

/* "a text\n", cut off when it's long, unless it has to be whole. The bytes that aren't letters are written \xNN. */
static void show_text(const char *text, bool whole) {
    printf("%s\"", color(COLOR_STRING));
    size_t shown = 0;
    for (; *text && (whole || shown < 60); text++) {
        /* Without a sign: as char, the bytes of "é" would be negative on x86-64, so smaller than 32, and be shown as \xNN. */
        unsigned char c = (unsigned char)*text;
        if (c == '\n')                   fputs("\\n", stdout);
        else if (c == '\t')              fputs("\\t", stdout);
        else if (c == '"' || c == '\\')  printf("\\%c", c);
        else if (c < 32 || c == 127)     printf("\\x%02x", c);
        else                             putchar(c);
        if ((c & 0xc0) != 0x80) shown++;
        if (!whole && shown == 60) while (((unsigned char)text[1] & 0xc0) == 0x80) putchar(*++text);   /* the rest of this letter */
    }
    printf("%s%s", *text ? "\"..." : "\"", color_end());
}

/* <<72, 105>>  "Hi": the bytes, and the text if that's what they are */
static void show_bytes(const char *bytes, size_t length, bool whole) {
    bool text = length > 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)bytes[i];
        if (c >= 127 || (c < 32 && c != '\n' && c != '\t')) text = false;
    }
    fputs("<<", stdout);
    for (size_t i = 0; i < length && (whole || i < 16); i++) printf("%s%s%u%s", i ? ", " : "", color(COLOR_NUMBER), (unsigned char)bytes[i], color_end());
    if (!whole && length > 16) printf(", ...>>  (%zu bytes)", length);
    else fputs(">>", stdout);
    if (text && bytes[length] == '\0') { fputs("  ", stdout); show_text(bytes, whole); }
}

#define SHOWN_ITEMS 20    /* of a list or map at the prompt; print_value shows all of them */
#define SHOWN_LEVELS 8    /* lists in lists. A list can hold itself, so there has to be an end */

/* What show_item has to know, and the count that it keeps from one item to the next. rt_visit_collection passes it on as a void *. */
typedef struct { bool whole, map; size_t count; int level; } Shown;

static void show_part(int64_t value, bool whole, int level);

/* func x -> x + n end  (n = 5) */
static void show_captured(const char *name, int64_t value, size_t index) {
    printf("%s%s = ", index == 0 ? "  (" : ", ", name);
    if (rt_func_cell(value)) fputs("a func", stdout);
    else show_part(value, false, SHOWN_LEVELS);
}

/* One item of a list or map. Only the first ones, unless all are wanted. */
static void show_item(void *context, int64_t key, int64_t value) {
    Shown *shown = context;
    if (!shown->whole && shown->count >= SHOWN_ITEMS) return;
    if (shown->count++ > 0) fputs(", ", stdout);
    if (shown->map) {
        show_part(key, shown->whole, shown->level);
        fputs(" => ", stdout);
    }
    show_part(value, shown->whole, shown->level);
}

/* Nothing in a word says that it's a decimal. But as a whole number, a decimal of an everyday size is about 4 or -5
 * billion times a billion, which hardly ever is what's meant. */

/* Shows any value, and calls itself for what's in it. "level" keeps a list that contains itself from going on forever. */
static void show_part(int64_t value, bool whole, int level) {
    HandedKind kind = rt_kind_of(value);
    const char *text = rt_known_text(value);
    size_t length;
    if (text) show_text(text, whole);
    /* A word becomes an address by way of uintptr_t: first a number of the size of an address, then the address. */
    else if (rt_known_bytes(value, &length)) show_bytes((const char *)(uintptr_t)value, length, whole);
    else if (kind == HANDED_LIST || kind == HANDED_MAP) {
        bool map = kind == HANDED_MAP;
        fputs(map ? "%{" : "[", stdout);
        Shown shown = { .whole = whole, .map = map, .level = level + 1 };
        if (level >= SHOWN_LEVELS) fputs("...", stdout);
        else rt_visit_collection(value, show_item, &shown);
        size_t count = rt_collection_count(value);
        if (level < SHOWN_LEVELS && shown.count < count) printf(", ...%s  (%zu items)", map ? "}" : "]", count);
        else fputs(map ? "}" : "]", stdout);
    }
    else if (kind == HANDED_FUNCTION) {
        rt_show_func(value, whole, stdout, whole || level == 0 ? show_captured : NULL);
        if ((whole || level == 0) && rt_func_cell(value)->ast->captures.count > 0) putchar(')');
    }
    else {
        printf("%s%lld%s", color(COLOR_NUMBER), (long long)value, color_end());
        if (!whole && looks_like_float(value)) {   /* [1.5] at the prompt */
            char text[40];
            float_to_text(float_of(value), text, sizeof(text));
            printf(" %s(%s)%s", color(COLOR_INFO), text, color_end());
        }
    }
}

/* What print_value and the Out line show. */
void show_value(int64_t value, bool whole) { show_part(value, whole, 0); }

/* Is there more to see at this address than a number? */
static bool has_contents(int64_t value) {
    HandedKind kind = rt_kind_of(value);
    return rt_known_text(value) || kind == HANDED_BYTES || kind == HANDED_LIST || kind == HANDED_MAP || kind == HANDED_FUNCTION;
}

/* "5", or "94705781874736  "hello"" when that's the address of something edit made */
static void show_word(int64_t value) {
    printf("%s%lld%s", color(COLOR_NUMBER), (long long)value, color_end());
    if (has_contents(value)) {
        fputs("  ", stdout);
        show_value(value, false);
    } else if (looks_like_float(value)) {
        char text[40];
        float_to_text(float_of(value), text, sizeof(text));
        printf("  %s(as a decimal: %s)%s", color(COLOR_INFO), text, color_end());
    }
    putchar('\n');
}

/* :history variables */
static void list_variables(Runtime *rt) {
    for (size_t i = 0; i < rt->variable_count; i++) {
        printf("  %s = ", rt->variables[i]->name);
        show_word(rt->variables[i]->value);
    }
    for (size_t i = 0; i < rt->attr_count; i++) {
        printf("  %s@%s%s = ", color(COLOR_ATTRIBUTE), rt->attrs[i]->name, color_end());
        show_word(rt->attrs[i]->table[1]);
    }
    if (rt->variable_count == 0 && rt->attr_count == 0) show_info("(no variables yet: x = 5 makes one)");
}

/* After a def at the prompt: is it new, or a new version of one that was there? */
static void show_replaced(Runtime *rt, const char *name, int arity, bool existed) {
    const CodeCell *cell = rt_find_cell(rt, name, arity);
    if (!cell) return;
    if (!existed) {
        char call[160];
        describe_call(cell, call, sizeof(call));
        show_info("%s is defined", call);
        return;
    }
    char who[EDIT_MAX_NAME + 16];
    snprintf(who, sizeof(who), "%s", name);
    for (size_t i = 0; i < rt->cell_count; i++) {
        if (rt->cells[i] != cell && rt->cells[i]->ast && strcmp(rt->cells[i]->name, name) == 0) snprintf(who, sizeof(who), "%s/%d", name, arity);
    }
    show_info("%s is now version %llu (:revert %s goes back)", who, (unsigned long long)cell->version, who);
}

/* After exit(5) at the prompt: says so, and goes on. */
bool show_exit(Runtime *rt) {
    if (!rt->exited) return false;
    rt->exited = false;
    start_new_line();
    show_info("(exit(%d) ended the program, but not the prompt. Its functions are still here, and :quit leaves)", rt->exit_code);
    return true;
}

/* :help and :help NAME */
static void show_help(Runtime *rt, char *argument) {
    if (!*argument) { help_show(); return; }
    char *name = argument;
    if (*name == ':') name++;
    if (*name && !ispunct((unsigned char)*name)) name = plain_name(name);
    if (help_show_topic(rt, name)) return;
    Command command;
    if (find_command(name, &command)) {
        if (command == COMMAND_HELP || !help_show_command(command_name(command))) help_show();
        return;
    }
    char hint[256], message[400];
    hint_for_variable(rt, name, true, hint, sizeof(hint));
    snprintf(message, sizeof(message), "there's no help about %.80s%s", name, *hint ? hint : " (:help all lists everything)");
    show_error(message);
}

/* :load FILE */
static void load(Runtime *rt, char *path) {
    if (*path == '"') { path++; path[strcspn(path, "\"")] = '\0'; }
    if (!*path) { show_error("which file? For example :load tools.edit"); return; }
    char full[4096], error[512];
    const char *home = getenv("HOME");
    bool in_home = path[0] == '~' && path[1] == '/' && home;
    snprintf(full, sizeof(full), "%s%s", in_home ? home : "", in_home ? path + 1 : path);
    int before = 0, after = 0;
    for (size_t i = 0; i < rt->cell_count; i++) before += rt->cells[i]->ast != NULL;
    bool ok = rt_run_file(rt, full, false, NULL, error, sizeof(error));
    start_new_line();
    if (!ok && show_exit(rt)) return;
    if (!ok) {
        fflush(stdout);
        char message[sizeof(full) + sizeof(error) + 2];
        snprintf(message, sizeof(message), "%s: %s", full, error);
        show_error(message);
        return;
    }
    for (size_t i = 0; i < rt->cell_count; i++) after += rt->cells[i]->ast != NULL;
    if (after > before) show_info("loaded %s (%d new function%s: :history functions lists them)", full, after - before, after - before == 1 ? "" : "s");
    else show_info("loaded %s", full);
}

/* ":history" alone: what there is to choose from */
static void offer_histories(Runtime *rt) {
    int functions = 0;
    for (size_t i = 0; i < rt->cell_count; i++) functions += rt->cells[i]->ast != NULL;
    size_t variables = rt->variable_count + rt->attr_count;
    const char *start = color(COLOR_COMMAND), *end = color_end();
    printf("  %s:history%s functions   the functions you made (%d)\n", start, end, functions);
    printf("  %s:history%s variables   your variables and @attributes (%zu)\n", start, end, variables);
    printf("  %s:history%s NAME        all versions of one function\n", start, end);
}

/* A function of yours with one of these names: ":history :functions" */
static bool run_history(Runtime *rt, const char *argument) {
    if (!*argument) offer_histories(rt);
    else if (strcmp(argument, "functions") == 0 || strcmp(argument, "function") == 0) list_functions(rt);
    else if (strcmp(argument, "variables") == 0 || strcmp(argument, "variable") == 0) list_variables(rt);
    else return false;
    return true;
}

/* The commands that take the name of a function, like :source f. */
static void run_function_command(Runtime *rt, Command command, char *argument) {
    char error[512];
    if (command == COMMAND_HISTORY && run_history(rt, argument)) return;
    if (!*argument) {
        size_t used = (size_t)snprintf(error, sizeof(error), "which function? For example :%s ", command_name(command));
        int count = 0;
        for (size_t i = 0; i < rt->cell_count && used < sizeof(error) - 100; i++) {
            const CodeCell *cell = rt->cells[i];
            if (!cell->ast) continue;
            if (count == 0) used += (size_t)snprintf(error + used, sizeof(error) - used, "%s", cell->name);
            if (count == 1) used += (size_t)snprintf(error + used, sizeof(error) - used, " (:history functions lists yours)");
            count++;
        }
        if (count == 0) snprintf(error + used, sizeof(error) - used, "add, after def add(x, y) do: x + y");
        show_error(error);
        return;
    }
    char *name = plain_name(argument);
    const TopVariable *variable = rt_find_cell_by_name(rt, name) ? NULL : rt_find_variable(rt, name);
    /* A func has no name. Its value is the address of its machine code, and the functions below take that in place of a name
     * (rt_resolve_cell finds out which of the two it is). So from here on "name" may not be a text, although its type says so. */
    if (variable && rt_func_cell(variable->value)) name = (char *)(uintptr_t)variable->value;   /* f = func x -> x end, and :source f */
    OwnCode own;
    char why[320];
    bool shows_code = command == COMMAND_ASM || command == COMMAND_HEX || command == COMMAND_BINARY || command == COMMAND_ALL;
    bool is_own = shows_code && own_code_find(name, &own, why, sizeof(why)) != OWN_NOT;   /* :asm print */
    CodeCell *cell = is_own ? NULL : rt_resolve_cell(rt, name, NULL, error, sizeof(error));
    if (!cell && !is_own) {
        size_t used = strlen(error);
        if (!strchr(error, '(')) snprintf(error + used, sizeof(error) - used, " (:history functions lists yours)");
        show_error(error);
        return;
    }
    switch (command) {
        case COMMAND_SOURCE:  rt_builtin_inspect_ast(rt, name); break;
        case COMMAND_TRACE:
        case COMMAND_UNTRACE:
            if (cell->ast->is_func) { show_error("only a function with a name of its own (def) can be traced"); break; }
            if (command == COMMAND_TRACE) rt_builtin_trace(rt, name); else rt_builtin_untrace(rt, name);
            if (command == COMMAND_TRACE) show_info("each call of %s is shown from now on (:untrace %s stops that)", name, name);
            else show_info("%s isn't traced any more", name);
            break;
        case COMMAND_ASM:     rt_builtin_inspect_asm(rt, name); break;
        case COMMAND_HEX:     rt_builtin_inspect_hex(rt, name); break;
        case COMMAND_BINARY:  rt_builtin_inspect_binary(rt, name); break;
        case COMMAND_ALL:     rt_builtin_inspect_all(rt, name); break;
        case COMMAND_HISTORY: rt_print_history(rt, name); break;
        default:
            if (!rt_revert_cell(rt, name, error, sizeof(error))) show_error(error);
            else show_info("reverted %s/%d to v%llu", cell->name, cell->arity, (unsigned long long)cell->version);
            break;
    }
}

/* A command that doesn't exist, with the closest one that does. */
static void unknown_command(Runtime *rt, const char *word) {
    char hint[256] = "", message[400];
    size_t length = strlen(word);
    Closest closest = { .wanted = word };
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        if (length >= 2 && strncmp(COMMANDS[i].name, word, length) == 0) {
            snprintf(closest.name, sizeof(closest.name), "%s", COMMANDS[i].name);   /* :func, :bin */
            closest.distance = 0;
            break;
        }
        closest_offer(&closest, COMMANDS[i].name);
    }
    if (rt_find_cell_by_name(rt, word) || is_builtin_name(word)) {
        hint_for_variable(rt, word, true, hint, sizeof(hint));
        char *rest = strstr(hint, " calls it, and :");   /* ", and :print is its name" would only confuse here */
        if (rest) strcpy(rest, ")");
    }
    else if (closest.name[0]) snprintf(hint, sizeof(hint), " (did you mean :%s?)", closest.name);
    snprintf(message, sizeof(message), "unknown command :%s%s", word, *hint ? hint : " (try :help)");
    show_error(message);
}

/* :colors dark, light or off */
static void choose_colors(const char *theme) {
    if (g_number == 0) show_error("only a terminal has colors");
    else if (!colors_choose(*theme ? theme : "?")) show_error("which colors? :colors dark, :colors light or :colors off");
}

/* :processes */
static void show_running(const char *search) {
    char error[256];
    if (!show_processes(search, error, sizeof(error))) show_error(error);
}

/* ":elf /bin/ls main", also with quotes around the path */
static void show_file(char *argument) {
    char full[4096], error[600];
    bool quoted = *argument == '"';
    /* A bool in a sum is 0 or 1, so this goes past the quote if there is one. */
    char *path = argument + quoted, *what = path + strcspn(path, quoted ? "\"" : " \t");
    if (*what) *what++ = '\0';
    what += strspn(what, " \t");
    if (!*path) { show_error("which file? For example :elf /bin/ls, or :elf ls"); return; }
    const char *home = getenv("HOME");
    bool in_home = path[0] == '~' && path[1] == '/' && home;
    snprintf(full, sizeof(full), "%s%s", in_home ? home : "", in_home ? path + 1 : path);
    if (!show_elf(full, what, error, sizeof(error))) show_error(error);
}

/* The cursor to the top, then the window empty, then the lines that were scrolled out of it. (Ctrl+L keeps those.) */
static void clear_window(void) {
    const char *terminal = getenv("TERM");
    if (!isatty(STDOUT_FILENO) || !terminal || strcmp(terminal, "dumb") == 0) { show_error("only a terminal can be cleared"); return; }
    fputs("\x1b[H\x1b[2J\x1b[3J", stdout);
    fflush(stdout);
}

/* "line" is a copy of what was typed, because it's cut into pieces with zeros. "argument" is a place in that copy, so it isn't freed, and
 * it's gone when line is. "word" is an array of its own: "line" keeps the word too, but without a 0 behind it. */
typedef struct {
    char    *line;       /* the caller frees it */
    char     word[EDIT_MAX_NAME];
    bool     known;      /* or else ":word" isn't a command there is */
    Command  command;
    char    *argument;
} CommandLine;

/* "()", also as "( )", "();" or "()  # a comment" */
static bool is_empty_call(const char *text) {
    if (*text++ != '(') return false;
    text += strspn(text, " \t");
    if (*text++ != ')') return false;
    text += strspn(text, " \t;");
    return *text == '\0' || *text == '#';
}

/* What can stand after a command without a colon: a name, and for "processes" also 1234 or signal-desktop */
static bool is_argument(const CommandLine *line, const char *text) {
    if (is_plain_name(text)) return true;
    return line->known && line->command == COMMAND_PROCESSES && isalnum((unsigned char)*text) &&
           text[strspn(text, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")] == '\0';
}

/* ":asm add" is a command. So is "asm add", because no code looks like that, and "functions", unless there's a
 * variable with that name. "source(:add)" is code: source is a builtin. */
static bool read_command(Runtime *rt, const char *input, CommandLine *out) {
    *out = (CommandLine){ .command = COMMAND_HELP, .line = copy_string(input + strspn(input, " \t")) };
    char *line = out->line, *rest = NULL;
    trim_end(line);
    if (strchr(line, '\n')) return false;
    bool colon = line[0] == ':';

    if (strcmp(line, "?") == 0 || strcmp(line, ":?") == 0) {
        out->known = true;
        out->argument = line + strlen(line);
        return true;
    }
    if (!take_word(line + colon, out->word, sizeof(out->word), &rest)) return false;
    out->known = find_command(out->word, &out->command);
    bool apart = isspace((unsigned char)*rest);
    rest += strspn(rest, " \t");

    if (is_empty_call(rest)) {   /* quit() */
        const CodeCell *own = rt_find_cell_by_name(rt, out->word);
        if (!out->known || (own && own->ast)) return false;
        *rest = '\0';
    } else if (*rest == '(' && !apart) {   /* help(print), load("tools.edit") */
        size_t length = strlen(rest);
        const CodeCell *own = rt_find_cell_by_name(rt, out->word);
        if (!out->known || (own && own->ast) || rest[length - 1] != ')') return false;
        rest[length - 1] = '\0';
        rest++;
        if (*rest && (is_builtin_name(out->word) || !is_argument(out, rest))) return false;
    } else if (colon) {
        if (!out->known && *rest && !isalnum((unsigned char)*rest)) return false;   /* :add |> code_length() */
    } else if (!out->known || strlen(out->word) == 1 || rt_find_variable(rt, out->word) || (*rest && (!apart || !is_argument(out, rest)))) {
        return false;
    }
    out->argument = rest;
    return true;
}

typedef enum { NOT_A_COMMAND, COMMAND_DONE, COMMAND_LEAVE } CommandResult;

/* Runs a line that starts with a colon. If it isn't a command it's code, because :name is also a value. */
static CommandResult run_command(Runtime *rt, const char *input) {
    CommandLine line;
    CommandResult result = NOT_A_COMMAND;
    if (read_command(rt, input, &line)) {
        result = COMMAND_DONE;
        if (!line.known) unknown_command(rt, line.word);
        else switch (line.command) {
            case COMMAND_FUNCTIONS: help_show_functions(); break;
            case COMMAND_VARIABLES: help_show_special_names(rt); break;
            case COMMAND_BUILTINS:  help_show_builtins(rt); break;
            case COMMAND_HELP:      show_help(rt, line.argument); break;
            case COMMAND_LOAD:      load(rt, line.argument); break;
            case COMMAND_COLORS:    choose_colors(line.argument); break;
            case COMMAND_PROCESSES: show_running(line.argument); break;
            case COMMAND_HARDWARE:  show_hardware(); break;
            case COMMAND_LOCATIONS: show_locations(); break;
            case COMMAND_ELF:       show_file(line.argument); break;
            case COMMAND_CLEAR:     clear_window(); break;
            case COMMAND_QUIT:      result = COMMAND_LEAVE; break;
            default:                run_function_command(rt, line.command, line.argument); break;
        }
    }
    free(line.line);
    return result;
}

/* For the colors while typing: the bytes of the command at the start, or 0. */
static size_t command_length(Runtime *rt, const char *text) {
    CommandLine line;
    size_t length = 0;
    if (read_command(rt, text, &line) && line.known) {
        length = strspn(text, " \t");
        length += strcspn(text + length, " \t\n(");
    }
    free(line.line);
    return length;
}

/* ---------- Code ---------- */

/* These are called for what they show, so their value would only be in the way. */
static bool only_shows(const char *name) {
    return strncmp(name, "print", 5) == 0 || strncmp(name, "inspect_", 8) == 0 || strcmp(name, "hex_dump") == 0 ||
           strcmp(name, "write_string") == 0;
}

/* Shows what came out of a line, as Out[5]: ... */
static void show_result(Runtime *rt, const Expr *last, int64_t value) {
    if (last->kind == EXPR_WHILE || last->kind == EXPR_FOR) return;   /* always 0 */
    if (last->kind == EXPR_ALTER) {
        show_replaced(rt, last->as.alter_expr.target_name, last->as.alter_expr.param_count, value > 1);
        return;
    }
    if (last->kind == EXPR_CALL && is_builtin_name(last->as.call.callee) && only_shows(last->as.call.callee)) {
        if (strcmp(last->as.call.callee, "print") == 0 && has_contents(value)) {
            fputs("(that's the address of ", stdout);
            show_value(value, false);
            printf(": %s shows the %s)\n", rt_known_text(value) ? "print_string" : "print_value",
                   rt_known_text(value) ? "text" : rt_kind_of(value) == HANDED_LIST ? "list" : rt_kind_of(value) == HANDED_MAP ? "map" :
                   rt_kind_of(value) == HANDED_FUNCTION ? "function" : "bytes");
        }
        return;
    }
    if (g_number > 0) printf("%sOut[%zu]:%s ", color(COLOR_RESULT), g_number, color_end());
    else fputs("=> ", stdout);
    if (expr_is_float(last)) {
        char text[40];
        float_to_text(float_of(value), text, sizeof(text));
        printf("%s%s%s\n", color(COLOR_NUMBER), text, color_end());
        return;
    }
    show_word(value);
}

/* Runs what was typed. */
static void run_code(Runtime *rt, const char *source) {
    char error[512];
    Program program;
    if (!rt->syntax->parse(source, &program, error, sizeof(error))) { show_error(error); return; }

    size_t count = program.def_count;
    /* The names are copied: running the program hands its tree over to the cells, and what "program" pointed to may be gone afterwards. */
    struct { char name[EDIT_MAX_NAME]; int arity; bool existed; } *defined = calloc(count + 1, sizeof(*defined));
    for (size_t i = 0; i < count && defined; i++) {
        const FnDef *fn = program.defs[i];
        const CodeCell *cell = rt_find_cell(rt, fn->name, fn->param_count);
        snprintf(defined[i].name, sizeof(defined[i].name), "%s", fn->name);
        defined[i].arity = fn->param_count;
        defined[i].existed = cell && cell->ast;
    }

    /* Only functions: a main() isn't run each time another function is typed. */
    bool runs = program.top_stmts.count > 0;
    int64_t value = 0;
    bool ok = runs ? rt_run_program(rt, &program, &value, error, sizeof(error)) : rt_define_functions(rt, &program, error, sizeof(error));
    start_new_line();
    if (!ok && show_exit(rt)) {
        /* it has said everything */
    } else if (!ok) {
        if (strncmp(error, "interrupted", 11) == 0 && isatty(STDIN_FILENO)) putchar('\n');   /* after the terminal's ^C */
        show_error(error);
    } else {
        for (size_t i = 0; i < count && defined; i++) show_replaced(rt, defined[i].name, defined[i].arity, defined[i].existed);
        if (runs) show_result(rt, program.top_stmts.items[program.top_stmts.count - 1], value);
    }
    free(defined);
    program_free(&program);
}

/* ---------- Reading ---------- */

/* edit_lang itself crashed: leave the terminal usable, and say what may have happened. */
static void dying(int signal_number) {
    /* An array and not a pointer, so that sizeof gives the length of the text (and the 0, so - 1). In a handler for a crash, only a few
     * functions are safe to call. write is one of them, and printf isn't. */
    static const char message[] = "\nedit: edit_lang's own memory is damaged, so it can't go on. Storing outside of allocated memory can do that.\n";
    line_editor_restore();
    ssize_t ignored = write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)ignored;
    (void)signal_number;
}

/* edit was stopped from outside: puts the terminal back, then ends the usual way. */
static void stopped(int signal_number) {
    line_editor_restore();
    signal(signal_number, SIG_DFL);
    raise(signal_number);
}

/* A command in the middle of a block is only a line of it. */
static bool is_lost_command(const char *line) {
    char word[EDIT_MAX_NAME], *rest, *copy = copy_string(line + strspn(line, " \t"));
    Command command;
    bool lost = copy[0] == ':' && take_word(copy + 1, word, sizeof(word), &rest) && find_command(word, &command);
    free(copy);
    return lost;
}
#define LOST_COMMAND "that's now a line of the unfinished code above. Ctrl+C drops all of it"

/* Whether Enter runs this, or starts a new line. */
static bool finished(Runtime *rt, const char *text, char *note, size_t size) {
    if (rt->syntax->incomplete_depth(text) <= 0) return true;
    CommandLine line;
    bool command = read_command(rt, text, &line);
    free(line.line);
    if (command) return true;
    const char *last = strrchr(text, '\n');
    if (last && is_lost_command(last + 1)) snprintf(note, size, LOST_COMMAND);
    return false;
}

/* One line, without its end, from a pipe or a terminal the line editor can't use ("interactive"). */
static LineResult read_line(const char *prompt, bool interactive, char **line) {
    if (interactive) {
        fputs(prompt, stdout);
        fflush(stdout);
        /* a Ctrl+C just before the read wouldn't wake it up, so look for one now and then */
        struct pollfd terminal = { .fd = STDIN_FILENO, .events = POLLIN };
        while (poll(&terminal, 1, 100) <= 0) {
            if (rt_take_interrupt()) { putchar('\n'); *line = NULL; return LINE_CANCELLED; }
        }
    }
    size_t capacity = 0;
    *line = NULL;
    errno = 0;
    ssize_t length = getline(line, &capacity, stdin);
    if (length >= 0) {
        if (length > 0 && (*line)[length - 1] == '\n') (*line)[length - 1] = '\0';
        return LINE_READ;
    }
    free(*line);
    *line = NULL;
    if (interactive && errno == EINTR) {
        clearerr(stdin);
        rt_take_interrupt();
        putchar('\n');
        return LINE_CANCELLED;
    }
    return LINE_END;
}

/* A command, or lines until they're a whole piece of code. */
static LineResult read_block(Runtime *rt, bool interactive, char **text) {
    char *block = NULL;
    size_t length = 0;
    for (;;) {
        char *line;
        LineResult result = read_line(block ? " ...> " : "edit> ", interactive, &line);
        if (result == LINE_END && block && !interactive) break;   /* a pipe ended inside a block: running it says what's missing */
        if (result == LINE_END && block) { clearerr(stdin); result = LINE_CANCELLED; }
        if (result != LINE_READ) { free(block); return result; }
        if (!block) {
            CommandLine command;
            bool is_command = read_command(rt, line, &command);
            free(command.line);
            if (is_command) { *text = line; return LINE_READ; }
        } else if (interactive && is_lost_command(line)) printf("(" LOST_COMMAND ")\n");

        size_t line_length = strlen(line);
        char *longer = realloc(block, length + line_length + 2);
        if (!longer) { free(line); free(block); return LINE_END; }
        block = longer;
        memcpy(block + length, line, line_length);
        length += line_length;
        block[length++] = '\n';
        block[length] = '\0';
        free(line);
        if (rt->syntax->incomplete_depth(block) <= 0) break;
    }
    *text = block;
    return LINE_READ;
}

/* The loop of the prompt: read, run, show, again. An error never ends it. */
int run_prompt(Runtime *rt) {
    g_debug_rt = rt;
    bool interactive = isatty(STDIN_FILENO) != 0;
    bool editor = line_editor_works();
    rt->at_prompt = true;
    rt_open_prompt(dying);
    signal(SIGTERM, stopped);
    signal(SIGHUP, stopped);
    if (editor) {
        g_number = 1;
        colors_start();
        history_open();
    }
    if (interactive) show_info("edit_lang " EDIT_VERSION " (" EDIT_MACHINE_NAME "). :help shows how it works, :quit leaves.");

    for (;;) {
        start_new_line();
        fflush(stdout);   /* keep results and error messages in order when piped */
        rt_take_interrupt();   /* one that came when nothing was running any more */
        char *text = NULL, prompt[40];
        snprintf(prompt, sizeof(prompt), "In [%zu]: ", g_number);
        const Question question = { .rt = rt, .prompt = prompt, .finished = finished, .command_length = command_length };
        LineResult read = editor ? line_editor_read(&question, &text) : read_block(rt, interactive, &text);
        if (read == LINE_CANCELLED) continue;
        if (read == LINE_END) break;
        if (editor) history_add(text);

        rt->debug_input = text;
        rt->debug_number = g_number;
        CommandResult result = run_command(rt, text);
        if (result == NOT_A_COMMAND && text[strspn(text, " \t\r\n")] != '\0') {
            run_code(rt, text);
            if (editor) g_number++;
        }
        rt->debug_input = NULL;
        free(text);
        if (result == COMMAND_LEAVE) break;
    }
    return 0;
}
