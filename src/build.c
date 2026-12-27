/* edit_lang --build FILE.edit [-o NAME] [--target=ARM64]: makes a program that runs by itself, without edit_lang on the computer.
 *
 *   1. Finds the files: FILE.edit, and every file that it loads or imports.
 *   2. Compiles them, as always, but nothing runs. While rt->image is there, image.c gets a copy of all the machine code.
 *      A call of a function that none of these files has gets a warning.
 *   3. executable.c puts that code in a copy of edit_lang's own file, which has the builtins in it. For another processor it takes the
 *      edit_lang for that one, from a folder named "targets".
 *
 * And when such a program starts, main() calls built_open. From then on runtime.c takes the program's files out of the image, and nothing
 * has to be read or compiled.
 *
 * This file, build.c, is used by main.c and packages.c. What they use is declared in build.h. */
#include "build.h"
#include "backend.h"
#include "builtins.h"
#include "executable.h"
#include "image.h"
#include "packages.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------- Running a built program ---------- */

/* Is this a program made with --build, and not edit_lang itself? main asks this first. */
bool built_is_program(void) { return executable_has_program(); }

/* Its files are where they'd be if they lay next to the program. So __file__ leads to what does lie there. */
const char *built_open(Runtime *rt, char *error, size_t error_size) {
    const uint8_t *tables, *code;
    size_t tables_length, code_length;
    executable_get_image(&tables, &tables_length, &code, &code_length);
    return image_open(rt, tables, tables_length, code, code_length, executable_folder(), error, error_size) ? image_first_file() : NULL;
}

/* ---------- The files of the program ---------- */

/* const, because the first file's texts belong to the command line. Those of the others are new memory, but nobody frees them: they're
 * needed until the program is made, and then edit_lang ends. */
typedef struct {
    const char *name;    /* from the folder of the first file: "lib/tools.edit"; or from the root folder: "/home/..." */
    const char *place;   /* where it is on this computer */
} BuiltFile;

static BuiltFile *g_files;
static size_t     g_file_count;

/* Adds a file to those that belong to the program. */
static void add_file(BuiltFile file) {
    BuiltFile *grown = realloc(g_files, (g_file_count + 1) * sizeof(BuiltFile));
    if (!grown) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    g_files = grown;
    g_files[g_file_count++] = file;
}

/* Two things that a program can ask about itself while it runs. If it does, they have to go in too. */
static bool g_uses_source, g_uses_listings;

/* A call in one of the files. When all files are compiled, warn_about_calls looks if there's such a function.
 * callee is a copy in the struct itself: the tree that the name comes from is freed as soon as its file is compiled. The name of the file
 * stays, so there an address is enough. */
typedef struct {
    char        callee[EDIT_MAX_NAME];
    int         arity, line;
    const char *file;
} FoundCall;

static FoundCall *g_calls;
static size_t     g_call_count, g_call_capacity;

/* The texts that the program gives to rewrite, one after the other: functions that they make aren't missing. */
static char *g_rewritten;

typedef struct { Runtime *rt; const char *from, *name; } Search;   /* the file that's read now: its place and its name */

/* A new text made of two. */
static char *join_text(const char *a, size_t length, const char *b) {
    char *made = malloc(length + strlen(b) + 1);
    if (!made) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    memcpy(made, a, length);
    strcpy(made + length, b);
    return made;
}

/* "lib/./a/../tools.edit" -> "lib/tools.edit". "../tools.edit" keeps its dots: it's outside the folder of the program.
 * The text is changed where it is. That works because the result is never longer. */
