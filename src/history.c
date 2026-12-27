/* What was typed at the prompt before, also in earlier sessions. The file has one input per line, with \n for a new
 * line in it and \\ for a backslash. An input that starts with one space isn't kept.
 *
 * This file, history.c, is used by line_editor.c and prompt.c. What they use is declared in edit.h and prompt.h. */
#include "prompt.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define HISTORY_MOST 5000

/* A fixed array of addresses, 40 KB. There's a most anyway, and memory that's all zeros isn't taken from the computer before it's used. */
static char  *g_history[HISTORY_MOST];
static size_t g_count = 0;
static char   g_path[4096];   /* "": nothing is saved */

size_t      history_count(void)        { return g_count; }
const char *history_at(size_t index)   { return g_history[index]; }

/* Adds a line to the list in memory. When the list is full, the oldest goes. */
/* char * and not const char *: the list keeps this memory from now on, and frees it when the text gets too old. */
static void keep(char *text) {
    if (g_count == HISTORY_MOST) {
        free(g_history[0]);
        memmove(g_history, g_history + 1, (HISTORY_MOST - 1) * sizeof(g_history[0]));
        g_count--;
    }
    g_history[g_count++] = text;
}

/* EDIT_HISTORY, or edit_lang/history where programs keep their data. EDIT_HISTORY= saves nothing. */
static void find_path(void) {
    const char *own = getenv("EDIT_HISTORY"), *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    /* int, because that's what snprintf gives: how long the text would be with enough room, or -1. The sign has to be checked before the
     * cast to size_t, which would make a very big number of -1. */
    int length = 0;
    if (own)                 length = snprintf(g_path, sizeof(g_path), "%s", own);
    else if (data && *data)  length = snprintf(g_path, sizeof(g_path), "%s/edit_lang/history", data);
    else if (home && *home)  length = snprintf(g_path, sizeof(g_path), "%s/.local/share/edit_lang/history", home);
    if (length < 0 || (size_t)length >= sizeof(g_path)) g_path[0] = '\0';
}

/* Makes the folders on the way to the file: it cuts the path at each slash, makes that folder, and puts the slash back. 0700: only for the user. */
static void make_folders(void) {
    for (char *slash = strchr(g_path + 1, '/'); slash; slash = strchr(slash + 1, '/')) {
        *slash = '\0';
        mkdir(g_path, 0700);
        *slash = '/';
    }
}

/* "text" as one line of the file, with the new line at its end */
static char *to_line(const char *text, size_t *length) {
    char *line = malloc(strlen(text) * 2 + 2), *out = line;
    if (!line) return NULL;
    for (; *text; text++) {
        if (*text == '\n')      { *out++ = '\\'; *out++ = 'n'; }
        else if (*text == '\\') { *out++ = '\\'; *out++ = '\\'; }
        else *out++ = *text;
    }
    *out++ = '\n';
    *length = (size_t)(out - line);
    return line;
}

/* An entry with several lines is one line in the file, with \n for the line ends. This turns it back. The text only gets shorter, so it can be
 * done in place. */
static void from_line(char *line) {
    char *out = line;
    for (; *line; line++) {
        if (line[0] == '\\' && line[1] == 'n')       { *out++ = '\n'; line++; }
        else if (line[0] == '\\' && line[1] == '\\') { *out++ = '\\'; line++; }
        else *out++ = *line;
    }
    *out = '\0';
}

/* Writes one entry to the file. */
static bool write_line(int fd, const char *text) {
    size_t length;
    char *line = to_line(text, &length);
    /* one write, so two sessions don't mix their lines */
    bool ok = line && write(fd, line, length) == (ssize_t)length;
    free(line);
    return ok;
}

/* The file only grows while edit_lang is used, so now and then the oldest ones go. */
static void shorten_file(void) {
    char next[sizeof(g_path) + 16];
    snprintf(next, sizeof(next), "%s.%d", g_path, (int)getpid());
    int fd = open(next, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return;
    bool ok = true;
    for (size_t i = 0; i < g_count && ok; i++) ok = write_line(fd, g_history[i]);
    if (close(fd) != 0) ok = false;
    if (!ok || rename(next, g_path) != 0) unlink(next);
}

/* Reads the history when the prompt starts. Without a file, or if it can't be read, the prompt just works without one. */
void history_open(void) {
    find_path();
    struct stat about;
    if (!g_path[0] || stat(g_path, &about) != 0) return;
    if (!S_ISREG(about.st_mode)) { g_path[0] = '\0'; return; }
    FILE *file = fopen(g_path, "re");
    if (!file) return;
    char *line = NULL;
    size_t capacity = 0, lines = 0;
    /* getline needs the addresses of line and capacity, because it makes the memory bigger and moves it. At the end it gives -1. */
    ssize_t length;
    while ((length = getline(&line, &capacity, file)) >= 0) {
        if (length > 0 && line[length - 1] == '\n') line[length - 1] = '\0';
        from_line(line);
        if (!*line) continue;
        keep(copy_string(line));
        lines++;
    }
    free(line);
    fclose(file);
    if (lines > HISTORY_MOST * 2) shorten_file();
    errno = 0;
}

/* Keeps what was typed, in memory and in the file right away, so nothing is lost if edit is killed. A line that starts with a space isn't kept
 * (as in bash), and neither is the same line twice in a row. */
void history_add(const char *text) {
    if (text[strspn(text, " \t\n")] == '\0') return;
    if (text[0] == ' ' && !strchr(" \t\n", text[1])) return;
    if (g_count > 0 && strcmp(g_history[g_count - 1], text) == 0) return;
    keep(copy_string(text));
    if (!g_path[0]) return;
    int fd = open(g_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0 && errno == ENOENT) {
        make_folders();
        fd = open(g_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    }
    if (fd < 0) return;
    write_line(fd, text);
    close(fd);
}
