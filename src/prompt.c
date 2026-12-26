/* The prompt: reads a line or a block, runs it, shows what came of it, and keeps going whatever happened. */
#include "prompt.h"
#include "builtins.h"

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void show_error(const char *message) {
    fflush(stdout);
    fprintf(stderr, "error: %s\n", message);
}

/* What the program wrote may have ended in the middle of a line. */
static void start_new_line(void) {
    if (rt_line_open()) rt_builtin_write_string("\n");
}

/* ---------- Commands ---------- */

typedef enum { COMMAND_FUNCTIONS, COMMAND_VARIABLES, COMMAND_HELP, COMMAND_QUIT, COMMAND_LOAD,
               COMMAND_SOURCE, COMMAND_ASM, COMMAND_HEX, COMMAND_BINARY, COMMAND_ALL, COMMAND_HISTORY, COMMAND_REVERT } Command;

/* The first one of each kind is its name. The others are what people try, too. */
static const struct { const char *name; Command command; } COMMANDS[] = {
    { "functions", COMMAND_FUNCTIONS }, { "function", COMMAND_FUNCTIONS },
    { "variables", COMMAND_VARIABLES }, { "variable", COMMAND_VARIABLES },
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
};
#define COMMAND_COUNT (sizeof(COMMANDS) / sizeof(COMMANDS[0]))

static bool find_command(const char *word, Command *command) {
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        if (strcmp(COMMANDS[i].name, word) == 0) { *command = COMMANDS[i].command; return true; }
    }
    return false;
}

static const char *command_name(Command command) {
    for (size_t i = 0; i < COMMAND_COUNT; i++) if (COMMANDS[i].command == command) return COMMANDS[i].name;
    return "help";
}

static void trim_end(char *text) {
    size_t length = strlen(text);
    while (length > 0 && isspace((unsigned char)text[length - 1])) text[--length] = '\0';
}

/* Takes the first word out of line: "asm" from ":asm add". rest is what follows it. */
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

static void list_functions(Runtime *rt) {
    int count = 0;
    for (int i = 0; i < rt->cell_count; i++) {
        CodeCell *cell = rt->cells[i];
        if (!cell->ast) continue;
        char who[EDIT_MAX_NAME + 16];
        snprintf(who, sizeof(who), "%s/%d", cell->name, cell->arity);
        printf("  %-20s v%-4llu (%zu older) %5zu bytes @ %p%s\n",
               who, (unsigned long long)cell->version, cell->history_count, cell->code_length, (void *)cell->code,
               cell->raw_patched ? " [raw-patched]" : "");
        count++;
    }
    if (count == 0) printf("(no functions of yours yet: def add(x, y) do: x + y makes one. :help all lists edit's own)\n");
}

/* "a text\n", cut off when it's long. The bytes that aren't letters are written \xNN. */
static void show_text(const char *text) {
    putchar('"');
    size_t shown = 0;
    for (; *text && shown < 60; text++) {
        unsigned char c = (unsigned char)*text;
        if (c == '\n')                   fputs("\\n", stdout);
        else if (c == '\t')              fputs("\\t", stdout);
        else if (c == '"' || c == '\\')  printf("\\%c", c);
        else if (c < 32 || c == 127)     printf("\\x%02x", c);
        else                             putchar(c);
        if ((c & 0xc0) != 0x80) shown++;
        if (shown == 60) while (((unsigned char)text[1] & 0xc0) == 0x80) putchar(*++text);   /* the rest of this letter */
    }
    fputs(*text ? "\"..." : "\"", stdout);
}

/* "5", or "94705781874736  "hello"" when that's the address of a text edit made */
static void show_word(Runtime *rt, int64_t value) {
    printf("%lld", (long long)value);
    const char *text = rt_known_text(rt, value);
    if (text) {
        fputs("  ", stdout);
        show_text(text);
    }
    putchar('\n');
}

