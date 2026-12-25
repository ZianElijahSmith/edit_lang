#include "edit.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool eval_source_chunk(Runtime *rt, const char *source, int64_t *value_out, bool *had_expr, char *error, size_t error_size) {
    Program program;
    if (!rt->syntax->parse(source, &program, error, error_size)) return false;
    if (had_expr) *had_expr = (program.top_stmts.count > 0);
    bool ok = rt_run_program(rt, &program, value_out, error, error_size);
    program_free(&program);
    return ok;
}

static void print_help(void) {
    printf("edit: raw 64-bit words, Elixir-like syntax, " EDIT_MACHINE_NAME " machine code you can rewrite\n"
           "  def add(x, y), do: x + y                every value is one 64-bit word\n"
           "  alter add(x, y) do x - y end            replace a function while it runs\n"
           "  alter scale(x) do x * unquote(factor) end   bake a value into the new code\n"
           "  @limit = 10 / @limit                    a value stored inside the machine code\n"
           "  once do ... end                         runs one time, then patches itself away\n"
           "  break / return value                    leave a while loop; leave a function\n"
           "  address.(x, y)                          call the machine code at an address\n"
           "The program:\n"
           "  argument(0) / argument_count()          the words after the file name (0 past the last)\n"
           "  exit(code)                              end the program, code 0 to 255\n"
           "  load_file(path)                         run another file here, and use its functions\n"
           "Memory (a word is an address when you use it as one):\n"
           "  allocate(bytes) / free(address)\n"
           "  load_word(address) / store_word(address, value) / load_byte / store_byte\n"
           "Text (a string is the address of its bytes):\n"
           "  print(number) / print_hex(number) / print_string(text) / write_string(text)\n"
           "  string_length / string_equal / string_concat (or <>) / string_byte / string_slice\n"
           "  string_contains / integer_to_string / hex_to_string / string_to_integer\n"
           "Machine code:\n"
           "  inspect_ast / inspect_asm / inspect_hex / inspect_binary / inspect_all (:name)\n"
           "  code_length / code_address / read_byte / patch_hex / patch_bit / source / rewrite\n"
           "  rename / versions / revert / snapshot / tcp_*\n"
           "  :name/2 (at the prompt, name/2) picks one when functions share a name\n"
           "Prompt commands:\n"
           "  :functions  :asm f  :hex f  :binary f  :source f  :all f\n"
           "  :history f  :revert f  :load file  :help  :quit\n"
           "Every word of 6 letters or fewer is written out (string_length, not str_len).\n");
}

static bool handle_prompt_command(Runtime *rt, const char *line, bool *should_quit) {
    const char *cursor = line;
    while (*cursor == ' ' || *cursor == '\t') cursor++;
    if (*cursor != ':') return false;

    char command[32] = {0};
    char argument[256] = {0};
    int count = sscanf(cursor, "%31s %255s", command, argument);
    if (count < 1) return false;

    if (strcmp(command, ":quit") == 0 || strcmp(command, ":exit") == 0) {
        *should_quit = true;
        return true;
    }
    if (strcmp(command, ":help") == 0) {
        print_help();
        return true;
    }
    if (strcmp(command, ":functions") == 0) {
        if (rt->cell_count == 0) printf("(no functions yet)\n");
        for (int i = 0; i < rt->cell_count; i++) {
            CodeCell *cell = rt->cells[i];
            if (!cell->ast) continue;
            char who[EDIT_MAX_NAME + 16];
            snprintf(who, sizeof(who), "%s/%d", cell->name, cell->arity);
            printf("  %-20s v%-4llu (%zu older) %5zu bytes @ %p%s\n",
                   who, (unsigned long long)cell->version,
                   cell->history_count, cell->code_length, (void *)cell->code,
                   cell->raw_patched ? " [raw-patched]" : "");
        }
        return true;
    }
    if (count >= 2 && argument[0] == ':') memmove(argument, argument + 1, strlen(argument));
    if (strcmp(command, ":asm") == 0 && count >= 2)     { rt_builtin_inspect_asm(rt, argument); return true; }
    if (strcmp(command, ":hex") == 0 && count >= 2)     { rt_builtin_inspect_hex(rt, argument); return true; }
    if (strcmp(command, ":binary") == 0 && count >= 2)  { rt_builtin_inspect_binary(rt, argument); return true; }
    if (strcmp(command, ":source") == 0 && count >= 2)  { rt_builtin_inspect_ast(rt, argument); return true; }
    if (strcmp(command, ":all") == 0 && count >= 2)     { rt_builtin_inspect_all(rt, argument); return true; }
    if (strcmp(command, ":history") == 0 && count >= 2) { rt_print_history(rt, argument); return true; }
    if (strcmp(command, ":revert") == 0 && count >= 2) {
        char error[320];
        if (rt_revert_cell(rt, argument, error, sizeof(error))) {
            CodeCell *cell = rt_resolve_cell(rt, argument, NULL, error, sizeof(error));
            printf("reverted %s/%d to v%llu\n", cell ? cell->name : argument, cell ? cell->arity : 0,
                   (unsigned long long)(cell ? cell->version : 0));
        } else {
            fprintf(stderr, "error: %s\n", error);
        }
        return true;
    }
    if (strcmp(command, ":load") == 0 && count >= 2) {
        char error[512];
        if (!rt_run_file(rt, argument, false, NULL, error, sizeof(error))) {
            fprintf(stderr, "error: %s: %s\n", argument, error);
        }
        return true;
    }
    fprintf(stderr, "error: unknown command %s (try :help)\n", command);
    return true;
}