static void shorten(char *name) {
    char *end = name + (name[0] == '/'), *start = end;
    for (const char *part = end; *part;) {
        size_t size = strcspn(part, "/");
        bool more = part[size] == '/';          /* asked first: the result is written over the same memory */
        const char *next = part + size + more;
        bool up = size == 2 && part[0] == '.' && part[1] == '.';
        char *last = end;                       /* where the part before this one starts */
        while (last > start && last[-1] == '/') last--;
        while (last > start && last[-1] != '/') last--;
        bool can_go_up = end > start && strncmp(last, "../", 3) != 0;
        if (size == 0 || (size == 1 && part[0] == '.')) { }
        else if (up && can_go_up) end = last;
        else if (up && name[0] == '/') { }
        else { memmove(end, part, size); end += size; if (more) *end++ = '/'; }
        part = next;
    }
    if (end > start && end[-1] == '/') end--;
    *end = '\0';
}

/* A load_file in the source: that file has to come along. If its path is only worked out when the program runs, nobody can know now which file
 * it'll be, and a note says so. */
static void found_load(const Expr *call, const Search *search) {
    const Expr *path = call->as.call.args.count == 1 ? call->as.call.args.items[0] : NULL;
    if (!path) return;
    if (path->kind != EXPR_STRING) {
        fprintf(stderr, "edit: %s: line %d: this load_file gets its path while the program runs, so that file can't be put in: the program will look for it next to itself\n",
                search->name, call->line);
        return;
    }
    const char *wanted = path->as.string_value;
    const char *slash = wanted[0] == '/' ? NULL : strrchr(search->from, '/');
    char *place = join_text(search->from, slash ? (size_t)(slash - search->from) + 1 : 0, wanted);
    slash = wanted[0] == '/' ? NULL : strrchr(search->name, '/');
    char *name = join_text(search->name, slash ? (size_t)(slash - search->name) + 1 : 0, wanted);
    shorten(name);
    for (size_t i = 0; i < g_file_count; i++) {
        if (strcmp(g_files[i].name, name) == 0) { free(place); free(name); return; }
    }
    if (access(place, F_OK) != 0) {   /* maybe the program has a try around it, or it writes that file first */
        fprintf(stderr, "edit: %s: line %d: load_file(\"%s\"): %s, so it isn't put in: the program will look for it next to itself\n",
                search->name, call->line, wanted, strerror(errno));
        free(place);
        free(name);
        return;
    }
    add_file((BuiltFile){ .name = name, .place = place });
}

/* import money: the file goes in as "packages/money.edit", wherever it was on this computer. When the program runs, that is one of
 * the places where find_package looks. Only a file next to the one that imports it stays next to it. */
static void found_import(const Expr *call, const Search *search) {
    const Expr *wanted = call->as.call.args.count == 1 ? call->as.call.args.items[0] : NULL;
    if (!wanted || wanted->kind != EXPR_STRING) return;
    PackageFile found;
    char error[1000];
    if (!find_package(search->rt, wanted->as.string_value, rt_full_path(search->rt, search->from), rt_full_path(search->rt, g_files[0].place), &found, error, sizeof(error))) {
        fprintf(stderr, "edit: %s: line %d: import %s: %s, so it isn't put in\n", search->name, call->line, wanted->as.string_value, error);
        return;
    }
    const char *slash = strrchr(search->name, '/');
    char *name = found.beside ? join_text(search->name, slash ? (size_t)(slash - search->name) + 1 : 0, found.tail)
                              : join_text("packages/", strlen("packages/"), found.tail);
    for (size_t i = 0; i < g_file_count; i++) {
        if (strcmp(g_files[i].name, name) == 0) { free(name); return; }
    }
    add_file((BuiltFile){ .name = name, .place = copy_string(found.path) });
}

/* source(:f) and the like: the machine code isn't enough for these. The person who builds the program should know that its source is in it. */
static void found_question(const Expr *call, const Search *search) {
    static const char *const SOURCE[] = { "source", "inspect_ast", "inspect_all", "rename", "revert", "snapshot" };
    const char *callee = call->as.call.callee;
    if (strcmp(callee, "inspect_asm") == 0 || strcmp(callee, "inspect_all") == 0) g_uses_listings = true;
    for (size_t i = 0; i < sizeof(SOURCE) / sizeof(SOURCE[0]) && !g_uses_source; i++) {
        if (strcmp(callee, SOURCE[i]) != 0) continue;
        g_uses_source = true;
        fprintf(stderr, "edit: %s: line %d: %s needs the source of functions while the program runs, so that goes in too\n", search->name, call->line, callee);
    }
}