static void list_variables(Runtime *rt) {
    for (size_t i = 0; i < rt->variable_count; i++) {
        printf("  %s = ", rt->variables[i]->name);
        show_word(rt, rt->variables[i]->value);
    }
    for (int i = 0; i < rt->attr_count; i++) {
        printf("  @%s = ", rt->attrs[i]->name);
        show_word(rt, rt->attrs[i]->table[1]);
    }
    if (rt->variable_count == 0 && rt->attr_count == 0) printf("(no variables yet: x = 5 makes one)\n");
}

static void show_replaced(Runtime *rt, const char *name, int arity, bool existed) {
    const CodeCell *cell = rt_find_cell(rt, name, arity);
    if (!cell) return;
    if (!existed) {
        char call[160];
        describe_call(cell, call, sizeof(call));
        printf("%s is defined\n", call);
        return;
    }
    char who[EDIT_MAX_NAME + 16];
    snprintf(who, sizeof(who), "%s", name);
    for (int i = 0; i < rt->cell_count; i++) {
        if (rt->cells[i] != cell && rt->cells[i]->ast && strcmp(rt->cells[i]->name, name) == 0) snprintf(who, sizeof(who), "%s/%d", name, arity);
    }
    printf("%s is now version %llu (:revert %s goes back)\n", who, (unsigned long long)cell->version, who);
}

static void show_help(Runtime *rt, char *argument) {
    if (!*argument) { help_show(); return; }
    char *name = argument;
    if (*name == ':') name++;
    if (*name && !ispunct((unsigned char)*name)) name = plain_name(name);
    if (help_show_topic(rt, name)) return;
    Command command;
    if (find_command(name, &command)) { help_show(); return; }
    char hint[256], message[400];
    hint_for_variable(rt, name, true, hint, sizeof(hint));
    snprintf(message, sizeof(message), "there's no help about %.80s%s", name, *hint ? hint : " (:help all lists everything)");
    show_error(message);
}

static void load(Runtime *rt, char *path) {
    if (*path == '"') { path++; path[strcspn(path, "\"")] = '\0'; }
    if (!*path) { show_error("which file? For example :load tools.edit"); return; }
    char full[4096], error[512];
    const char *home = getenv("HOME");
    bool in_home = path[0] == '~' && path[1] == '/' && home;
    snprintf(full, sizeof(full), "%s%s", in_home ? home : "", in_home ? path + 1 : path);
    int before = 0, after = 0;
    for (int i = 0; i < rt->cell_count; i++) before += rt->cells[i]->ast != NULL;
    bool ok = rt_run_file(rt, full, false, NULL, error, sizeof(error));
    start_new_line();
    if (!ok) {
        fflush(stdout);
        fprintf(stderr, "error: %s: %s\n", full, error);
        return;
    }
    for (int i = 0; i < rt->cell_count; i++) after += rt->cells[i]->ast != NULL;
    printf("loaded %s", full);
    if (after > before) printf(" (%d new function%s: :functions lists them)", after - before, after - before == 1 ? "" : "s");
    putchar('\n');
}

