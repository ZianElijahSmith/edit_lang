/* Packages: which file does "import money" mean?
 *
 * A package is a file money.edit, or a folder "money" with a file money.edit in it (then other files can lie next to that one).
 * It's an ordinary edit file, so there's nothing to register and nothing to configure. These folders are searched, in this order:
 *
 *   1. the folder of the file that has the import in it
 *   2. "packages", in the folder of the program that was started
 *   3. each folder in EDIT_PATH (a setting of the shell; a colon between two folders, as in PATH)
 *   4. ~/.local/share/edit_lang/packages, for the packages of all your programs
 *
 * The first file that is there wins, so a project can bring its own version of a package along.
 *
 * Who uses this: rt_builtin_import (runtime.c) while a program runs, and build.c, which puts the same files in a program that
 * --build makes. Both have to come to the same answer. That's why the search is here, once.
 *
 * This file, packages.c, is used by build.c and runtime.c. What they use is declared in packages.h. */
#include "packages.h"
#include "build.h"
#include "image.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* A name is made of letters, digits, _ and -, with a / between a folder and what's in it: "money", "shop/money". Everything else
 * is refused. So a name can't lead out of the folders above with "../", and what a program imports can be read in its text. */
static bool good_name(const char *name, char *error, size_t error_size) {
    size_t length = strlen(name);
    if (length > 5 && strcmp(name + length - 5, ".edit") == 0) {
        snprintf(error, error_size, "a package's name goes without the .edit: import %.*s", (int)(length - 5 < 100 ? length - 5 : 100), name);
        return false;
    }
    bool part_starts = true;   /* at the start of the name, and after each / */
    for (const char *c = name; *c; c++) {
        /* isalnum wants 0 to 255. A letter like é has bytes above 127, and as a char they're negative on x86-64. C doesn't say what isalnum
         * does with those */
        bool plain = isalnum((unsigned char)*c) || *c == '_' || *c == '-';
        if (!plain && !(*c == '/' && !part_starts)) {
            snprintf(error, error_size, "a package's name has letters, digits, _ and -, with a / between a folder and what's in it. load_file(\"...\") takes any path");
            return false;
        }
        part_starts = *c == '/';
    }
    if (part_starts) snprintf(error, error_size, "a package's name is missing here: import money, or import \"shop/money\"");
    return !part_starts;
}

/* Is there a file here? In a program that --build made, the files that it brought along are asked first (inside: only those). */
static bool file_is_there(const char *path, bool inside) {
    struct stat about;
    if (inside) return image_find_file(path, NULL) > 0;
    return stat(path, &about) == 0 && !S_ISDIR(about.st_mode);
}

/* Looks for money.edit and money/money.edit in one folder ("" is the one you're in).
 * The folder comes with its length, because it can be a part of a longer text: one folder of EDIT_PATH, or the start of a file's path.
 * There's no 0 behind it then. */
static bool look_in(const char *folder, size_t length, const char *name, bool inside, PackageFile *found) {
    const char *slash = strrchr(name, '/'), *last = slash ? slash + 1 : name;
    for (int form = 0; form < 2; form++) {
        /* int: snprintf gives -1 for an error, or how long the text would have been. If that's too long for the array, it was cut off */
        int size = form == 0 ? snprintf(found->tail, sizeof(found->tail), "%s.edit", name)
                             : snprintf(found->tail, sizeof(found->tail), "%s/%s.edit", name, last);
        if (size < 0 || (size_t)size >= sizeof(found->tail)) return false;
        /* the * in %.*s takes its length as an int, not as a size_t */
        size = snprintf(found->path, sizeof(found->path), "%.*s%s%s", (int)length, folder, length && folder[length - 1] != '/' ? "/" : "", found->tail);
        if (size < 0 || (size_t)size >= sizeof(found->path)) return false;
        if (file_is_there(found->path, inside)) return true;
    }
    return false;
}

/* The folder of a file, with the / at its end: "" for a file without one */
static size_t folder_length(const char *file) {
    const char *slash = file ? strrchr(file, '/') : NULL;
    return slash ? (size_t)(slash - file) + 1 : 0;
}

/* Looks through all the places above, and takes the first file there is. If there's none, the error names every place, so nobody has to guess
 * where to put it. */
bool find_package(Runtime *rt, const char *name, const char *from, const char *program, PackageFile *found, char *error, size_t error_size) {
    if (!good_name(name, error, error_size)) return false;
    /* At the prompt there's no file. The current folder takes its place: "x" is just any name in it. */
    if (!from) from = rt_full_path(rt, "x");
    if (!program) program = rt_full_path(rt, "x");

    char beside_program[PACKAGE_PATH_MOST], personal[PACKAGE_PATH_MOST] = "";
    int size = snprintf(beside_program, sizeof(beside_program), "%.*spackages", (int)folder_length(program), program);
    if (size < 0 || (size_t)size >= sizeof(beside_program)) beside_program[0] = '\0';   /* cut off, it would be another folder: don't look there */
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME"), *listed = getenv("EDIT_PATH");
    if (data && *data) snprintf(personal, sizeof(personal), "%s/edit_lang/packages", data);
    else if (home && *home) snprintf(personal, sizeof(personal), "%s/.local/share/edit_lang/packages", home);

    /* Round 0 is only for a program made by --build: what it brought along goes before what happens to lie on this computer. */
    for (int round = built_is_program() ? 0 : 1; round < 2; round++) {
        bool inside = round == 0;
        found->beside = true;
        if (look_in(from, folder_length(from), name, inside, found)) return true;
        found->beside = false;
        if (*beside_program && look_in(beside_program, strlen(beside_program), name, inside, found)) return true;
        if (inside) continue;
        for (const char *at = listed ? listed : ""; *at;) {
            size_t length = strcspn(at, ":");
            if (length > 0 && look_in(at, length, name, false, found)) return true;
            at += length + (at[length] == ':');
        }
        if (*personal && look_in(personal, strlen(personal), name, false, found)) return true;
    }

    /* Nothing: say what was looked for, and where. */
    const char *slash = strrchr(name, '/');
    size_t beside = folder_length(from);
    FILE *out = fmemopen(error, error_size, "w");
    if (!out) return false;
    fprintf(out, "there's no %.100s.edit and no %.100s/%.100s.edit in %.*s, %s", name, name, slash ? slash + 1 : name, (int)(beside > 1 ? beside - 1 : beside), from, beside_program);
    if (listed && *listed) fprintf(out, ", EDIT_PATH (%s)", listed);
    if (*personal) fprintf(out, " or %s", personal);
    if (isupper((unsigned char)name[0])) {   /* Elixir's habit: import Money. A package is called what its file is called. */
        fputs(" (it goes by the name of its file, not of its module: import ", out);
        for (const char *c = name; *c && c < name + 100; c++) fputc(tolower((unsigned char)*c), out);
        fputs("?)", out);
    }
    fclose(out);
    error[error_size - 1] = '\0';   /* fmemopen leaves the 0 out when the text fills all of it */
    return false;
}
