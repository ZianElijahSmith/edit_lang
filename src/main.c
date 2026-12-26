#include "edit.h"
#include "prompt.h"
#include "builtins.h"

#include <stdlib.h>
#include <string.h>

static bool run_text(Runtime *rt, const char *source, char *error, size_t error_size) {
    Program program;
    if (!rt->syntax->parse(source, &program, error, error_size)) return false;
    bool ok = rt_run_program(rt, &program, NULL, error, error_size);
    program_free(&program);
    return ok;
}

/* "loaded": the file is the program. With -i it's only what the prompt starts with. */
static int run_file(Runtime *rt, const char *path, bool loaded) {
    char error[512];
    rt->loaded = loaded;
    bool ok = rt_run_file(rt, path, true, NULL, error, sizeof(error));
    if (!ok && show_exit(rt)) return 0;   /* only before a prompt */
    if (!ok) fprintf(stderr, "edit: %s: %s\n", path, error);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    rt_plain_addresses();
    if (argc >= 2 && strcmp(argv[1], "--version") == 0) {
        printf("edit_lang " EDIT_VERSION " (" EDIT_MACHINE_NAME ")\n");
        return 0;
    }
    Runtime rt;
    char error[512];
    syntax_is_builtin_call = is_builtin_call;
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
        putchar('\n');
        help_show_all();
    } else if (strcmp(argv[1], "-e") == 0 && argc >= 3) {
        if (!run_text(&rt, argv[2], error, sizeof(error))) {
            fprintf(stderr, "edit: %s\n", error);
            status = 1;
        }
    } else if (strcmp(argv[1], "-i") == 0 && argc >= 3) {
        rt.at_prompt = true;
        run_file(&rt, argv[2], false);
        status = run_prompt(&rt);
    } else if (strcmp(argv[1], "run") == 0 && argc >= 3) {
        status = run_file(&rt, argv[2], true);
    } else if (argv[1][0] != '-') {
        status = run_file(&rt, argv[1], true);
    } else {
        fprintf(stderr, "edit: unknown option '%s' (try --help)\n", argv[1]);
        status = 2;
    }

    rt_destroy(&rt);
    return status;
}
