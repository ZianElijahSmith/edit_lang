/* Typing at the prompt: arrow keys, blocks of many lines, colors, earlier inputs, Tab, pasted text. No library:
 * GNU readline is under version 3 of the GPL, which can't be mixed with edit_lang's version 2.
 * The terminal is only in raw mode while something is being typed. A running program finds it the way it was.
 *
 * This file, line_editor.c, is used by help.c, processes.c, prompt.c and table.c. What they use is declared in prompt.h. */
#include "prompt.h"

#include <errno.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>

#define TAB_WIDTH 2
#define INDENT 2
#define UNDO_MOST 200

/* These are outside of the functions because line_editor_restore also runs in a signal handler, and nobody can give anything to that one.
 * g_raw is "volatile sig_atomic_t": a number that's always read or written in one step, also when a signal comes in between (sig_atomic_t),
 * and really in memory each time, not kept in a register where the handler wouldn't see it (volatile). */
static struct termios        g_usual;            /* the terminal as we found it */
static sigset_t              g_usual_signals;
static struct sigaction      g_usual_resize;
static volatile sig_atomic_t g_raw = 0;

/* Bytes that came in and weren't used yet. */
/* Places in it are kept as numbers and not as addresses: realloc can move all of it when it grows, and an address would then be wrong. The
 * cursor in the text is a number for the same reason. */
static char  *g_input = NULL;
static size_t g_input_start = 0, g_input_end = 0, g_input_capacity = 0;

static char  *g_killed = NULL;        /* what Ctrl+K, Ctrl+U and Ctrl+W took out last: Ctrl+Y puts it back */
static char  *g_last_search = NULL;

typedef struct { char *bytes; size_t length, capacity; } Output;

/* A row on the screen: the part of the text it shows. */
typedef struct {
    size_t start, end;
    size_t width;           /* the columns it uses, with the prompt */
    bool   first;           /* the first row of a line, so it has a prompt */
} Row;

/* How it was at one moment: a copy of the text in new memory. The struct is so small (16 bytes) that it's passed as a value. */
typedef struct { char *text; size_t cursor; } Moment;

typedef struct {
    const Question *question;
    char       *text;
    size_t      length, capacity;
    size_t      cursor;          /* a byte offset, always at the start of a letter */

    /* what's on the screen now */
    size_t      columns;
    size_t      top;             /* the first row shown: a long text doesn't fit */
    size_t      cursor_row;      /* where the cursor is, counted from there */
    size_t      cursor_column;
    size_t     *widths;          /* of the rows above the cursor, for when the window gets another size */

    /* history_place and match have no sign, so -1 can't mean "none". The first number after the last item does it. */
    size_t      history_place;   /* history_count(): what's being typed */
    char       *unfinished;      /* that text, while an older one is shown */
    size_t      prefix;          /* how much of it an older one has to start with */

    bool        searching;       /* Ctrl+R */
    bool        not_found;
    Output      query;
    size_t      match;           /* history_count(): none yet */
    Moment      before_search;

    Choices     choices;
    bool        listing;         /* the choices are on the screen */

    Moment      undo[UNDO_MOST];
    size_t      undo_count;
} Editor;

/* The terminal has to be put back before the program ends, or the shell after it would be unusable. */
static void out_of_memory(void) { line_editor_restore(); fprintf(stderr, "edit: out of memory\n"); exit(1); }

/* ---------- The terminal ---------- */

/* Is there a terminal on both sides, one that knows more than plain text? If not, the prompt reads plain lines. */
bool line_editor_works(void) {
    const char *terminal = getenv("TERM");
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && terminal && *terminal && strcmp(terminal, "dumb") != 0;
}

/* Adds bytes to what will be sent. Sending everything at once keeps the screen from flickering. */
static void add(Output *out, const char *bytes, size_t length) {
    if (out->length + length + 1 > out->capacity) {
        out->capacity = (out->length + length) * 2 + 256;
        out->bytes = realloc(out->bytes, out->capacity);
        if (!out->bytes) out_of_memory();
    }
    memcpy(out->bytes + out->length, bytes, length);
    out->length += length;
    out->bytes[out->length] = '\0';
}

static void add_text(Output *out, const char *text) { add(out, text, strlen(text)); }

/* Writes to the terminal, until everything is out. */
static void send(const char *bytes, size_t length) {
    while (length > 0) {
        ssize_t count = write(STDOUT_FILENO, bytes, length);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return;
        bytes += count;
        length -= (size_t)count;
    }
}

/* Only there so a new window size ends the wait for a key. */
static void resized(int signal_number) { (void)signal_number; }

/* "Raw" means that the terminal gives every key at once, instead of whole lines, and doesn't show it itself. Everything that's seen while typing
 * is then up to this file. */