/* Remembers a call for warn_about_calls, once for each function: the first place is enough. */
static void found_call(const Expr *call, const Search *search) {
    const char *callee = call->as.call.callee;
    int arity = (int)call->as.call.args.count;
    if (is_builtin_name(callee)) return;
    for (size_t i = 0; i < g_call_count; i++) if (g_calls[i].arity == arity && strcmp(g_calls[i].callee, callee) == 0) return;
    if (g_call_count == g_call_capacity) {
        g_call_capacity = g_call_capacity ? g_call_capacity * 2 : 64;
        g_calls = realloc(g_calls, g_call_capacity * sizeof(FoundCall));
        if (!g_calls) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    }
    FoundCall *found = &g_calls[g_call_count++];
    snprintf(found->callee, sizeof(found->callee), "%s", callee);
    found->arity = arity;
    found->line = call->line;
    found->file = search->name;
}

/* rewrite("def fresh(x) do: x + 1"): keeps the text, if it's written out. */
static void found_rewrite(const Expr *call) {
    const Expr *text = call->as.call.args.count > 0 ? call->as.call.args.items[0] : NULL;
    if (!text || text->kind != EXPR_STRING) return;
    char *with_line = join_text("\n", 1, text->as.string_value);
    char *longer = join_text(g_rewritten ? g_rewritten : "", g_rewritten ? strlen(g_rewritten) : 0, with_line);
    free(with_line);
    free(g_rewritten);
    g_rewritten = longer;
}

/* Is there "def name(" in one of those texts? */
static bool is_rewritten(const char *name) {
    char start[EDIT_MAX_NAME + 8];
    snprintf(start, sizeof(start), "def %s(", name);
    return g_rewritten && strstr(g_rewritten, start);
}

/* gret("Mel"), where only greet is defined. That's no mistake for certain: the program can still make gret before it gets there. So this
 * only warns, and the program is made all the same. */
static void warn_about_calls(Runtime *rt) {
    for (size_t i = 0; i < g_call_count; i++) {
        const FoundCall *call = &g_calls[i];
        const CodeCell *cell = rt_find_cell(rt, call->callee, call->arity), *other = rt_find_cell_by_name(rt, call->callee);
        if ((cell && cell->ast) || is_rewritten(call->callee)) continue;
        char hint[EDIT_MAX_NAME * 2 + 64];
        if (cell && cell->named_like_variable) snprintf(hint, sizeof(hint), " (%s is a variable: %s.(...) calls the function in it)", call->callee, call->callee);
        else if (other && other->ast) snprintf(hint, sizeof(hint), " (there's %s/%d)", other->name, other->arity);
        else hint_for_call(rt, call->callee, hint, sizeof(hint));
        fprintf(stderr, "edit: %s: line %d: warning: there's no function %s/%d%s. The program stops here with an error, unless it makes one first\n",
                call->file, call->line, call->callee, call->arity, hint);
    }
}

/* Looks for load_file, import, source and calls everywhere in a tree.
 * context is a Search. It's a void * because expr_each_child takes any function like this one, and hands it an address that only the
 * function itself understands. */
static void search_tree(void *context, const Expr *expr) {
    if (!expr) return;
    if (expr->kind == EXPR_CALL) {
        if (strcmp(expr->as.call.callee, "load_file") == 0) found_load(expr, context);
        else if (strcmp(expr->as.call.callee, "import") == 0) found_import(expr, context);
        else found_question(expr, context);
        if (strcmp(expr->as.call.callee, "rewrite") == 0) found_rewrite(expr);
        found_call(expr, context);
    }
    expr_each_child(expr, search_tree, context);
}

