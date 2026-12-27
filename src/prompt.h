/* The prompt and its parts: prompt.c (reads, runs, shows), line_editor.c (typing), history.c (earlier inputs),
 * complete.c (Tab), colors.c, help.c (what everything is).
 *
 * This file, prompt.h, is used by complete.c, elf.c, hardware.c, help.c, help_details.c, history.c, line_editor.c, main.c,
 * processes.c, prompt.c and table.c. */
#ifndef EDIT_PROMPT_H
#define EDIT_PROMPT_H

#include "colors.h"
#include "edit.h"

int  run_prompt(Runtime *rt);
bool show_exit(Runtime *rt);      /* if the program ended with exit, says so; false if it was an error */

/* The commands: "functions", ... NULL after the last one. */
const char *prompt_command(size_t index);

/* ---------- complete.c ---------- */

/* What the word before the cursor can become. */
/* The list starts empty and grows, so it's an address of addresses: "items" is new memory with "capacity" places, and in each place is the
 * address of a text in new memory. choices_free frees both. "note" is a fixed array, because it's one short line, and nobody has to free
 * it. */
typedef struct {
    size_t start;             /* where that word starts */
    char **items;
    size_t count, capacity;
    char   note[256];         /* about the word, when there's nothing left to add to it; or "" */
} Choices;

void find_choices(Runtime *rt, const char *text, size_t cursor, Choices *choices);
void choices_free(Choices *choices);

/* ---------- line_editor.c ---------- */

typedef enum {
    LINE_READ,
    LINE_CANCELLED,   /* Ctrl+C */
    LINE_END          /* Ctrl+D, or no terminal any more */
} LineResult;

/* line_editor.c only knows about typing, and not what a command or a finished function is. So it's given two functions of prompt.c, as
 * pointers. "bool (*finished)(...)" is read from the inside out: finished is a pointer (*) to a function that gives a bool. */
/* What the line editor has to know from the prompt. */
typedef struct {
    Runtime    *rt;
    const char *prompt;                                         /* "In [1]: " */
    /* Does Enter run this, or start another line? "note" is for what the user should know then. */
    bool      (*finished)(Runtime *rt, const char *text, char *note, size_t size);
    size_t    (*command_length)(Runtime *rt, const char *text); /* the ":asm" of ":asm add"; 0 for code */
} Question;

/* line_editor_read has two answers. How it ended is the value that it gives back, so the text goes to where "text" says. char **, because
 * the answer is an address itself: that of new memory, or NULL if it wasn't LINE_READ. */
size_t     screen_columns(void);                                /* 80 if there's no terminal */
bool       line_editor_works(void);                             /* a terminal that can move its cursor? */
LineResult line_editor_read(const Question *question, char **text);   /* the caller frees *text */
void       line_editor_restore(void);                           /* gives the terminal back; fine in a signal handler */

/* ---------- history.c ---------- */

void        history_open(void);                                 /* reads the ones of earlier sessions */
void        history_add(const char *text);
size_t      history_count(void);
/* The text belongs to history.c. history_add can free it (the oldest one goes when the list is full), so don't keep the address. */
const char *history_at(size_t index);                           /* 0 is the oldest */

/* ---------- help.c ---------- */

void help_show(void);                                           /* :help */
bool help_show_command(const char *name);                       /* :help load; false if there's no such command */
void help_show_all(void);                                       /* every topic */
void help_show_functions(void);                                 /* :functions, edit's own */
void help_show_builtins(Runtime *rt);                           /* :builtins */
void help_show_special_names(Runtime *rt);                      /* :variables */
bool help_show_topic(Runtime *rt, const char *name);            /* :help NAME; false if there's no such thing */

/* The long text of :help NAME, in help_details.c. names and see are separated by spaces; the last entry has no names. */
/* [] without a number: only help_details.c knows how many there are. That's why sizeof can't count them here, and the last one is empty. */
typedef struct { const char *names, *text, *example, *see; } HelpDetail;
extern const HelpDetail HELP_DETAILS[];

bool help_describe(const char *name, char *buffer, size_t size);   /* "print(x)  a number; ..." for a builtin */
const char *help_topic(size_t index);                           /* NULL after the last one */
bool show_processes(const char *search, char *error, size_t error_size);   /* processes.c */
void show_hardware(void);                                       /* hardware.c: :hardware */
bool show_elf(const char *path, const char *what, char *error, size_t error_size);   /* elf.c */
void show_locations(void);                                      /* :locations */
/* "visit" is a function of the caller, and "context" is whatever that function needs. It's passed on and never looked at. void *, because
 * each caller has something else there: complete.c an Offer, help.c a NameList. */
void help_each_name(void (*visit)(void *context, const char *name), void *context);   /* every builtin */

#endif