static bool start_raw(void) {
    static bool known = false;
    if (!known) {
        if (tcgetattr(STDIN_FILENO, &g_usual) != 0) return false;
        setlocale(LC_CTYPE, "C.UTF-8");   /* for wcwidth: how wide a letter is */
        known = true;
    }
    struct termios raw = g_usual;
    /* Each setting is one bit in a number. ~ turns them all around, so & switches off exactly these. The cast comes before the ~: the names
     * are int, and turning an int around makes a negative number. */
    raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INLCR | IGNCR | ISTRIP | IXON);
    /* Ctrl+C stays a signal. As a byte it could get lost: pressed right after Enter, it would wait in the
     * input for the next line, while the program it was meant for runs on. */
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN);
    raw.c_cc[VSUSP] = _POSIX_VDISABLE;   /* Ctrl+Z has to give the terminal back first, so it comes as a byte */
    raw.c_cc[VQUIT] = _POSIX_VDISABLE;
    raw.c_cc[VMIN] = 0;    /* a read never waits: see read_input */
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) != 0) return false;
    g_raw = 1;
    struct sigaction resize = { .sa_handler = resized };
    sigaction(SIGWINCH, &resize, &g_usual_resize);
    send("\x1b[?2004h", 8);   /* pasted text comes between two marks */
    return true;
}

/* Puts the terminal back as it was. This also runs when edit is stopped by a signal, so it may only use write and tcsetattr. */
void line_editor_restore(void) {
    if (!g_raw) return;
    g_raw = 0;
    ssize_t ignored = write(STDOUT_FILENO, "\x1b[?2004l", 8);
    (void)ignored;
    tcsetattr(STDIN_FILENO, TCSADRAIN, &g_usual);
    sigaction(SIGWINCH, &g_usual_resize, NULL);
}

/* Asks the terminal how big it is: the window can change at any time. */
static void screen_size(size_t *rows, size_t *columns) {
    struct winsize size;
    *rows = 24;
    *columns = 80;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0) return;
    if (size.ws_col >= 4) *columns = size.ws_col;
    if (size.ws_row >= 2) *rows = size.ws_row;
}

size_t screen_columns(void) {
    size_t rows, columns;
    screen_size(&rows, &columns);
    return columns;
}

/* ---------- Letters ---------- */

/* The letter at text[at]: its bytes (at least 1) and how many columns it takes. */
static size_t letter_at(const char *text, size_t length, size_t at, size_t *width) {
    const unsigned char *s = (const unsigned char *)text + at;
    if (s[0] == '\t') { *width = TAB_WIDTH; return 1; }
    *width = 1;
    if (s[0] < 0x80) return 1;
    size_t size = s[0] >= 0xf0 && s[0] < 0xf8 ? 4 : s[0] >= 0xe0 ? 3 : s[0] >= 0xc2 ? 2 : 1;
    if (s[0] >= 0xf8 || size == 1 || size > length - at) return 1;
    /* wcwidth wants a wchar_t. That's a number of 32 bits with a sign on x86-64, and without one on ARM64. uint32_t is the same on both, so
     * the shift is done in that. */
    wchar_t letter = (wchar_t)(s[0] & (0xff >> (size + 1)));
    for (size_t i = 1; i < size; i++) {
        if ((s[i] & 0xc0) != 0x80) return 1;
        letter = (wchar_t)(((uint32_t)letter << 6) | (s[i] & 0x3f));
    }
    /* int: -1 means that it can't be shown. */
    int columns = wcwidth(letter);
    if (columns >= 0) *width = (size_t)columns;
    return size;
}

/* A letter with the marks that sit on top of it. */
static size_t after_letter(const Editor *e, size_t at) {
    size_t width;
    if (at >= e->length) return e->length;
    at += letter_at(e->text, e->length, at, &width);
    while (at < e->length) {
        size_t size = letter_at(e->text, e->length, at, &width);
        if (width > 0) break;
        at += size;
    }
    return at;
}

/* The start of the letter before this place. In UTF-8 a letter can have up to 4 bytes, so it isn't just one byte back. */
static size_t before_letter(const Editor *e, size_t at) {
    size_t place = 0;
    for (;;) {
        size_t next = after_letter(e, place);
        if (next >= at || next == place) return place;
        place = next;
    }
}

/* What counts as part of a word for Ctrl+Left and Ctrl+Right. */
/* c & 0x80 is the highest bit, which all bytes of letters like "é" have. Asked this way, it doesn't matter if char has a sign; c >= 0x80
 * would never be true with one. */
static bool in_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (c & 0x80); }

static size_t word_left(const Editor *e, size_t at) {
    while (at > 0 && !in_word(e->text[at - 1])) at--;
    while (at > 0 && in_word(e->text[at - 1])) at--;
    return at;
}

static size_t word_right(const Editor *e, size_t at) {
    while (at < e->length && !in_word(e->text[at])) at++;
    while (at < e->length && in_word(e->text[at])) at++;
    return at;
}

/* A text at the prompt can have several lines. These find the start and end of the one the cursor is in. */
static size_t line_start(const Editor *e, size_t at) {
    while (at > 0 && e->text[at - 1] != '\n') at--;
    return at;
}

static size_t line_end(const Editor *e, size_t at) {
    while (at < e->length && e->text[at] != '\n') at++;
    return at;
}

static size_t leading_spaces(const char *line) { return strspn(line, " "); }

/* ---------- Showing it ---------- */

/* Moves the cursor: escape, [, how far, and a letter for the direction. */
static void add_move(Output *out, size_t count, char direction) {
    if (count == 0) return;
    char move[32];
    add(out, move, (size_t)snprintf(move, sizeof(move), "\x1b[%zu%c", count, direction));
}

static void add_spaces(Output *out, size_t count) { while (count-- > 0) add(out, " ", 1); }

