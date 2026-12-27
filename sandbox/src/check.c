/* edit_sandbox check FILE.edit: read edit code without running it and list every call
 * that reaches outside the program's own computation, with its line.
 * It uses edit's own parser (../src/syntax_elixir.c), so it sees exactly what edit sees.
 *
 * This file, check.c, is used by main.c. What they use is declared in sandbox.h. */
#include "sandbox.h"
#include "../../src/edit.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    KIND_FILES = 0,
    KIND_DEVICES,
    KIND_SYSTEM_CALLS,
    KIND_NETWORK,
    KIND_PROGRAMS,
    KIND_LIBRARIES,
    KIND_MEMORY_STORES,
    KIND_CODE_CHANGES,
    KIND_ADDRESS_CALLS,
    KIND_COUNT
} Kind;

static const char *const KIND_TITLES[KIND_COUNT] = {
    "files",
    "devices",
    "raw system calls",
    "network",
    "other programs, and the shell's settings",
    "C libraries",
    "raw memory stores",
    "code changes while running",
    "calls to an address",
};

typedef struct { const char *name; Kind kind; const char *meaning; } Rule;

static const Rule RULES[] = {
    { "open",        KIND_FILES,  "opens a file or device" },
    { "read",        KIND_FILES,  "reads from an open file" },
    { "write",       KIND_FILES,  "writes to an open file" },
    { "seek",        KIND_FILES,  "moves in an open file" },
    { "file_size",   KIND_FILES,  "looks at a file's size" },
    { "read_file",   KIND_FILES,  "reads a whole file" },
    { "write_file",  KIND_FILES,  "creates or replaces a file" },
    { "append_file", KIND_FILES,  "adds to the end of a file" },
    { "delete_file", KIND_FILES,  "deletes a file or an empty folder" },
    { "rename_file", KIND_FILES,  "renames or moves a file" },
    { "make_folder", KIND_FILES,  "makes a folder" },
    { "file_exists", KIND_FILES,  "asks whether a file is there" },
    { "map_file",    KIND_FILES,  "maps a file into memory (stores change the file)" },
    { "load_file",   KIND_FILES,  "runs the code in another file (check that file too)" },
    { "import",      KIND_FILES,  "runs the code of a package (check its file too)" },
    { "snapshot",    KIND_FILES,  "writes its own source to a file" },
    { "ioctl",       KIND_DEVICES, "sends a device a control request" },
    { "system_call", KIND_SYSTEM_CALLS, "makes a raw Linux system call" },
    { "tcp_listen",  KIND_NETWORK, "listens for connections" },
    { "tcp_accept",  KIND_NETWORK, "accepts a connection" },
    { "tcp_connect", KIND_NETWORK, "connects to another machine" },
    { "tls_connect", KIND_NETWORK, "connects to another machine, encrypted" },
    { "tls_accept",  KIND_NETWORK, "accepts an encrypted connection" },
    { "http_get",    KIND_NETWORK, "gets a web page or file" },
    { "http_request", KIND_NETWORK, "sends a request to a web server" },
    { "tcp_send",    KIND_NETWORK, "sends data" },
    { "tcp_recv",    KIND_NETWORK, "receives data" },
    { "udp_open",    KIND_NETWORK, "opens a place for UDP packets" },
    { "udp_send",    KIND_NETWORK, "sends a packet to another machine" },
    { "udp_receive", KIND_NETWORK, "receives a packet" },
    { "host_address", KIND_NETWORK, "looks up the address of a computer" },
    { "copy_file",   KIND_FILES,  "copies a file" },
    { "change_folder", KIND_FILES, "changes the folder that relative paths start from" },
    { "read_text",   KIND_FILES,  "reads from something it opened" },
    { "write_text",  KIND_FILES,  "writes to something it opened" },
    { "list_folder", KIND_FILES,  "reads the names in a folder" },
    { "process_list", KIND_FILES, "looks at the programs that run on this computer" },
    { "process_info", KIND_FILES, "looks at a program that runs on this computer" },
    { "hardware_info", KIND_FILES, "looks at what this computer is made of" },
    { "elf_info",    KIND_FILES, "reads what kind of program a file is" },
    { "elf_symbols", KIND_FILES, "reads the names in a program file" },
    { "elf_function", KIND_FILES, "reads the code of a function in a program file" },
    { "live_function", KIND_FILES, "finds a function in a running program (reads its /proc/PID/maps and the file)" },
    { "hash_file", KIND_FILES, "reads a whole file to work out its hash" },
    { "file_info", KIND_FILES, "looks at who owns a file, how big it is, and its times" },
    { "file_type", KIND_FILES, "reads what kind of file it is" },
    { "find_files", KIND_FILES, "reads a file or disk, to find files in it" },
    { "find_pattern", KIND_FILES, "reads a file or disk, to find bytes in it" },
    { "disk_partitions", KIND_FILES, "reads how a disk is divided" },
    { "memory_regions", KIND_FILES, "looks at how the memory of a running program is used" },
    { "read_memory", KIND_FILES, "reads the memory of a running program" },
    { "network_connections", KIND_FILES, "looks at the connections of this computer" },
    { "run_command", KIND_PROGRAMS, "runs a shell command" },
    { "command_output", KIND_PROGRAMS, "runs a shell command and reads what it prints" },
    { "environment", KIND_PROGRAMS, "reads a setting of your shell" },
    { "start_program", KIND_PROGRAMS, "starts another program and talks to it" },
    { "wait_program", KIND_PROGRAMS, "waits for a program that it started" },
    { "send_signal", KIND_PROGRAMS, "ends or pauses another program" },
    { "set_environment", KIND_PROGRAMS, "changes a setting for the programs it starts" },
    { "library_open", KIND_LIBRARIES, "opens a C library (this check can't see what its functions do)" },
    { "store_word",  KIND_MEMORY_STORES, "writes 8 bytes at an address it computes" },
    { "store_32",    KIND_MEMORY_STORES, "writes 4 bytes at an address it computes" },
    { "store_16",    KIND_MEMORY_STORES, "writes 2 bytes at an address it computes" },
    { "store_byte",  KIND_MEMORY_STORES, "writes 1 byte at an address it computes" },
    { "patch_hex",   KIND_CODE_CHANGES, "patches machine code bytes" },
    { "patch_byte",  KIND_CODE_CHANGES, "patches machine code bytes" },
    { "poke",        KIND_CODE_CHANGES, "patches machine code bytes" },
    { "patch_bit",   KIND_CODE_CHANGES, "flips machine code bits" },
    { "rewrite",     KIND_CODE_CHANGES, "compiles text while running (this check can't see that code)" },
    { "rename",      KIND_CODE_CHANGES, "renames a variable inside a live function" },
    { "revert",      KIND_CODE_CHANGES, "goes back to a function's previous version" },
};

