/* The machine code of edit's own functions: what inspect_asm(:print) shows.
 *
 * This file, own_code.h, is used by own_code.c, prompt.c and runtime.c. */
#ifndef EDIT_OWN_CODE_H
#define EDIT_OWN_CODE_H

#include "edit.h"
#include "builtins.h"

/* Both addresses lead into edit_lang itself: its table of builtins, and its own machine code while it runs. So they're const, and nobody
 * frees them. */
typedef struct {
    const Builtin *builtin;
    const uint8_t *code;     /* where it is in edit itself, */
    size_t         length;   /* and how many bytes it has */
} OwnCode;

typedef enum {
    OWN_NOT,      /* the name means something else: a function of the program, or nothing */
    OWN_FOUND,
    OWN_UNCLEAR   /* it's one of edit's own, but there's no code to show; error says why */
} OwnAnswer;

/* name: a :name as a program writes it, like :print or :range/2 */
OwnAnswer own_code_find(const char *name, OwnCode *own, char *error, size_t error_size);

/* Its instructions, one on each line, with the names of what they call */
void own_code_show(const OwnCode *own);

/* One instruction at an address, for a listing that has no text for it: a program made with --build leaves those out if it never asks for them. */
void own_code_instruction(const uint8_t *code, size_t left, char *text, size_t size);

#endif