/* Adds the start of a text that isn't edit's (a file name): at most this many columns. Gives how many it took. */
static size_t add_cut(Output *out, const char *text, size_t most) {
    size_t length = strlen(text), used = 0;
    for (size_t at = 0; at < length;) {
        size_t width, size = letter_at(text, length, at, &width);
        if (used + width > most) break;
        unsigned char first = (unsigned char)text[at];
        if (first < 32 || first == 127 || (first >= 0x80 && size == 1)) add(out, "?", 1);
        else add(out, text + at, size);
        used += width;
        at += size;
    }
    return used;
}

/* How many columns a text takes on the screen. */
static size_t text_width(const char *text) {
    Output unused = { 0 };
    size_t width = add_cut(&unused, text, SIZE_MAX);
    free(unused.bytes);
    return width;
}

/* Divides the text into rows. We go to the next row ourselves: terminals differ in when they do. A wide letter may
 * need it one column early, and the marks on the last letter of a row still belong to that row. The end of a line
 * takes a column too, for the cursor. */
/* Four answers: the rows in new memory (the caller frees them), how many there are, and where the cursor is. */
static Row *lay_out(const Editor *e, size_t columns, size_t prompt, size_t *count, size_t *cursor_row, size_t *cursor_column) {
    size_t capacity = 16, row = 0, column = prompt;
    Row *rows = malloc(capacity * sizeof(Row));
    if (!rows) out_of_memory();
    rows[0] = (Row){ .first = true };
    for (size_t at = 0;;) {
        size_t width = 1, size = 1;
        bool ends = at == e->length || e->text[at] == '\n';
        if (!ends) size = letter_at(e->text, e->length, at, &width);
        bool wraps = column + width > columns;
        if (wraps) {
            rows[row].end = at;
            rows[row].width = column;
        }
        for (int step = wraps ? 0 : 1; step < 2; step++) {   /* a full row, then a line's end: up to two new rows */
            if (step == 1) {
                if (at == e->cursor) { *cursor_row = row; *cursor_column = column; }
                if (!ends) break;
                rows[row].end = at;
                rows[row].width = column;
                if (at == e->length) { *count = row + 1; return rows; }
            }
            if (++row == capacity) {
                capacity *= 2;
                rows = realloc(rows, capacity * sizeof(Row));
                if (!rows) out_of_memory();
            }
            rows[row] = (Row){ .start = step == 1 ? at + 1 : at, .first = step == 1 };
            column = step == 1 ? prompt : 0;
        }
        if (!ends) column += width;
        at += size;
    }
}

/* "In [1]: ", or "   ...: " under it */
static void add_prompt(Output *out, const char *prompt, size_t columns, bool top) {
    static const char more[] = "...: ";
    size_t length = strlen(prompt), dots = sizeof(more) - 1;
    Output line = { 0 };
    if (top) add_text(&line, prompt);
    else {
        if (length > dots) add_spaces(&line, length - dots);
        add_text(&line, more);
    }
    add_text(out, color(COLOR_PROMPT));
    add(out, line.bytes, line.length < columns ? line.length : columns);
    add_text(out, color_end());
    free(line.bytes);
}

/* One row of the screen, in color. */
static void add_row(Output *out, const Editor *e, const Row *row, const unsigned char *colors) {
    unsigned char now = COLOR_PLAIN;
    for (size_t at = row->start; at < row->end;) {
        size_t width, size = letter_at(e->text, e->length, at, &width);
        if (colors[at] != now) {
            if (*color(now)) add_text(out, color_end());
            now = colors[at];
            add_text(out, color(now));
        }
        unsigned char first = (unsigned char)e->text[at];
        if (first == '\t') add_spaces(out, TAB_WIDTH);
        else if (first < 32 || first == 127 || (first >= 0x80 && size == 1)) add(out, "?", 1);
        else add(out, e->text + at, size);
        at += size;
    }
    if (*color(now)) add_text(out, color_end());
}

/* The choices, in columns, in at most this many lines. Gives the number of lines. */
static size_t add_choices(Output *out, const Choices *choices, size_t columns, size_t most) {
    if (choices->note[0]) {
        add_text(out, "\r\n");
        add_text(out, color(COLOR_INFO));
        add_cut(out, choices->note, columns - 1);
        add_text(out, color_end());
        return 1;
    }
    size_t widest = 1;
    for (size_t i = 0; i < choices->count; i++) {
        size_t width = text_width(choices->items[i]);
        if (width > widest) widest = width;
    }
    size_t each = widest + 2, in_row = (columns - 1) / each > 0 ? (columns - 1) / each : 1;
    size_t lines = (choices->count + in_row - 1) / in_row;
    bool all = lines <= most;
    if (!all) lines = most;
    for (size_t line = 0; line < lines; line++) {
        add_text(out, "\r\n");
        if (!all && line == lines - 1) {
            char more[80];
            snprintf(more, sizeof(more), "... %zu more (type a few more letters)", choices->count - line * in_row);
            add_text(out, color(COLOR_INFO));
            add_cut(out, more, columns - 1);
            add_text(out, color_end());
            break;
        }
        for (size_t i = line * in_row; i < (line + 1) * in_row && i < choices->count; i++) {
            size_t used = add_cut(out, choices->items[i], columns - 1);
            if (i + 1 < (line + 1) * in_row && i + 1 < choices->count) add_spaces(out, each - used);
        }
    }
    return lines;
}

