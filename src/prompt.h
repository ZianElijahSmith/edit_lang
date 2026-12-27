/* The prompt and its parts: prompt.c (reads, runs, shows), line_editor.c (typing), history.c (earlier inputs),
 * complete.c (Tab), colors.c, help.c (what everything is). */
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

/* What the line editor has to know from the prompt. */
typedef struct {
    Runtime    *rt;
    const char *prompt;                                         /* "In [1]: " */
    /* Does Enter run this, or start another line? "note" is for what the user should know then. */
    bool      (*finished)(Runtime *rt, const char *text, char *note, size_t size);
    size_t    (*command_length)(Runtime *rt, const char *text); /* the ":asm" of ":asm add"; 0 for code */
} Question;

size_t     screen_columns(void);                                /* 80 if there's no terminal */
bool       line_editor_works(void);                             /* a terminal that can move its cursor? */
LineResult line_editor_read(const Question *question, char **text);   /* the caller frees *text */
void       line_editor_restore(void);                           /* gives the terminal back; fine in a signal handler */

/* ---------- history.c ---------- */

void        history_open(void);                                 /* reads the ones of earlier sessions */
void        history_add(const char *text);
size_t      history_count(void);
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
typedef struct { const char *names, *text, *example, *see; } HelpDetail;
extern const HelpDetail HELP_DETAILS[];

bool help_describe(const char *name, char *buffer, size_t size);   /* "print(x)  a number; ..." for a builtin */
const char *help_topic(size_t index);                           /* NULL after the last one */
bool show_processes(const char *search, char *error, size_t error_size);   /* processes.c */
void show_hardware(void);                                       /* hardware.c: :hardware */
bool show_elf(const char *path, const char *what, char *error, size_t error_size);   /* elf.c */
void show_locations(void);                                      /* :locations */
void help_each_name(void (*visit)(void *context, const char *name), void *context);   /* every builtin */

#endif
