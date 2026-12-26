/* The prompt and its parts: prompt.c (reads, runs, shows), line_editor.c (typing), help.c (what everything is). */
#ifndef EDIT_PROMPT_H
#define EDIT_PROMPT_H

#include "edit.h"

int  run_prompt(Runtime *rt);

/* ---------- line_editor.c ---------- */

typedef enum {
    LINE_READ,
    LINE_CANCELLED,   /* Ctrl+C */
    LINE_END          /* Ctrl+D, or no terminal any more */
} LineResult;

bool       line_editor_works(void);                             /* a terminal that can move its cursor? */
LineResult line_editor_read(const char *prompt, char **line);   /* the caller frees *line (no new line at its end) */
void       line_editor_remember(const char *line);              /* for the up arrow */
void       line_editor_restore(void);                           /* gives the terminal back; fine in a signal handler */

/* ---------- help.c ---------- */

void help_show(void);                                           /* :help */
void help_show_all(void);                                       /* every topic */
bool help_show_topic(Runtime *rt, const char *name);            /* :help NAME; false if there's no such thing */

#endif