/* The line for searching earlier inputs (Ctrl+R). */
static size_t add_search(Output *out, const Editor *e, size_t columns) {
    add_text(out, "\r\n");
    Output line = { 0 };
    add_text(&line, e->not_found ? "history search (nothing found): " : "history search: ");
    add_text(&line, e->query.bytes ? e->query.bytes : "");
    size_t used = add_cut(out, line.bytes, columns - 1);
    free(line.bytes);
    if (e->query.length == 0) {
        add_text(out, color(COLOR_INFO));
        add_cut(out, "  Ctrl+R older, Ctrl+S newer, Enter takes it, Esc goes back", columns - 1 - used);
        add_text(out, color_end());
    }
    return used;
}

typedef enum { SHOW_WINDOW, SHOW_ALL } Showing;

/* Draws everything again and puts the cursor in its place. A text with more rows than the screen is shown through
 * a window around the cursor, so nothing scrolls away while it's being typed; SHOW_ALL is for when it's done. */
static void show(Editor *e, Showing showing) {
    size_t screen_rows, columns, count, cursor_row = 0, cursor_column = 0;
    screen_size(&screen_rows, &columns);
    size_t prompt = strlen(e->question->prompt);
    if (prompt >= columns) prompt = columns - 1;

    /* The window has another width: the terminal has put what didn't fit on more rows. */
    if (columns != e->columns && e->columns != 0) {
        size_t row = e->cursor_column / columns;
        for (size_t i = 0; i < e->cursor_row; i++) row += e->widths[i] > columns ? (e->widths[i] + columns - 1) / columns : 1;
        e->cursor_row = row < screen_rows ? row : screen_rows - 1;
    }
    /* Which part of the text goes on which row, and where the cursor is */
    Row *rows = lay_out(e, columns, prompt, &count, &cursor_row, &cursor_column);

    /* What stands below the input: the search, or the choices that Tab found */
    Output below = { 0 };
    size_t below_rows = 0, search_column = 0;
    if (e->searching) {
        search_column = add_search(&below, e, columns);
        below_rows = 1;
    } else if (e->listing) {
        size_t most = (screen_rows - 1) / 2 > 0 ? (screen_rows - 1) / 2 : 1;
        if (screen_rows > count + 1 && screen_rows - count - 1 > most) most = screen_rows - count - 1;
        below_rows = add_choices(&below, &e->choices, columns, most);
    }

    /* If there's more text than screen, only the part around the cursor is shown. */
    size_t room = screen_rows > below_rows ? screen_rows - below_rows : 1;
    if (showing == SHOW_ALL) { room = count; e->top = 0; }
    if (e->top > cursor_row) e->top = cursor_row;
    if (cursor_row - e->top >= room) e->top = cursor_row - room + 1;
    if (count <= room) e->top = 0;
    else if (count - e->top < room) e->top = count - room;
    size_t end = e->top + room < count ? e->top + room : count;

    unsigned char *colors = malloc(e->length + 1);
    if (!colors) out_of_memory();
    size_t command = e->question->command_length(e->question->rt, e->text);
    memset(colors, COLOR_COMMAND, command);
    color_code(e->text + command, e->length - command, colors + command);

    /* Everything goes into one text first and to the terminal at once, or it would flicker. It starts with going up to the first row and
     * clearing from there. */
    Output out = { 0 };
    add_move(&out, e->cursor_row, 'A');
    add_text(&out, "\r\x1b[J");
    e->widths = realloc(e->widths, (end - e->top + 1) * sizeof(size_t));
    if (!e->widths) out_of_memory();
    for (size_t i = e->top; i < end; i++) {
        if (i > e->top) add_text(&out, "\r\n");
        if (rows[i].first) add_prompt(&out, e->question->prompt, prompt, i == 0);
        add_row(&out, e, &rows[i], colors);
        e->widths[i - e->top] = rows[i].width;
    }
    if (below.bytes) add(&out, below.bytes, below.length);
    size_t last = end - e->top - 1 + below_rows, row = e->searching ? last : cursor_row - e->top;
    e->cursor_column = e->searching ? search_column : cursor_column;
    add_move(&out, last - row, 'A');
    add_text(&out, "\r");
    add_move(&out, e->cursor_column, 'C');
    send(out.bytes, out.length);
    e->cursor_row = row;
    e->columns = columns;
    free(out.bytes);
    free(below.bytes);
    free(colors);
    free(rows);
}

/* The screen is empty, or the cursor is on a new row: nothing to draw over. */
static void forget_screen(Editor *e) { e->cursor_row = e->cursor_column = 0; }

/* ---------- Changing it ---------- */

/* Puts bytes in at the cursor. */
static void insert(Editor *e, const char *bytes, size_t length) {
    if (e->length + length + 1 > e->capacity) {
        e->capacity = (e->length + length + 1) * 2;
        e->text = realloc(e->text, e->capacity);
        if (!e->text) out_of_memory();
    }
    memmove(e->text + e->cursor + length, e->text + e->cursor, e->length - e->cursor);
    memcpy(e->text + e->cursor, bytes, length);
    e->length += length;
    e->cursor += length;
    e->text[e->length] = '\0';
}