static int run_prompt(Runtime *rt) {
    bool interactive = isatty(STDIN_FILENO) != 0;
    if (interactive) {
        printf("edit_lang (raw 64-bit words, " EDIT_MACHINE_NAME ", %s) - :help or :quit\n",
               rt->dual_mapped ? "dual-mapped W^X" : "mprotect W^X");
    }
    size_t buffer_capacity = 1024;
    size_t buffer_length = 0;
    char *buffer = malloc(buffer_capacity);
    if (!buffer) return 1;
    buffer[0] = '\0';

    char *line = NULL;          /* getline makes it as long as it needs to be */
    size_t line_capacity = 0;
    char error[512];
    for (;;) {
        fflush(stdout); /* keep results and error messages in order when piped */
        if (interactive) {
            fputs(buffer_length == 0 ? "edit> " : " ...> ", stdout);
            fflush(stdout);
        }
        if (getline(&line, &line_capacity, stdin) < 0) {
            if (interactive) fputc('\n', stdout);
            /* the input ended inside a block or parentheses: say what's missing */
            int64_t value = 0;
            if (buffer_length > 0 && !eval_source_chunk(rt, buffer, &value, NULL, error, sizeof(error))) {
                fprintf(stderr, "error: %s\n", error);
            }
            break;
        }
        if (buffer_length == 0) {
            bool quit = false;
            if (handle_prompt_command(rt, line, &quit)) {
                if (quit) break;
                continue;
            }
        }

        size_t line_length = strlen(line);
        if (buffer_length + line_length + 1 >= buffer_capacity) {
            buffer_capacity = (buffer_length + line_length + 1) * 2;
            buffer = realloc(buffer, buffer_capacity);
            if (!buffer) return 1;
        }
        memcpy(buffer + buffer_length, line, line_length + 1);
        buffer_length += line_length;

        if (rt->syntax->incomplete_depth(buffer) > 0) continue;

        bool blank = true;
        for (size_t i = 0; i < buffer_length; i++) {
            if (!isspace((unsigned char)buffer[i])) { blank = false; break; }
        }
        if (!blank) {
            int64_t value = 0;
            bool had_expr = false;
            if (!eval_source_chunk(rt, buffer, &value, &had_expr, error, sizeof(error))) {
                fprintf(stderr, "error: %s\n", error);
            } else if (had_expr) {
                printf("=> %lld\n", (long long)value);
            }
        }
        buffer_length = 0;
        buffer[0] = '\0';
    }

    free(line);
    free(buffer);
    return 0;
}

static int run_file(Runtime *rt, const char *path) {
    char error[512];
    bool ok = rt_run_file(rt, path, true, NULL, error, sizeof(error));
    if (!ok) fprintf(stderr, "edit: %s: %s\n", path, error);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--version") == 0) {
        printf("edit_lang " EDIT_VERSION " (" EDIT_MACHINE_NAME ")\n");
        return 0;
    }
    Runtime rt;
    char error[512];
    if (!rt_init(&rt, error, sizeof(error))) {
        fprintf(stderr, "edit: %s\n", error);
        return 1;
    }

    /* argument(0) is what follows the file: edit_lang FILE HERE..., edit_lang -e CODE HERE... */
    int first_argument = argc >= 2 && (argv[1][0] == '-' || strcmp(argv[1], "run") == 0) ? 3 : 2;
    if (argc > first_argument) {
        rt.arguments = argv + first_argument;
        rt.argument_count = argc - first_argument;
    }

    int status = 0;
    if (argc < 2 || strcmp(argv[1], "repl") == 0) {
        status = run_prompt(&rt);
    } else if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        printf("usage:\n"
               "  %s                          the prompt\n"
               "  %s FILE.edit [ARGUMENT...]  run a file (argument(0) is the first ARGUMENT)\n"
               "  %s -i FILE.edit             run a file, then the prompt\n"
               "  %s -e 'CODE'                run code\n"
               "  %s --version                which edit_lang this is\n", argv[0], argv[0], argv[0], argv[0], argv[0]);
        print_help();
    } else if (strcmp(argv[1], "-e") == 0 && argc >= 3) {
        int64_t value = 0;
        bool had_expr = false;
        if (!eval_source_chunk(&rt, argv[2], &value, &had_expr, error, sizeof(error))) {
            fprintf(stderr, "edit: %s\n", error);
            status = 1;
        }
    } else if (strcmp(argv[1], "-i") == 0 && argc >= 3) {
        run_file(&rt, argv[2]);
        status = run_prompt(&rt);
    } else if (strcmp(argv[1], "run") == 0 && argc >= 3) {
        status = run_file(&rt, argv[2]);
    } else if (argv[1][0] != '-') {
        status = run_file(&rt, argv[1]);
    } else {
        fprintf(stderr, "edit: unknown option '%s' (try --help)\n", argv[1]);
        status = 2;
    }

    rt_destroy(&rt);
    return status;
}
