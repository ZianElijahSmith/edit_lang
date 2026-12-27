/* The machine code of a whole program, in a form that can lie in a file. image.c explains it.
 *
 * This file, image.h, is used by arm64.c, build.c, codegen.c, executable.h, image.c, library.c, packages.c and runtime.c. */
#ifndef EDIT_IMAGE_H
#define EDIT_IMAGE_H

#include "edit.h"

/* ---------- What the code generators hand over ---------- */

/* Some of the 8-byte values in machine code are only right in this run of edit. Each of them gets a CodeLink, which says where it is and
 * what it stands for. The C world calls this a relocation. */
typedef enum {
    LINK_ADDRESS,      /* the address of something of edit's: a C function, a text, a variable... value: that address */
    LINK_ATTRIBUTE,    /* the value of an @name, which "@name = x" changes in place. value: its AttrEntry */
    LINK_CODE,         /* an address in this same piece of code, for running it. value: how far from its start */
    LINK_WRITABLE      /* the same, for writing there. value: how far from its start */
} LinkKind;

/* value is an address for some kinds and a distance for others, and in the end 8 bytes in machine code. That's why it's a number (uint64_t)
 * and not a pointer. */
typedef struct {
    LinkKind kind;
    size_t   offset;       /* where the 8 bytes are, from the start of the code */
    uint64_t value;
} CodeLink;

/* One piece of machine code that a code generator just finished.
 * Everything is const, because it belongs to the code generator, which frees it. image_add_code copies what it needs, and keeps only the
 * address of the cell. */
typedef struct {
    const CodeCell *cell;          /* the function; NULL for the top-level code of a file */
    const uint8_t  *bytes;
    const uint8_t  *executable;    /* where it was put in memory */
    size_t          length;
    size_t          pool_start;    /* ARM64: where the instructions end and the numbers begin; 0: there are only instructions */
    const InsnInfo *insns;
    size_t          insn_count;
    const CodeLink *links;
    size_t          link_count;
} MadeCode;

/* ---------- Making an image: edit_lang --build ---------- */

/* Only the name of this struct. What's in it is known in image.c alone. The others can have a pointer to one, and nothing more. */
typedef struct ImageWriter ImageWriter;

void        image_start(Runtime *rt);                                /* from now on, everything that's compiled goes into the image */
void        image_start_file(Runtime *rt, size_t number, const char *name);   /* what comes now is from this file: 0 for the first */
void        image_set_main(Runtime *rt, const char *module_main);    /* the main() in a module that the program starts with */
void        image_add_code(Runtime *rt, const MadeCode *made);
void        image_add_pattern(Runtime *rt, const Expr *pattern);     /* the tree of a <<...>> or [...] that takes something apart */
const char *image_file_path(Runtime *rt, const char *name);          /* stands for the __file__ of this file, known when the program starts */
int64_t     image_special_text(Runtime *rt, const char *name);       /* the same for __machine__, __pci__ and the like */

/* A name for a piece of the code, for programs like objdump and gdb.
 * An array for the name and not a pointer, so that one free() of the list frees the names too. 32 more than the longest name of a function,
 * for what comes around it: "/2", "_line_7/1", "top_level:" */
typedef struct { char name[EDIT_MAX_NAME + 32]; size_t offset, length, pool_start; } ImageSymbol;

/* The result of --build. The pointers have no const: this is new memory, and who called image_finish frees all three. */
typedef struct {
    uint8_t     *tables, *code;
    size_t       tables_length, code_length;
    ImageSymbol *symbols;
    size_t       symbol_count;
} Image;

/* source: put the functions' source in, for a program that asks for it with source(:f). listings: the same for inspect_asm. */
bool image_finish(Runtime *rt, bool source, bool listings, Image *out, char *error, size_t error_size);

/* ---------- Running one: a program made with --build ---------- */

/* folder: where the program is. Its files are there, as far as __file__ and load_file are concerned.
 * The bytes are const and aren't copied: they're a part of the running program (executable_get_image). They have to stay there, because
 * each piece of code is read out of them only when it's needed. */
bool        image_open(Runtime *rt, const uint8_t *tables, size_t tables_length, const uint8_t *code, size_t code_length,
                       const char *folder, char *error, size_t error_size);
size_t      image_find_file(const char *full, const char **shown);   /* 1 for the first file, 2 for the second; 0: it isn't in there */
const char *image_first_file(void);                                  /* its path */
bool        image_define_functions(Runtime *rt, size_t number, char *error, size_t error_size);
bool        image_top_code(Runtime *rt, size_t number, TopCode *out, char *error, size_t error_size);   /* out->code stays NULL if the file has none */
const char *image_module_main(void);                                 /* "" if there's none */

#endif