static void run_function_command(Runtime *rt, Command command, char *argument) {
    char error[512];
    if (!*argument) {
        size_t used = (size_t)snprintf(error, sizeof(error), "which function? For example :%s ", command_name(command));
        int count = 0;
        for (int i = 0; i < rt->cell_count && used < sizeof(error) - 100; i++) {
            const CodeCell *cell = rt->cells[i];
            if (!cell->ast) continue;
            if (count == 0) used += (size_t)snprintf(error + used, sizeof(error) - used, "%s", cell->name);
            if (count == 1) used += (size_t)snprintf(error + used, sizeof(error) - used, " (:functions lists yours)");
            count++;
        }
        if (count == 0) snprintf(error + used, sizeof(error) - used, "add, after def add(x, y) do: x + y");
        show_error(error);
        return;
    }
    char *name = plain_name(argument);
    CodeCell *cell = rt_resolve_cell(rt, name, NULL, error, sizeof(error));
    if (!cell) {
        size_t used = strlen(error);
        if (!strchr(error, '(')) snprintf(error + used, sizeof(error) - used, " (:functions lists yours)");
        show_error(error);
        return;
    }
    switch (command) {
        case COMMAND_SOURCE:  rt_builtin_inspect_ast(rt, name); break;
        case COMMAND_ASM:     rt_builtin_inspect_asm(rt, name); break;
        case COMMAND_HEX:     rt_builtin_inspect_hex(rt, name); break;
        case COMMAND_BINARY:  rt_builtin_inspect_binary(rt, name); break;
        case COMMAND_ALL:     rt_builtin_inspect_all(rt, name); break;
        case COMMAND_HISTORY: rt_print_history(rt, name); break;
        default:
            if (!rt_revert_cell(rt, name, error, sizeof(error))) show_error(error);
            else printf("reverted %s/%d to v%llu\n", cell->name, cell->arity, (unsigned long long)cell->version);
            break;
    }
}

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
    if (rt_find_cell_by_name(rt, word) || is_builtin_name(word)) hint_for_variable(rt, word, true, hint, sizeof(hint));
    else if (closest.name[0]) snprintf(hint, sizeof(hint), " (did you mean :%s?)", closest.name);
    snprintf(message, sizeof(message), "unknown command :%s%s", word, *hint ? hint : " (try :help)");
    show_error(message);
}

typedef enum { NOT_A_COMMAND, COMMAND_DONE, COMMAND_LEAVE } CommandResult;

/* ":asm add" is a command. So is "asm add", because no code looks like that, and "functions", unless there's a
 * variable with that name. "source(:add)" is code: source is a builtin. */
static CommandResult run_command(Runtime *rt, const char *input) {
    char *line = copy_string(input + strspn(input, " \t"));
    trim_end(line);
    CommandResult result = NOT_A_COMMAND;
    char word[EDIT_MAX_NAME], *rest = NULL;
    Command command = COMMAND_HELP;
    bool colon = line[0] == ':';

    if (strcmp(line, "?") == 0 || strcmp(line, ":?") == 0) { help_show(); result = COMMAND_DONE; goto done; }
    if (!take_word(line + colon, word, sizeof(word), &rest)) goto done;
    bool known = find_command(word, &command);
    bool apart = isspace((unsigned char)*rest);
    rest += strspn(rest, " \t");

    if (*rest == '(' && !apart) {   /* quit(), help(print), load("tools.edit") */
        size_t length = strlen(rest);
        const CodeCell *own = rt_find_cell_by_name(rt, word);
        if (!known || (own && own->ast) || rest[length - 1] != ')') goto done;
        rest[length - 1] = '\0';
        rest++;
        if (*rest && (is_builtin_name(word) || !is_plain_name(rest))) goto done;
    } else if (colon) {
        if (!known) {
            if (*rest && !isalnum((unsigned char)*rest)) goto done;   /* :add |> code_length() */
            unknown_command(rt, word);
            result = COMMAND_DONE;
            goto done;
        }
    } else if (!known || strlen(word) == 1 || rt_find_variable(rt, word) || (*rest && (!apart || !is_plain_name(rest)))) {
        goto done;
    }

    result = COMMAND_DONE;
    switch (command) {
        case COMMAND_FUNCTIONS: list_functions(rt); break;
        case COMMAND_VARIABLES: list_variables(rt); break;
        case COMMAND_HELP:      show_help(rt, rest); break;
        case COMMAND_LOAD:      load(rt, rest); break;
        case COMMAND_QUIT:      result = COMMAND_LEAVE; break;
        default:                run_function_command(rt, command, rest); break;
    }
done:
    free(line);
    return result;
}

/* ---------- Code ---------- */

/* These are called for what they show, so their value would only be in the way. */
static bool only_shows(const char *name) {
    return strncmp(name, "print", 5) == 0 || strncmp(name, "inspect_", 8) == 0 || strcmp(name, "hex_dump") == 0 ||
           strcmp(name, "write_string") == 0;
}