/* A variable that is only ever given one string ("path = \"/bin/ls\"") is shown by value. */
/* name is a copy, and freed at the end. text is const, because it's the one in the tree of the program, which frees it itself. */
typedef struct { char *name; const char *text; bool varies, func; } KnownText;   /* func: every value it gets is a func from this file */

/* An array with one place for each Kind: the Kind is the number of the place. "lines" has 256 texts for each of them, all in new memory.
 * counts goes on after that, so the report can say how many more there were. */
typedef struct {
    KnownText *known;
    size_t     known_count;
    size_t     known_capacity;
    int        counts[KIND_COUNT];
    char      *lines[KIND_COUNT][256];
    int        line_counts[KIND_COUNT];
    bool       touches_device_path;
} Checker;

/* Notes that a variable holds this text, so that open(path) can be shown with the path. If it gets a second value, nothing is known anymore. */
static void note_text(Checker *checker, const char *name, const Expr *value) {
    for (size_t i = 0; i < checker->known_count; i++) {
        KnownText *known = &checker->known[i];
        if (strcmp(known->name, name) != 0) continue;
        if (!value || value->kind != EXPR_FUNC) known->func = false;
        if (!value || value->kind != EXPR_STRING || !known->text || strcmp(known->text, value->as.string_value) != 0) known->varies = true;
        return;
    }
    if (checker->known_count == checker->known_capacity) {
        checker->known_capacity = checker->known_capacity ? checker->known_capacity * 2 : 16;
        checker->known = realloc(checker->known, checker->known_capacity * sizeof(KnownText));
        if (!checker->known) { fprintf(stderr, "%s: out of memory\n", program_name); exit(2); }
    }
    checker->known[checker->known_count++] = (KnownText){
        .name = copy_string(name),
        .text = value && value->kind == EXPR_STRING ? value->as.string_value : NULL,
        .varies = !value || value->kind != EXPR_STRING,
        .func = value && value->kind == EXPR_FUNC,
    };
}

/* The text that an expression surely is, or NULL. */
static const char *text_of(const Checker *checker, const Expr *expr) {
    if (!expr) return NULL;
    if (expr->kind == EXPR_STRING) return expr->as.string_value;
    if (expr->kind != EXPR_VAR) return NULL;
    const Location *location = find_location(expr->as.var.name);   /* __physical_memory__ is "/dev/mem" */
    if (location) return location_path(location);
    for (size_t i = 0; i < checker->known_count; i++) {
        if (strcmp(checker->known[i].name, expr->as.var.name) == 0) {
            return checker->known[i].varies ? NULL : checker->known[i].text;
        }
    }
    return NULL;
}