/* Takes out what's between two places. */
static void delete_between(Editor *e, size_t start, size_t end) {
    memmove(e->text + start, e->text + end, e->length - end);
    e->length -= end - start;
    e->cursor = start;
    e->text[e->length] = '\0';
}

/* Replaces everything that was typed, for example by an earlier input. */
static void replace_all(Editor *e, const char *text, size_t cursor) {
    delete_between(e, 0, e->length);
    insert(e, text, strlen(text));
    e->cursor = cursor < e->length ? cursor : e->length;
}

/* Deletes, and keeps it for Ctrl+Y. Several in a row are kept together. */
static void kill_between(Editor *e, size_t start, size_t end, bool again) {
    if (start == end) return;
    bool backward = end == e->cursor;
    const char *before = again && g_killed ? g_killed : "";
    size_t length = strlen(before), size = end - start;
    char *killed = malloc(length + size + 1);
    if (!killed) out_of_memory();
    memcpy(killed + (backward ? size : 0), before, length);
    memcpy(killed + (backward ? 0 : length), e->text + start, size);
    killed[length + size] = '\0';
    free(g_killed);
    g_killed = killed;
    delete_between(e, start, end);
}

/* A new line, indented like this one, or further when this one opens a block. */
static void new_line(Editor *e) {
    size_t start = line_start(e, e->cursor), end = e->cursor;
    size_t indent = leading_spaces(e->text + start);
    if (indent > end - start) indent = end - start;
    while (end > start && strchr(" \t", e->text[end - 1])) end--;
    const char *last = e->text + end;
    size_t length = end - start;
    bool word_do = length >= 2 && memcmp(last - 2, "do", 2) == 0 && (length == 2 || !in_word(last[-3]));
    bool word_else = length >= 4 && memcmp(last - 4, "else", 4) == 0 && (length == 4 || !in_word(last[-5]));
    size_t first = leading_spaces(e->text + start);
    bool word_rescue = length >= first + 6 && memcmp(e->text + start + first, "rescue", 6) == 0 && (length == first + 6 || e->text[start + first + 6] == ' ');
    bool arrow = length >= 2 && memcmp(last - 2, "->", 2) == 0;
    if (word_do || word_else || word_rescue || arrow || (length >= 1 && strchr("([{", last[-1]))) indent += INDENT;
    insert(e, "\n", 1);
    while (indent-- > 0) insert(e, " ", 1);
}

/* "end", "else" or "rescue", typed on a line of its own: moves it to where its block started. */
static void move_end_back(Editor *e) {
    size_t start = line_start(e, e->cursor);
    if (e->cursor != line_end(e, e->cursor)) return;
    size_t spaces = leading_spaces(e->text + start), length = e->cursor - start - spaces;
    const char *word = e->text + start + spaces;
    if (!(length == 3 && memcmp(word, "end", 3) == 0) && !(length == 4 && memcmp(word, "else", 4) == 0) &&
        !(length == 6 && memcmp(word, "rescue", 6) == 0)) return;
    size_t indent = block_indent(e->text, start);
    if (indent >= spaces) return;
    size_t cursor = e->cursor - (spaces - indent);
    delete_between(e, start, start + spaces - indent);
    e->cursor = cursor;
}

/* Up or down a line in the text; false if there's none. */
static bool move_line(Editor *e, bool up) {
    size_t start = line_start(e, e->cursor), end = line_end(e, e->cursor), letters = 0;
    if (up ? start == 0 : end == e->length) return false;
    for (size_t at = start; at < e->cursor; at = after_letter(e, at)) letters++;
    e->cursor = up ? line_start(e, start - 1) : end + 1;
    size_t last = line_end(e, e->cursor);
    while (letters-- > 0 && e->cursor < last) e->cursor = after_letter(e, e->cursor);
    return true;
}

/* Adds this moment to what Ctrl+_ goes back to. Takes the text. */
static void push_undo(Editor *e, Moment moment) {
    if (e->undo_count == UNDO_MOST) {
        free(e->undo[0].text);
        memmove(e->undo, e->undo + 1, (UNDO_MOST - 1) * sizeof(e->undo[0]));
        e->undo_count--;
    }
    e->undo[e->undo_count++] = moment;
}

/* Ctrl+_: back to how it was before the last change. */
static void undo(Editor *e) {
    if (e->undo_count == 0) return;
    Moment moment = e->undo[--e->undo_count];
    replace_all(e, moment.text, moment.cursor);
    free(moment.text);
}

/* ---------- Earlier inputs ---------- */

/* An older or newer one that starts with what was typed before the first press. */
static void show_history(Editor *e, bool older) {
    size_t count = history_count(), place = e->history_place;
    if (place == count) {
        if (!older) return;
        free(e->unfinished);
        e->unfinished = copy_string(e->text);
        e->prefix = strchr(e->text, '\n') ? 0 : e->length;
    }
    for (;;) {
        if (older ? place == 0 : place == count) return;
        /* (size_t)-1 is the biggest number there is. Adding it goes around past 0 and comes out one lower, which C promises for numbers
         * without a sign. */
        place += older ? (size_t)-1 : 1;
        if (place == count || strncmp(history_at(place), e->unfinished, e->prefix) == 0) break;
    }
    e->history_place = place;
    replace_all(e, place == count ? e->unfinished : history_at(place), SIZE_MAX);
    if (!older) e->cursor = line_end(e, 0);   /* so pressing it again walks through the lines */
}

