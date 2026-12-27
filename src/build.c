/* edit_lang --build FILE.edit: makes a program that runs by itself, without edit_lang on the computer.
 *
 * The program is a copy of edit_lang, with the text of FILE.edit and of every file that it loads or imports behind it. A program can
 * rewrite itself, and for that it needs the compiler while it runs: so the compiler comes along. When it starts, it
 * compiles its files, as edit_lang FILE.edit does.
 *
 *   edit_lang, all of its bytes; in g_built, where the rest is
 *   "edit files 1\n\0\0\0", then for each file: two lengths, its name and a 0, its text and a 0 */
#include "build.h"
#include "packages.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <unistd.h>

/* In edit_lang itself, the offset is 0. --build looks for the mark in the copy, and writes both numbers behind it. The
 * mark may be in the program only once, so nothing else may write it out. volatile: the numbers aren't what the C compiler sees. */
typedef struct { char mark[32]; uint64_t offset, length; } Built;
static const volatile Built g_built = { "\x7f" "edit_lang: a program in here?\n", 0, 0 };

static const char FILES_START[16] = "edit files 1\n";

typedef struct {
    const char *name;    /* from the folder of the first file: "lib/tools.edit"; or from the root folder: "/home/..." */
    const char *place;   /* build: where it is on this computer. In a built program: where it would be */
    const char *text;
    size_t      length;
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

/* ---------- The file this program was started from ---------- */

/* In Termux, /proc/self/exe can be Android's own program that starts programs, so there's more than one place to look. */
static const char *own_path(int which) {
    Dl_info about;
    if (which == 0) return "/proc/self/exe";
    if (which == 1) return (const char *)getauxval(AT_EXECFN);
    return dladdr((const void *)&g_built, &about) ? about.dli_fname : NULL;
}

/* The path of this program itself. */
static const char *own_real_path(int which) {   /* without links, to know its folder */
    static char kept[PATH_MAX];
    const char *path = own_path(which);
    if (!path || !realpath(path, kept)) snprintf(kept, sizeof(kept), "%s", path ? path : "");
    return kept;
}
#define OWN_PATHS 3

/* Reads a part of a file. Linux may give less than was asked for, so it goes on until everything is there. */
static bool read_part(int file, void *to, size_t length, uint64_t offset) {
    for (size_t done = 0; done < length;) {
        ssize_t count = pread(file, (char *)to + done, length - done, (off_t)(offset + done));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        done += (size_t)count;
    }
    return true;
}

/* ---------- Running a built program ---------- */

/* Is this a program made with --build, and not edit_lang itself? main asks this first. */
bool built_is_program(void) { return g_built.offset != 0; }

/* Reads the list of files behind the program, and checks every length in it. */
static bool take_files(const char *bytes, size_t length) {
    size_t at = sizeof(FILES_START);
    if (length < at || memcmp(bytes, FILES_START, at) != 0) return false;
    while (at < length) {
        uint64_t sizes[2];
        if (length - at < sizeof(sizes)) return false;
        memcpy(sizes, bytes + at, sizeof(sizes));
        at += sizeof(sizes);
        if (sizes[0] >= length - at || sizes[1] >= length - at - sizes[0] - 1) return false;
        BuiltFile file = { .name = bytes + at, .text = bytes + at + sizes[0] + 1, .length = sizes[1] };
        if (file.name[sizes[0]] || file.text[sizes[1]]) return false;
        add_file(file);
        at += sizes[0] + sizes[1] + 2;
    }
    return g_file_count > 0;
}

/* Takes the files out, and gives the name of the one to start with. */
const char *built_open(Runtime *rt, char *error, size_t error_size) {
    size_t length = g_built.length;
    char *bytes = malloc(length ? length : 1);   /* stays: the texts are in it */
    for (int which = 0; bytes && which < OWN_PATHS; which++) {
        const char *path = own_path(which);
        int file = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
        if (file < 0) continue;
        bool there = read_part(file, bytes, length, g_built.offset) && take_files(bytes, length);
        close(file);
        if (!there) { g_file_count = 0; continue; }
        /* Its files are where they'd be if they lay next to the program. So __file__ leads to what does lie there. */
        const char *real = own_real_path(which), *slash = strrchr(real, '/');
        for (size_t i = 0; i < g_file_count; i++) {
            char place[2 * PATH_MAX];
            snprintf(place, sizeof(place), "%.*s/%s", slash ? (int)(slash - real) : 0, real, g_files[i].name);
            g_files[i].place = rt_full_path(rt, g_files[i].name[0] == '/' ? g_files[i].name : place);
        }
        return g_files[0].place;
    }
    free(bytes);
    snprintf(error, error_size, "the program that was in this file isn't there any more (strip takes it away): build it again");
    return NULL;
}

/* The text of a file in the program, or NULL. load_file and import ask here before they look on the disk. */
const char *built_file(const char *full, const char **shown, size_t *number) {
    if (!built_is_program()) return NULL;
    for (size_t i = 0; i < g_file_count; i++) {
        if (strcmp(g_files[i].place, full) != 0) continue;
        *shown = g_files[i].name;
        *number = i + 1;
        return g_files[i].text;
    }
    return NULL;
}

/* ---------- Which files a program loads ---------- */

typedef struct { Runtime *rt; const char *from, *name; } Search;   /* the file that's read now: its place and its name */

/* A new text made of two. */
static char *join_text(const char *a, size_t length, const char *b) {
    char *made = malloc(length + strlen(b) + 1);
    if (!made) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    memcpy(made, a, length);
    strcpy(made + length, b);
    return made;
}

/* "lib/./a/../tools.edit" -> "lib/tools.edit". "../tools.edit" keeps its dots: it's outside the folder of the program. */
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

/* Looks for load_file and import everywhere in a tree. */
static void search_loads(void *context, const Expr *expr) {
    if (!expr) return;
    if (expr->kind == EXPR_CALL && strcmp(expr->as.call.callee, "load_file") == 0) found_load(expr, context);
    if (expr->kind == EXPR_CALL && strcmp(expr->as.call.callee, "import") == 0) found_import(expr, context);
    expr_each_child(expr, search_loads, context);
}

/* Reads file number "index", puts the files that it loads on the list, and compiles it without running it. */
static bool read_and_check(Runtime *rt, size_t index) {
    char error[512];
    char *text = NULL;
    size_t length = 0;
    const char *name = g_files[index].name, *place = g_files[index].place;
    bool ok = rt_read_text(place, &text, &length, error, sizeof(error));
    Program program;
    if (ok && (ok = rt->syntax->parse(text, &program, error, sizeof(error)))) {
        Search search = { .rt = rt, .from = place, .name = name };
        for (size_t i = 0; i < program.def_count; i++) {
            for (size_t k = 0; k < program.defs[i]->clause_count; k++) {
                search_loads(&search, program.defs[i]->clauses[k].guard);
                search_loads(&search, program.defs[i]->clauses[k].body);
            }
        }
        for (size_t i = 0; i < program.top_stmts.count; i++) search_loads(&search, program.top_stmts.items[i]);
        ok = rt_check_program(rt, &program, index == 0, place, error, sizeof(error));
        program_free(&program);
    }
    if (!ok) { fprintf(stderr, "edit: %s: %s\n", place, error); free(text); return false; }
    g_files[index].text = text;
    g_files[index].length = length;
    return true;
}

/* ---------- Writing the program ---------- */

/* Are these two paths the same file? Nobody should overwrite their own source. */
static bool same_file(const char *a, const char *b) {
    struct stat one, other;
    return stat(a, &one) == 0 && stat(b, &other) == 0 && one.st_dev == other.st_dev && one.st_ino == other.st_ino;
}

/* All the bytes of edit_lang, and in them the place of the mark. */
static char *read_self(size_t *length, size_t *mark) {
    char needle[sizeof(g_built.mark)];
    for (size_t i = 0; i < sizeof(needle); i++) needle[i] = g_built.mark[i];
    for (int which = 0; which < OWN_PATHS; which++) {
        const char *path = own_path(which);
        int file = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
        struct stat about;
        if (file < 0) continue;
        char *bytes = fstat(file, &about) == 0 && about.st_size > 0 ? malloc((size_t)about.st_size) : NULL;
        bool ok = bytes && read_part(file, bytes, (size_t)about.st_size, 0);
        close(file);
        char *found = ok ? memmem(bytes, (size_t)about.st_size, needle, sizeof(needle)) : NULL;
        size_t place = found ? (size_t)(found - bytes) : 0, after = place + sizeof(needle);
        if (found && !memmem(bytes + after, (size_t)about.st_size - after, needle, sizeof(needle))) {
            *length = (size_t)about.st_size;
            *mark = place;
            return bytes;
        }
        free(bytes);
    }
    return NULL;
}

/* Writes a copy of edit_lang with the files behind it. It's written under another name first and then renamed, so there's never half a program. */
static bool write_program(const char *output, char *error, size_t error_size) {
    size_t length = 0, mark = 0;
    char *self = read_self(&length, &mark);
    if (!self) { snprintf(error, error_size, "can't read edit_lang's own file to make a copy of it"); return false; }

    char *files = NULL;
    size_t files_length = 0;
    FILE *out = open_memstream(&files, &files_length);
    if (!out) { free(self); snprintf(error, error_size, "out of memory"); return false; }
    fwrite(FILES_START, 1, sizeof(FILES_START), out);
    for (size_t i = 0; i < g_file_count; i++) {
        uint64_t sizes[2] = { strlen(g_files[i].name), g_files[i].length };
        fwrite(sizes, sizeof(sizes), 1, out);
        fwrite(g_files[i].name, 1, sizes[0] + 1, out);
        fwrite(g_files[i].text, 1, sizes[1] + 1, out);
    }
    bool ok = fclose(out) == 0;
    uint64_t where[2] = { length, files_length };
    memcpy(self + mark + offsetof(Built, offset), where, sizeof(where));

    /* Written under another name first: a program that's running can't be overwritten, but it can be replaced. */
    char other[PATH_MAX + 32];
    snprintf(other, sizeof(other), "%s.%ld.tmp", output, (long)getpid());
    int file = ok ? open(other, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0777) : -1;
    FILE *to = file >= 0 ? fdopen(file, "wb") : NULL;
    if (!to) snprintf(error, error_size, "%s: %s", output, strerror(errno));
    else {
        ok = fwrite(self, 1, length, to) == length && fwrite(files, 1, files_length, to) == files_length;
        ok = fclose(to) == 0 && ok && rename(other, output) == 0;
        if (!ok) { snprintf(error, error_size, "%s: %s", output, strerror(errno)); unlink(other); }
    }
    free(files);
    free(self);
    return to && ok;
}

/* edit_lang --build FILE. */
int build_program(Runtime *rt, const char *path, const char *output) {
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

    add_file((BuiltFile){ .name = name, .place = path });
    for (size_t i = 0; i < g_file_count; i++) if (!read_and_check(rt, i)) return 1;   /* the list grows meanwhile */

    struct stat there;
    if (stat(output, &there) == 0 && !S_ISREG(there.st_mode)) {
        fprintf(stderr, "edit: --build: %s is %s: choose another name with -o NAME\n", output, S_ISDIR(there.st_mode) ? "a folder" : "not an ordinary file");
        return 1;
    }
    bool own = false;
    for (int which = 0; which < OWN_PATHS; which++) { const char *self = own_path(which); own = own || (self && same_file(output, self)); }
    for (size_t i = 0; i < g_file_count; i++) own = own || same_file(output, g_files[i].place);
    if (own) {
        fprintf(stderr, "edit: --build: this would write over %s itself: choose another name with -o NAME\n", output);
        return 1;
    }

    char error[PATH_MAX + 200];
    if (!write_program(output, error, sizeof(error))) { fprintf(stderr, "edit: --build: %s\n", error); return 1; }
    printf("made %s from %s", output, g_files[0].name);
    for (size_t i = 1; i < g_file_count; i++) printf("%s%s", i + 1 < g_file_count ? ", " : " and ", g_files[i].name);
    printf(" (run it with %s%s)\n", strchr(output, '/') ? "" : "./", output);
    return 0;
}