/* A pointer to a function, so that one walk through the tree can do two things: collect_texts the first time, describe_call the second. */
typedef void (*Visit)(Checker *checker, const Expr *expr);

/* expr_each_child passes only one address on (as a void *), and a walk needs two things. So they're put together in here. */
typedef struct { Checker *checker; Visit visit; } Walk;
static void walk(Checker *checker, const Expr *expr, Visit visit);
/* Goes on into a child of a node. */
static void walk_child(void *context, const Expr *child) {
    const Walk *inside = context;
    walk(inside->checker, child, inside->visit);
}

/* Calls "visit" for a node and everything below it. */
static void walk(Checker *checker, const Expr *expr, Visit visit) {
    if (!expr) return;
    visit(checker, expr);
    Walk inside = { .checker = checker, .visit = visit };
    expr_each_child(expr, walk_child, &inside);
}

/* The same for all functions and lines of a program. */
static void walk_program(Checker *checker, const Program *program, Visit visit) {
    for (size_t d = 0; d < program->def_count; d++) {
        const FnDef *function = program->defs[d];
        for (size_t c = 0; c < function->clause_count; c++) {
            walk(checker, function->clauses[c].guard, visit);
            walk(checker, function->clauses[c].body, visit);
        }
    }
    for (size_t i = 0; i < program->top_stmts.count; i++) walk(checker, program->top_stmts.items[i], visit);
}

/* A parameter, or a name in a pattern: its value could be anything. */
static void note_names(Checker *checker, const Expr *pattern) {
    if (pattern->kind == EXPR_VAR) note_text(checker, pattern->as.var.name, NULL);
    else if (pattern->kind == EXPR_BYTES) for (size_t i = 0; i < pattern->as.bytes.items.count; i++) note_names(checker, pattern->as.bytes.items.items[i]);
    else if (pattern->kind == EXPR_LIST) for (size_t i = 0; i < pattern->as.collection.items.count; i++) note_names(checker, pattern->as.collection.items.items[i]);
    else if (pattern->kind == EXPR_BINARY) { note_names(checker, pattern->as.binary.left); note_names(checker, pattern->as.binary.right); }   /* first | rest */
}

/* The first round: which variables hold which texts? */
static void collect_texts(Checker *checker, const Expr *expr) {
    if (expr->kind == EXPR_ASSIGN) note_text(checker, expr->as.assign.name, expr->as.assign.value);
    else if (expr->kind == EXPR_FOR) {
        note_text(checker, expr->as.for_expr.name, NULL);
        if (expr->as.for_expr.value_name) note_text(checker, expr->as.for_expr.value_name, NULL);
    }
    else if (expr->kind == EXPR_TRY && expr->as.try_expr.name) note_text(checker, expr->as.try_expr.name, NULL);
    else if (expr->kind == EXPR_MATCH) note_names(checker, expr->as.match.pattern);
    else if (expr->kind == EXPR_FUNC || expr->kind == EXPR_ALTER) {
        for (int i = 0; i < expr->as.alter_expr.param_count; i++) note_names(checker, expr->as.alter_expr.patterns[i]);
    } else if (expr->kind == EXPR_CASE) {
        for (size_t i = 0; i < expr->as.case_expr.count; i++) note_names(checker, expr->as.case_expr.clauses[i].pattern);
    }
}

/* f.(3), where f can only be a func that's in this file: what it does is in the list already */
static bool calls_own_func(const Checker *checker, const Expr *target) {
    if (target->kind == EXPR_FUNC) return true;
    if (target->kind != EXPR_VAR) return false;
    for (size_t i = 0; i < checker->known_count; i++) if (strcmp(checker->known[i].name, target->as.var.name) == 0) return checker->known[i].func;
    return false;
}

static void add_line(Checker *checker, Kind kind, int line, const char *format, ...) __attribute__((format(printf, 4, 5)));
/* Adds a line to the report, under its kind. */
static void add_line(Checker *checker, Kind kind, int line, const char *format, ...) {
    checker->counts[kind]++;
    if (checker->line_counts[kind] >= 256) return;
    char text[512];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    char full[600];
    snprintf(full, sizeof(full), "  line %-4d %s", line, text);
    checker->lines[kind][checker->line_counts[kind]++] = copy_string(full);
}