/* Reads file number "index", puts the files that it loads on the list, and compiles it without running it. Then the same with those files: in the
 * order in which they'd be loaded when the program runs, because a file can use what the ones before it made.
 * It takes the number of the file and not a BuiltFile *: the list grows meanwhile, and realloc can move it. An old address would then point
 * to memory that's gone. */
static bool compile_file(Runtime *rt, size_t index) {
    char error[512];
    char *text = NULL;
    size_t length = 0;
    const char *name = g_files[index].name, *place = g_files[index].place;
    size_t first_new = g_file_count;
    Program program;
    bool ok = rt_read_text(place, &text, &length, error, sizeof(error)) && rt->syntax->parse(text, &program, error, sizeof(error));
    free(text);
    if (ok) {
        Search search = { .rt = rt, .from = place, .name = name };
        for (size_t i = 0; i < program.top_stmts.count; i++) search_tree(&search, program.top_stmts.items[i]);
        for (size_t i = 0; i < program.def_count; i++) {
            for (size_t k = 0; k < program.defs[i]->clause_count; k++) {
                search_tree(&search, program.defs[i]->clauses[k].guard);
                search_tree(&search, program.defs[i]->clauses[k].body);
            }
        }
        image_start_file(rt, index, name);
        const char *shown = index == 0 ? NULL : (const char *)(uintptr_t)rt_intern_string(rt, name);
        ok = rt_compile_program(rt, &program, shown, image_file_path(rt, name), error, sizeof(error));
        program_free(&program);
    }
    if (!ok) { fprintf(stderr, "edit: %s: %s\n", place, error); return false; }
    size_t after = g_file_count;   /* the list grows meanwhile */
    for (size_t i = first_new; i < after; i++) if (!compile_file(rt, i)) return false;
    return true;
}

/* ---------- For which processor ---------- */

/* The places where an edit_lang for another processor can be: next to this one, where "make" puts it; and where "make install" does. */
static bool target_path(int which, const char *machine, char *path, size_t size) {
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (which == 0) snprintf(path, size, "%s/targets/edit_lang-%s", executable_folder(), machine);
    else if (which == 1) snprintf(path, size, "%s/../share/edit_lang/targets/edit_lang-%s", executable_folder(), machine);
    else if (which == 2 && data && *data) snprintf(path, size, "%s/edit_lang/targets/edit_lang-%s", data, machine);
    else if (which == 2 && home && *home) snprintf(path, size, "%s/.local/share/edit_lang/targets/edit_lang-%s", home, machine);
    else return false;
    return true;
}

/* The edit_lang that goes into the program. */
static uint8_t *find_engine(const Backend *backend, size_t *length, char *error, size_t error_size) {
    if (backend == backend_here()) return executable_read_engine(NULL, backend->machine, length, error, error_size);
    char path[PATH_MAX + 100];
    for (int which = 0; target_path(which, backend->machine, path, sizeof(path)); which++) {
        if (access(path, F_OK) == 0) return executable_read_engine(path, backend->machine, length, error, error_size);
    }
    target_path(0, backend->machine, path, sizeof(path));
    snprintf(error, error_size, "a program for %s needs an edit_lang for %s in it, and there's none here. \"make targets\" in edit's source folder makes %s. "
             "README.md says what it needs, under \"Programs for another processor\"", backend->machine, backend->machine, path);
    return NULL;
}

/* ---------- Writing the program ---------- */

/* Are these two paths the same file? Nobody should overwrite their own source. */
static bool same_file(const char *a, const char *b) {
    struct stat one, other;
    return stat(a, &one) == 0 && stat(b, &other) == 0 && one.st_dev == other.st_dev && one.st_ino == other.st_ino;
}