/* What's searched for. */
static void set_query(Editor *e, const char *text) {
    e->query.length = 0;
    add_text(&e->query, text);
}

/* Ctrl+R: starts at the newest input and goes back from there. */
static void start_search(Editor *e) {
    e->searching = true;
    e->not_found = false;
    e->match = history_count();
    set_query(e, "");
    free(e->before_search.text);
    e->before_search = (Moment){ copy_string(e->text), e->cursor };
}

/* Looks from this place on. Capitals only matter if there are some in what's looked for. */
static void search_from(Editor *e, size_t place, bool older) {
    const char *query = e->query.bytes;
    if (!*query) {
        e->not_found = false;
        e->match = history_count();
        replace_all(e, e->before_search.text, e->before_search.cursor);
        return;
    }
    bool capitals = false;
    for (const char *c = query; *c; c++) if (*c >= 'A' && *c <= 'Z') capitals = true;
    for (; place < history_count(); place += older ? (size_t)-1 : 1) {   /* 0 - 1 is past the end too */
        const char *text = history_at(place), *found = capitals ? strstr(text, query) : strcasestr(text, query);
        if (!found) continue;
        e->match = place;
        e->not_found = false;
        replace_all(e, text, (size_t)(found - text));
        return;
    }
    e->not_found = true;
}

/* Takes what was found, or goes back to what was there before. */
static void finish_search(Editor *e, bool keep) {
    e->searching = false;
    if (e->query.length > 0) {
        free(g_last_search);
        g_last_search = copy_string(e->query.bytes);
    }
    if (!keep) replace_all(e, e->before_search.text, e->before_search.cursor);
    else if (e->match < history_count()) {   /* up and down go on from here */
        e->history_place = e->match;
        e->prefix = 0;
        free(e->unfinished);
        e->unfinished = copy_string(e->before_search.text);
    }
}

/* ---------- Tab ---------- */

/* Tab: at the start of a line it indents, else it asks complete.c what fits. */
static void complete(Editor *e) {
    size_t start = line_start(e, e->cursor);
    if (start + strspn(e->text + start, " \t") >= e->cursor) { insert(e, "        ", INDENT); return; }
    choices_free(&e->choices);
    find_choices(e->question->rt, e->text, e->cursor, &e->choices);
    const Choices *choices = &e->choices;
    if (choices->count == 0) return;
    const char *first = choices->items[0];
    size_t same = strlen(first), typed = e->cursor - choices->start;
    for (size_t i = 1; i < choices->count; i++) {
        size_t length = 0;
        while (length < same && first[length] == choices->items[i][length]) length++;
        same = length;
    }
    while (same > typed && ((unsigned char)first[same] & 0xc0) == 0x80) same--;   /* whole letters */
    if (same > typed) insert(e, first + typed, same - typed);
    else if (choices->count > 1 || choices->note[0]) e->listing = true;
}

/* ---------- Keys ---------- */

/* Reads what's there into g_input; waits at most this long (-1: until something or Ctrl+C comes). Ctrl+C is
 * blocked while a line is typed, except in here, so it can't come unseen just before the wait. */
static bool read_input(int milliseconds) {
    struct pollfd terminal = { .fd = STDIN_FILENO, .events = POLLIN };
    struct timespec time = { .tv_sec = milliseconds / 1000, .tv_nsec = (long)(milliseconds % 1000) * 1000000 };
wait:
    if (ppoll(&terminal, 1, milliseconds < 0 ? NULL : &time, &g_usual_signals) <= 0) return false;
    /* Ctrl+C and another key at the same moment: ppoll only tells about the key. But the terminal throws away
     * what was typed before Ctrl+C, so Ctrl+C came first. */
    sigset_t waiting;
    if (sigpending(&waiting) == 0 && sigismember(&waiting, SIGINT)) {
        sigset_t held;
        sigprocmask(SIG_SETMASK, &g_usual_signals, &held);   /* it arrives here */
        sigprocmask(SIG_SETMASK, &held, NULL);
        errno = EINTR;
        return false;
    }
    if (g_input_start == g_input_end) g_input_start = g_input_end = 0;
    if (g_input_capacity - g_input_end < 4096) {
        g_input_capacity = g_input_capacity * 2 + 8192;
        g_input = realloc(g_input, g_input_capacity);
        if (!g_input) out_of_memory();
    }
    ssize_t count;
    do count = read(STDIN_FILENO, g_input + g_input_end, 4096); while (count < 0 && errno == EINTR);
    /* Nothing there after all: Ctrl+C came since ppoll, and the terminal threw the key away. A read that waits would
     * wait with Ctrl+C blocked. ppoll lets it in. */
    if (count == 0 && !(terminal.revents & (POLLHUP | POLLERR | POLLNVAL))) goto wait;
    if (count <= 0) { errno = 0; return false; }
    g_input_end += (size_t)count;
    return true;
}

/* The next byte, or -1 if none comes in time. */
/* int and not char, so that there's room for -1 besides the 256 bytes. (unsigned char) keeps them apart: as char, the byte 0xff would be -1
 * too. */
static int next_byte(int milliseconds) {
    if (g_input_start == g_input_end && !read_input(milliseconds)) return -1;
    return (unsigned char)g_input[g_input_start++];
}

