/* The command line: edit_lang FILE, -e CODE, -i FILE, --build FILE, --version, or nothing for the prompt.
 * It's short, and a good place to see how the parts are used: rt_init, then a file or the prompt, then rt_destroy.
 *
 * This file, main.c, isn't used by other files: the program starts in it. */
#include "edit.h"
#include "prompt.h"
#include "builtins.h"
#include "build.h"

#include <stdlib.h>
#include <string.h>

/* Runs code that isn't in a file: edit_lang -e 'print(5)'. */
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

/* This edit_lang was made by --build: it's the program, and every argument is for the program. */
static int run_built(Runtime *rt, int argc, char **argv) {
    char error[512];
    rt->arguments = argv + 1;   /* no copy: argv is a list of addresses, and this is the same list from its second one on */
    rt->argument_count = argc > 1 ? argc - 1 : 0;
    rt->loaded = true;
    const char *path = built_open(rt, error, sizeof(error));
    if (!path) { fprintf(stderr, "edit: %s: %s\n", argc > 0 ? argv[0] : "?", error); return 1; }
    if (rt_run_file(rt, path, true, NULL, error, sizeof(error))) return 0;
    fprintf(stderr, "edit: %s: %s\n", strrchr(path, '/') + 1, error);
    return 1;
}

/* edit_lang --build FILE.edit [-o NAME] [--target=ARM64], in any order */
static int build(Runtime *rt, int argc, char **argv) {
    const char *path = NULL, *output = NULL, *target = NULL;
    bool ok = true;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc && !output && *argv[i + 1]) output = argv[++i];
        else if (strncmp(argv[i], "--target=", 9) == 0 && !target) target = argv[i] + 9;
        else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc && !target) target = argv[++i];
        else if (argv[i][0] != '-' && !path) path = argv[i];
        else ok = false;
    }
    if (ok && path) return build_program(rt, path, output, target);
    fprintf(stderr, "usage: edit_lang --build FILE.edit [-o NAME] [--target=ARM64 or x86-64]\n");
    return 2;
}

/* Where everything starts: looks at the words on the command line, and then runs a file, a text or the prompt. The first check is for programs
 * made with --build: they have this same main() in them, and all words belong to them. */
int main(int argc, char **argv) {
    rt_plain_addresses();
    if (!built_is_program() && argc >= 2 && strcmp(argv[1], "--version") == 0) {
        printf("edit_lang " EDIT_VERSION " (" EDIT_MACHINE_NAME ")\n");
        return 0;
    }
    Runtime rt;   /* a variable of main and not new memory: it's needed exactly as long as main runs. All others get its address */
    char error[512];
    syntax_is_builtin_call = is_builtin_call;
    if (!rt_init(&rt, error, sizeof(error))) {
        fprintf(stderr, "edit: %s\n", error);
        return 1;
    }

    if (built_is_program()) {
        int status = run_built(&rt, argc, argv);
        rt_destroy(&rt);
        return status;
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
               "  %s --build FILE.edit        make a program of it that runs by itself (-o NAME names it)\n"
               "      --target=ARM64                 for another processor than this one: ARM64 or x86-64\n"
               "  %s --version                which edit_lang this is\n", argv[0], argv[0], argv[0], argv[0], argv[0], argv[0]);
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
    } else if (strcmp(argv[1], "--build") == 0) {
        status = build(&rt, argc, argv);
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