/* Writes the file under another name first and then renames it. So there's never half a program, and one that's running can be replaced. */
static bool write_file(const char *output, const uint8_t *bytes, size_t length, char *error, size_t error_size) {
    char other[PATH_MAX + 32];
    /* a pid_t has no letter of its own in printf, so it goes in as a long */
    snprintf(other, sizeof(other), "%s.%ld.tmp", output, (long)getpid());
    int file = open(other, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0777);
    FILE *to = file >= 0 ? fdopen(file, "wb") : NULL;
    if (!to) { snprintf(error, error_size, "%s: %s", output, strerror(errno)); return false; }
    bool ok = fwrite(bytes, 1, length, to) == length;
    ok = fclose(to) == 0 && ok && rename(other, output) == 0;
    if (!ok) { snprintf(error, error_size, "%s: %s", output, strerror(errno)); unlink(other); }
    return ok;
}

/* Is there something at "output" that shouldn't be overwritten? Says so. */
static bool is_in_the_way(const char *output) {
    struct stat there;
    if (stat(output, &there) == 0 && !S_ISREG(there.st_mode)) {
        fprintf(stderr, "edit: --build: %s is %s: choose another name with -o NAME\n", output, S_ISDIR(there.st_mode) ? "a folder" : "not an ordinary file");
        return true;
    }
    bool own = false;
    const char *self;
    for (int which = 0; (self = executable_own_path(which)); which++) own = own || same_file(output, self);
    for (size_t i = 0; i < g_file_count; i++) own = own || same_file(output, g_files[i].place);
    if (own) fprintf(stderr, "edit: --build: this would write over %s itself: choose another name with -o NAME\n", output);
    return own;
}

/* edit_lang --build FILE. */
int build_program(Runtime *rt, const char *path, const char *output, const char *target) {
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    char made[PATH_MAX];
    if (!output) {
        size_t length = strlen(name);
        if (length <= 5 || strcmp(name + length - 5, ".edit") != 0) {
            fprintf(stderr, "edit: --build: %s doesn't end in .edit, so say what to call the program: --build %s -o NAME\n", path, path);
            return 2;
        }
        snprintf(made, sizeof(made), "%.*s", (int)(length - 5), name);
        output = made;
    }
    const Backend *backend = target ? backend_find(target) : backend_here();
    if (!backend) { fprintf(stderr, "edit: --build: --target=%s: edit makes programs for x86-64 and for ARM64\n", target); return 2; }

    /* From here on the code is for the target. It's put in memory as always, but nothing calls it. */
    rt->backend = backend;
    rt->loaded = true;   /* the __loaded__ of the program */
    image_start(rt);
    add_file((BuiltFile){ .name = name, .place = path });
    if (!compile_file(rt, 0) || is_in_the_way(output)) return 1;
    warn_about_calls(rt);

    char error[2 * PATH_MAX + 600];
    Image image;
    size_t engine_length = 0, length = 0;
    uint8_t *engine = NULL, *program = NULL;
    bool ok = image_finish(rt, g_uses_source, g_uses_listings, &image, error, sizeof(error));
    if (ok) engine = find_engine(backend, &engine_length, error, sizeof(error));
    if (engine) program = executable_make(engine, engine_length, &image, &length, error, sizeof(error));
    ok = program && write_file(output, program, length, error, sizeof(error));
    free(program);
    free(engine);
    free(image.tables);
    free(image.code);
    free(image.symbols);
    if (!ok) { fprintf(stderr, "edit: --build: %s\n", error); return 1; }

    bool here = backend == backend_here();
    printf("made %s%s%s from %s", output, here ? "" : " for ", here ? "" : backend->machine, g_files[0].name);
    for (size_t i = 1; i < g_file_count; i++) printf("%s%s", i + 1 < g_file_count ? ", " : " and ", g_files[i].name);
    if (here) printf(" (run it with %s%s)\n", strchr(output, '/') ? "" : "./", output);
    else printf(" (it runs on Linux on %s)\n", backend->machine);
    return 0;
}