/* A key is an int: a byte (0 to 255), or one of these for keys that send several bytes. They start at 1000, far away from the bytes, so one
 * switch can have both. */
enum { KEY_OTHER = 1000, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_DELETE, KEY_WORD_LEFT, KEY_WORD_RIGHT, KEY_PASTE, KEY_NEW_LINE, KEY_ESCAPE };

/* What follows an escape byte: "[A", "OA", "[1;5D", "[3~", "b", ... */
static int read_escape(void) {
    int byte = next_byte(50);
    if (byte < 0) return KEY_ESCAPE;
    if (byte == '\r' || byte == '\n') return KEY_NEW_LINE;
    if (byte == 'b') return KEY_WORD_LEFT;
    if (byte == 'f') return KEY_WORD_RIGHT;
    if (byte != '[' && byte != 'O') return KEY_OTHER;
    int numbers[2] = { 0, 0 }, count = 0;
    for (;;) {
        byte = next_byte(50);
        if (byte >= '0' && byte <= '9') { if (numbers[count] < 10000) numbers[count] = numbers[count] * 10 + byte - '0'; }
        else if (byte == ';' && count == 0) count = 1;
        else if (byte < 0x20 || byte >= 0x40) break;   /* the last byte */
    }
    bool with_control = numbers[1] >= 3;   /* 3: Alt, 5: Ctrl */
    switch (byte) {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return with_control ? KEY_WORD_RIGHT : KEY_RIGHT;
        case 'D': return with_control ? KEY_WORD_LEFT : KEY_LEFT;
        case 'H': return KEY_HOME;
        case 'F': return KEY_END;
        case '~':
            switch (numbers[0]) {
                case 1: case 7: return KEY_HOME;
                case 4: case 8: return KEY_END;
                case 3:         return KEY_DELETE;
                case 200:       return KEY_PASTE;
                default:        return KEY_OTHER;
            }
        default: return KEY_OTHER;
    }
}

/* A paste is one piece of text, whatever is in it: nothing of it runs before Enter. */
static char *read_paste(void) {
    static const char end[] = "\x1b[201~";
    char *found = NULL;
    do {
        found = memmem(g_input + g_input_start, g_input_end - g_input_start, end, 6);
    } while (!found && read_input(3000));
    size_t length = found ? (size_t)(found - (g_input + g_input_start)) : g_input_end - g_input_start;
    char *text = malloc(length + 1), *out = text;
    if (!text) out_of_memory();
    for (size_t i = 0; i < length; i++) {
        char c = g_input[g_input_start + i];
        if (c == '\r') {
            *out++ = '\n';
            if (i + 1 < length && g_input[g_input_start + i + 1] == '\n') i++;
        } else if ((unsigned char)c >= 32 ? c != 127 : c == '\n' || c == '\t') *out++ = c;
    }
    while (out > text && out[-1] == '\n') out--;
    *out = '\0';
    g_input_start += length + (found ? 6 : 0);
    return text;
}

#define CONTROL(letter) ((letter) & 31)

/* A key while searching; false if it isn't for the search, which is over then. */
static bool search_key(Editor *e, int key) {
    size_t count = history_count(), length = e->query.length;
    switch (key) {
        case CONTROL('R'):
            if (length == 0 && g_last_search) { set_query(e, g_last_search); search_from(e, count - 1, true); }
            else if (length > 0) search_from(e, (e->match < count ? e->match : count) - 1, true);
            return true;
        case CONTROL('S'):
            if (e->match < count) search_from(e, e->match + 1, false);
            return true;
        case 127: case 8:
            while (length > 0 && ((unsigned char)e->query.bytes[--length] & 0xc0) == 0x80) { }
            e->query.length = length;
            e->query.bytes[length] = '\0';
            search_from(e, count - 1, true);
            return true;
        case KEY_PASTE: {
            char *text = read_paste();
            text[strcspn(text, "\n")] = '\0';
            add_text(&e->query, text);
            free(text);
            search_from(e, e->match < count ? e->match : count - 1, true);
            return true;
        }
        case KEY_ESCAPE: case CONTROL('G'): case CONTROL('C'): finish_search(e, false); return true;
        case '\r': case '\n': finish_search(e, true); return true;
        default: break;
    }
    if (key >= 32 && key < 256) {
        char byte = (char)key;
        add(&e->query, &byte, 1);
        search_from(e, e->match < count ? e->match : count - 1, true);
        return true;
    }
    finish_search(e, true);
    return false;
}

