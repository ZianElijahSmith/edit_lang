/* Finding the file that "import money" means. See packages.c.
 *
 * This file, packages.h, is used by build.c, packages.c and runtime.c. */
#ifndef EDIT_PACKAGES_H
#define EDIT_PACKAGES_H

#include "edit.h"

#define PACKAGE_PATH_MOST 4096

/* Where a package was found.
 * The texts are arrays in the struct, and not pointers. So the caller makes room for everything with one variable, nothing has to be freed,
 * and the search can write each place that it tries over the one before. */
typedef struct {
    char path[PACKAGE_PATH_MOST];   /* its file, to open */
    char tail[PACKAGE_PATH_MOST];   /* the end of that path: "money.edit" or "money/money.edit" */
    bool beside;                    /* it was next to the file that imports it, and not in a folder for packages */
} PackageFile;

/* False: "error" says why, and where it looked. from: the file that has the import in it, program: the file that was started. NULL
 * for one of them means the prompt, and then the folder you're in is used. */
bool find_package(Runtime *rt, const char *name, const char *from, const char *program, PackageFile *found, char *error, size_t error_size);

#endif