/* How a text starts that's put together while running: "/dev/i2c-" for "#{__i2c__}#{n}" */
static const char *start_of(const Checker *checker, const Expr *expr) {
    while (expr) {
        if (expr->kind == EXPR_BINARY && expr->as.binary.op == OP_CONCAT) expr = expr->as.binary.left;
        else if (expr->kind == EXPR_JOIN && expr->as.collection.items.count > 0) expr = expr->as.collection.items.items[0];
        else break;
    }
    return text_of(checker, expr);
}

/* Is it a device, or something that Linux tells about the computer? */
static bool is_device_path(const char *text) {
    return text && (strncmp(text, "/dev/", 5) == 0 || strncmp(text, "/sys/", 5) == 0 || strncmp(text, "/proc/", 6) == 0);
}

/* The second round: if a call reaches outside, says how. The table RULES above has all of those; a new builtin that touches files, the network
 * or other programs belongs in it. */
static void describe_call(Checker *checker, const Expr *expr) {
    if (expr->kind == EXPR_ALTER) {
        add_line(checker, KIND_CODE_CHANGES, expr->line, "alter %s: replaces a function while it runs", expr->as.alter_expr.target_name);
        return;
    }
    if (expr->kind == EXPR_CALL_ADDRESS) {
        if (calls_own_func(checker, expr->as.call_address.target)) return;
        add_line(checker, KIND_ADDRESS_CALLS, expr->line, "%-38s runs whatever machine code is there (this check can't see it)", "address.(...)");
        return;
    }
    if (expr->kind != EXPR_CALL) return;
    const char *name = expr->as.call.callee;
    const ExprList *args = &expr->as.call.args;
    const Rule *rule = NULL;
    /* What isn't in RULES only computes, so there's nothing to report. */
    for (size_t i = 0; i < sizeof(RULES) / sizeof(RULES[0]); i++) {
        if (strcmp(RULES[i].name, name) == 0) { rule = &RULES[i]; break; }
    }
    if (!rule) return;

    char detail[300] = "";
    if (rule->kind == KIND_SYSTEM_CALLS) {
        const Expr *number = args->count > 0 ? args->items[0] : NULL;
        if (number && number->kind == EXPR_INT) {
            const char *call = system_call_name((long)number->as.int_value);
            snprintf(detail, sizeof(detail), "system_call(%lld = %s, ...)", (long long)number->as.int_value, call ? call : "unknown");
        } else {
            snprintf(detail, sizeof(detail), "system_call(a number decided while running, ...)");
        }
    } else if (rule->kind == KIND_FILES || rule->kind == KIND_NETWORK || rule->kind == KIND_PROGRAMS || rule->kind == KIND_LIBRARIES) {
        /* Say as much about the path, address or command as the source gives away: all of it, how it starts, or that it's only known while the
         * program runs. */
        size_t path_at = strcmp(name, "live_function") == 0 ? 1 : 0;
        const Expr *path_arg = args->count > path_at ? args->items[path_at] : NULL;
        const char *text = path_arg ? text_of(checker, path_arg) : NULL;
        bool takes_path = strcmp(name, "open") == 0 || strcmp(name, "file_size") == 0 || strcmp(name, "read_file") == 0 ||
                          strcmp(name, "write_file") == 0 || strcmp(name, "map_file") == 0 || strcmp(name, "snapshot") == 0 || strcmp(name, "load_file") == 0 ||
                          strcmp(name, "append_file") == 0 || strcmp(name, "delete_file") == 0 || strcmp(name, "rename_file") == 0 || strcmp(name, "make_folder") == 0 ||
                          strcmp(name, "file_exists") == 0 || strcmp(name, "http_get") == 0 || strcmp(name, "list_folder") == 0 || strcmp(name, "library_open") == 0 || strncmp(name, "elf_", 4) == 0 || strcmp(name, "live_function") == 0 ||
                          strcmp(name, "hash_file") == 0 || strcmp(name, "file_info") == 0 || strcmp(name, "file_type") == 0 || strcmp(name, "find_files") == 0 ||
                          strcmp(name, "find_pattern") == 0 || strcmp(name, "disk_partitions") == 0;
        const char *start = !text && takes_path && rule->kind != KIND_NETWORK && path_arg ? start_of(checker, path_arg) : NULL;
        bool takes_command = rule->kind == KIND_PROGRAMS;
        bool takes_host = strcmp(name, "tcp_connect") == 0 || strcmp(name, "tcp_listen") == 0 || strcmp(name, "tls_connect") == 0;
        if (strcmp(name, "import") == 0 && text) {
            snprintf(detail, sizeof(detail), "import %s", text);
        } else if (takes_command && text) {
            snprintf(detail, sizeof(detail), "%s(\"%s\")", name, text);
        } else if (takes_command) {
            snprintf(detail, sizeof(detail), "%s(%s decided while running)", name, strcmp(name, "environment") == 0 ? "a name" : "a command");
        } else if (takes_path && text) {
            snprintf(detail, sizeof(detail), "%s(\"%s\")", name, text);
            if (is_device_path(text)) checker->touches_device_path = true;
        } else if (start && *start) {
            snprintf(detail, sizeof(detail), "%s(\"%s\" and more, decided while running)", name, start);
            if (is_device_path(start)) checker->touches_device_path = true;
        } else if (takes_host && text && args->count > 1 && args->items[1]->kind == EXPR_INT) {
            snprintf(detail, sizeof(detail), "%s(\"%s\", %lld)", name, text, (long long)args->items[1]->as.int_value);
        } else if (takes_path || takes_host) {
            snprintf(detail, sizeof(detail), "%s(%s decided while running)", name, takes_path && rule->kind != KIND_NETWORK ? "a path" : "an address");
        } else {
            snprintf(detail, sizeof(detail), "%s(...)", name);
        }
    } else {
        snprintf(detail, sizeof(detail), "%s(...)", name);
    }
    add_line(checker, rule->kind, expr->line, "%-38s %s", detail, rule->meaning);
}