static void show_result(Runtime *rt, const Expr *last, int64_t value) {
    if (last->kind == EXPR_WHILE) return;   /* always 0 */
    if (last->kind == EXPR_ALTER) {
        show_replaced(rt, last->as.alter_expr.target_name, last->as.alter_expr.param_count, value > 1);
        return;
    }
    if (last->kind == EXPR_CALL && is_builtin_name(last->as.call.callee) && only_shows(last->as.call.callee)) {
        const char *text = strcmp(last->as.call.callee, "print") == 0 ? rt_known_text(rt, value) : NULL;
        if (text) {
            fputs("(that's the address of ", stdout);
            show_text(text);
            fputs(": print_string shows the text)\n", stdout);
        }
        return;
    }
    fputs("=> ", stdout);
    show_word(rt, value);
}

static void run_code(Runtime *rt, const char *source) {
    char error[512];
    Program program;
    if (!rt->syntax->parse(source, &program, error, sizeof(error))) { show_error(error); return; }

    size_t count = program.def_count;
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
    if (!ok) {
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
    static const char message[] = "\nedit: edit_lang's own memory is damaged, so it can't go on. Storing outside of allocated memory can do that.\n";
    line_editor_restore();
    ssize_t ignored = write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)ignored;
    (void)signal_number;
}

static void stopped(int signal_number) {
    line_editor_restore();
    signal(signal_number, SIG_DFL);
    raise(signal_number);
}

/* One line, without its end. "interactive" is for a terminal the line editor can't use, or a pipe. */
static LineResult read_line(const char *prompt, bool editor, bool interactive, char **line) {
    if (editor) return line_editor_read(prompt, line);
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

int run_prompt(Runtime *rt) {
    bool interactive = isatty(STDIN_FILENO) != 0;
    bool editor = line_editor_works();
    rt_open_prompt(dying);
    signal(SIGTERM, stopped);
    signal(SIGHUP, stopped);
    if (interactive) printf("edit_lang " EDIT_VERSION " (" EDIT_MACHINE_NAME "). :help shows how it works, :quit leaves.\n");

    size_t capacity = 1024, length = 0;   /* the lines of an unfinished block */
    char *block = malloc(capacity);
    if (!block) return 1;
    block[0] = '\0';

    for (;;) {
        start_new_line();
        fflush(stdout);   /* keep results and error messages in order when piped */
        rt_take_interrupt();   /* one that came when nothing was running any more */
        char *line;
        LineResult read = read_line(length == 0 ? "edit> " : " ...> ", editor, interactive, &line);
        if (read == LINE_CANCELLED || (read == LINE_END && interactive && length > 0)) {
            length = 0;
            block[0] = '\0';
            continue;
        }
        if (read == LINE_END) {
            if (length > 0) run_code(rt, block);   /* a pipe ended inside a block: say what's missing */
            break;
        }
        line_editor_remember(line);

        if (length == 0) {
            CommandResult result = run_command(rt, line);
            if (result != NOT_A_COMMAND) {
                free(line);
                if (result == COMMAND_LEAVE) break;
                continue;
            }
        } else if (interactive) {
            char word[EDIT_MAX_NAME], *rest;
            Command command;
            char *start = line + strspn(line, " \t");
            if (*start == ':' && take_word(start + 1, word, sizeof(word), &rest) && find_command(word, &command)) {
                printf("(that's now a line of the unfinished code above. Ctrl+C drops all of it)\n");
            }
        }

        size_t line_length = strlen(line);
        if (length + line_length + 2 > capacity) {
            capacity = (length + line_length + 2) * 2;
            block = realloc(block, capacity);
            if (!block) return 1;
        }
        memcpy(block + length, line, line_length);
        length += line_length;
        block[length++] = '\n';
        block[length] = '\0';
        free(line);

        if (rt->syntax->incomplete_depth(block) > 0) continue;
        if (block[strspn(block, " \t\r\n")] != '\0') run_code(rt, block);
        length = 0;
        block[0] = '\0';
    }
    free(block);
    return 0;
}