/* The keys that only change the text or move the cursor. "again": the key before this one was of the same kind. */
static void edit_key(Editor *e, int key, bool again) {
    size_t start = line_start(e, e->cursor), end = line_end(e, e->cursor);
    switch (key) {
        case KEY_UP:    case CONTROL('P'): if (!move_line(e, true)) show_history(e, true); break;
        case KEY_DOWN:  case CONTROL('N'): if (!move_line(e, false)) show_history(e, false); break;
        case KEY_LEFT:  case CONTROL('B'): e->cursor = before_letter(e, e->cursor); break;
        case KEY_RIGHT: case CONTROL('F'): e->cursor = after_letter(e, e->cursor); break;
        case KEY_HOME:  case CONTROL('A'): e->cursor = start; break;
        case KEY_END:   case CONTROL('E'): e->cursor = end; break;
        case KEY_WORD_LEFT:  e->cursor = word_left(e, e->cursor); break;
        case KEY_WORD_RIGHT: e->cursor = word_right(e, e->cursor); break;
        case KEY_DELETE: case CONTROL('D'): delete_between(e, e->cursor, after_letter(e, e->cursor)); break;
        case 127: case 8:  delete_between(e, before_letter(e, e->cursor), e->cursor); break;
        case CONTROL('W'): kill_between(e, word_left(e, e->cursor), e->cursor, again); break;
        case CONTROL('U'): kill_between(e, start, e->cursor, again); break;
        case CONTROL('K'): kill_between(e, e->cursor, end > e->cursor || end == e->length ? end : end + 1, again); break;
        case CONTROL('Y'): if (g_killed) insert(e, g_killed, strlen(g_killed)); break;
        case KEY_NEW_LINE: new_line(e); break;
        case KEY_PASTE: {
            char *text = read_paste();
            insert(e, text, strlen(text));
            free(text);
            break;
        }
        case '\t': complete(e); break;
        default:
            if (key < 32 || key >= 256) break;
            char byte = (char)key;
            insert(e, &byte, 1);
            move_end_back(e);
            break;
    }
}

typedef enum { KIND_OTHER, KIND_TYPING, KIND_KILLING } Kind;

/* Reads one input, from the first key until Enter. It shows everything, waits for a key, changes something, and starts again. */
LineResult line_editor_read(const Question *question, char **text) {
    Editor e = { .question = question, .history_place = history_count() };
    LineResult result = LINE_END;
    Kind last = KIND_OTHER;
    *text = NULL;
    sigset_t held;
    sigemptyset(&held);
    sigaddset(&held, SIGINT);
    sigaddset(&held, SIGWINCH);
    sigprocmask(SIG_BLOCK, &held, &g_usual_signals);
    if (!start_raw()) { sigprocmask(SIG_SETMASK, &g_usual_signals, NULL); return LINE_END; }
    insert(&e, "", 0);
    show(&e, SHOW_WINDOW);

    for (bool reading = true; reading;) {
        int key = next_byte(-1);
        if (key < 0 && rt_take_interrupt()) key = CONTROL('C');
        else if (key < 0 && errno == EINTR) { show(&e, SHOW_WINDOW); continue; }   /* a new window size */
        if (key < 0) break;   /* the terminal is gone */
        if (key == 27) key = read_escape();

        if (key != '\t') e.listing = false;
        if (e.searching && search_key(&e, key)) key = KEY_OTHER;
        if (key == '\r' || key == '\n') {
            char note[sizeof(e.choices.note)] = "";
            if (e.text[strspn(e.text, " \t\n")] == '\0' || question->finished(question->rt, e.text, note, sizeof(note))) {
                result = LINE_READ;
                break;
            }
            key = KEY_NEW_LINE;
            if (note[0]) {
                choices_free(&e.choices);
                snprintf(e.choices.note, sizeof(e.choices.note), "%s", note);
                e.listing = true;
            }
        }
        Kind kind = key >= 32 && key < 256 && key != 127 ? KIND_TYPING : key == CONTROL('W') || key == CONTROL('U') || key == CONTROL('K') ? KIND_KILLING : KIND_OTHER;
        switch (key) {
            case CONTROL('C'): result = LINE_CANCELLED; reading = false; break;
            case CONTROL('Z'):
                line_editor_restore();
                send("\r\n", 2);
                raise(SIGTSTP);
                if (!start_raw()) reading = false;
                forget_screen(&e);
                break;
            case CONTROL('L'): send("\x1b[H\x1b[2J", 7); forget_screen(&e); break;
            case CONTROL('R'): start_search(&e); break;
            case CONTROL('_'): undo(&e); break;
            case CONTROL('D'):
                if (e.length == 0) { reading = false; break; }
                /* fall through */
            default: {
                bool again = kind == last && kind != KIND_OTHER;
                /* letters typed in a row are undone together */
                Moment before = again && kind == KIND_TYPING ? (Moment){ 0 } : (Moment){ copy_string(e.text), e.cursor };
                edit_key(&e, key, again);
                if (before.text && strcmp(before.text, e.text) != 0) push_undo(&e, before);
                else free(before.text);
                break;
            }
        }
        last = kind;
        /* with more input waiting (a held key) one picture at the end is enough */
        if (reading && g_input_start == g_input_end) show(&e, SHOW_WINDOW);
    }

    if (g_raw) {
        e.cursor = e.length;
        e.searching = e.listing = false;
        show(&e, result == LINE_READ ? SHOW_ALL : SHOW_WINDOW);
        if (result == LINE_CANCELLED) send("^C", 2);
        send("\r\n", 2);
    }
    line_editor_restore();
    sigprocmask(SIG_SETMASK, &g_usual_signals, NULL);   /* a Ctrl+C after Enter arrives here, and stops what was typed */
    while (e.undo_count > 0) free(e.undo[--e.undo_count].text);
    choices_free(&e.choices);
    free(e.before_search.text);
    free(e.query.bytes);
    free(e.unfinished);
    free(e.widths);
    if (result == LINE_READ) *text = e.text;
    else free(e.text);
    return result;
}