/* melbox check FILE. The file is parsed and never run. */
int check_file(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) { perror(path); return 2; }
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if (size < 0) { fclose(file); fprintf(stderr, "%s: only a file can be checked, and not a pipe\n", path); return 2; }   /* ftell gives -1: it has no size */
    char *source = malloc((size_t)size + 1);
    if (!source || fread(source, 1, (size_t)size, file) != (size_t)size) { free(source); fclose(file); fprintf(stderr, "%s: can't read\n", path); return 2; }
    source[size] = '\0';
    fclose(file);

    Program program = {0};
    char error[512];
    if (!SYNTAX_ELIXIR.parse(source, &program, error, sizeof(error))) {
        fprintf(stderr, "%s: %s\n", path, error);
        free(source);
        return 2;
    }

    Checker checker = {0};
    for (size_t d = 0; d < program.def_count; d++) {
        const FnDef *function = program.defs[d];
        for (size_t c = 0; c < function->clause_count; c++) {
            for (int i = 0; i < function->param_count; i++) note_names(&checker, function->clauses[c].patterns[i]);
        }
    }
    walk_program(&checker, &program, collect_texts);
    walk_program(&checker, &program, describe_call);

    printf("check: %s (read, not run)\n", path);
    int total = 0;
    for (int kind = 0; kind < KIND_COUNT; kind++) {
        total += checker.counts[kind];
        if (checker.counts[kind] == 0) continue;
        printf("\n%s:\n", KIND_TITLES[kind]);
        for (int i = 0; i < checker.line_counts[kind]; i++) printf("%s\n", checker.lines[kind][i]);
        if (checker.counts[kind] > checker.line_counts[kind]) printf("  ... and %d more\n", checker.counts[kind] - checker.line_counts[kind]);
    }

    printf("\nsummary: ");
    if (total == 0) {
        printf("nothing reaches outside the program (no files, devices, system calls, network, raw stores or code changes)\n");
    } else {
        bool first = true;
        for (int kind = 0; kind < KIND_COUNT; kind++) {
            if (checker.counts[kind] == 0) continue;
            printf("%s%s %d", first ? "" : ", ", KIND_TITLES[kind], checker.counts[kind]);
            first = false;
        }
        printf("\n");
        if (checker.touches_device_path) printf("note: it names a path in /dev, /sys or /proc (hardware or the kernel)\n");
        if (checker.counts[KIND_MEMORY_STORES] || checker.counts[KIND_SYSTEM_CALLS] || checker.counts[KIND_CODE_CHANGES] || checker.counts[KIND_ADDRESS_CALLS] || checker.counts[KIND_LIBRARIES]) {
            printf("note: raw stores, raw system calls, code changes, C libraries and calls to an address can do things a reading can't predict;\n"
                   "      `%s run %s` shows what it really does, inside the sandbox\n", program_name, path);
        }
    }

    for (int kind = 0; kind < KIND_COUNT; kind++) {
        for (int i = 0; i < checker.line_counts[kind]; i++) free(checker.lines[kind][i]);
    }
    for (size_t i = 0; i < checker.known_count; i++) free(checker.known[i].name);
    free(checker.known);
    program_free(&program);
    free(source);
    return total == 0 ? 0 : 1;
}
