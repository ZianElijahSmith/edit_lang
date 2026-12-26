/* Typing at the prompt: arrow keys, history, long lines, pasted text. No library: GNU readline is under version 3 of
 * the GPL, which can't be mixed with edit_lang's version 2.
 * The terminal is only in raw mode while a line is being typed. A running program finds it the way it was. */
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

#define HISTORY_LINES 1000
#define TAB_WIDTH 2

static struct termios        g_usual;            /* the terminal as we found it */
static sigset_t              g_usual_signals;
static volatile sig_atomic_t g_raw = 0;

/* Bytes that came in and weren't used yet: a paste can hold many lines. */
static char  *g_input = NULL;
static size_t g_input_start = 0, g_input_end = 0, g_input_capacity = 0;
static bool   g_pasting = false;

static char  *g_history[HISTORY_LINES];
static size_t g_history_count = 0;

typedef struct {
    const char *prompt;
    char       *text;
    size_t      length, capacity;
    size_t      cursor;          /* a byte offset, always at the start of a letter */
    size_t      cursor_row;      /* where the cursor is on the screen, counted from the prompt's row */
    size_t      history_place;   /* g_history_count: the line being typed */
    char       *unfinished;      /* that line, while an older one is shown */
} Editor;

static void out_of_memory(void) { line_editor_restore(); fprintf(stderr, "edit: out of memory\n"); exit(1); }

/* ---------- The terminal ---------- */

bool line_editor_works(void) {
    const char *terminal = getenv("TERM");
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && terminal && *terminal && strcmp(terminal, "dumb") != 0;
}

static void send(const char *bytes, size_t length) {
    while (length > 0) {
        ssize_t count = write(STDOUT_FILENO, bytes, length);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return;
        bytes += count;
        length -= (size_t)count;
    }
}

static bool start_raw(void) {
    static bool known = false;
    if (!known) {
        if (tcgetattr(STDIN_FILENO, &g_usual) != 0) return false;
        setlocale(LC_CTYPE, "C.UTF-8");   /* for wcwidth: how wide a letter is */
        known = true;
    }
    struct termios raw = g_usual;
    raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INLCR | IGNCR | ISTRIP | IXON);
    /* Ctrl+C stays a signal. As a byte it could get lost: pressed right after Enter, it would wait in the
     * input for the next line, while the program it was meant for runs on. */
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN);
    raw.c_cc[VSUSP] = _POSIX_VDISABLE;   /* Ctrl+Z has to give the terminal back first, so it comes as a byte */
    raw.c_cc[VQUIT] = _POSIX_VDISABLE;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) != 0) return false;
    g_raw = 1;
    send("\x1b[?2004h", 8);   /* pasted text comes between two marks */
    return true;
}

void line_editor_restore(void) {
    if (!g_raw) return;
    g_raw = 0;
    ssize_t ignored = write(STDOUT_FILENO, "\x1b[?2004l", 8);
    (void)ignored;
    tcsetattr(STDIN_FILENO, TCSADRAIN, &g_usual);
}

static size_t screen_columns(void) {
    struct winsize size;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0 || size.ws_col < 4) return 80;
    return size.ws_col;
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
    wchar_t letter = (wchar_t)(s[0] & (0xff >> (size + 1)));
    for (size_t i = 1; i < size; i++) {
        if ((s[i] & 0xc0) != 0x80) return 1;
        letter = (wchar_t)(((uint32_t)letter << 6) | (s[i] & 0x3f));
    }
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

static size_t before_letter(const Editor *e, size_t at) {
    size_t place = 0;
    for (;;) {
        size_t next = after_letter(e, place);
        if (next >= at || next == place) return place;
        place = next;
    }
}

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

/* ---------- Showing the line ---------- */

typedef struct { char *bytes; size_t length, capacity; } Output;

static void add(Output *out, const char *bytes, size_t length) {
    if (out->length + length > out->capacity) {
        out->capacity = (out->length + length) * 2 + 256;
        out->bytes = realloc(out->bytes, out->capacity);
        if (!out->bytes) out_of_memory();
    }
    memcpy(out->bytes + out->length, bytes, length);
    out->length += length;
}

static void add_move(Output *out, size_t count, char direction) {
    if (count == 0) return;
    char move[32];
    add(out, move, (size_t)snprintf(move, sizeof(move), "\x1b[%zu%c", count, direction));
}

/* Draws the prompt and the whole line again, over as many rows as it takes, and puts the cursor back. */
static void show(Editor *e) {
    Output out = { 0 };
    size_t columns = screen_columns();
    size_t row = 0, column = strlen(e->prompt), cursor_row = 0, cursor_column = column;

    add_move(&out, e->cursor_row, 'A');
    add(&out, "\r\x1b[J", 4);
    add(&out, e->prompt, strlen(e->prompt));
    for (size_t at = 0;;) {
        size_t width = 1, size = 0;
        if (at < e->length) size = letter_at(e->text, e->length, at, &width);
        /* Go to the next row ourselves: terminals differ in when they do. A wide letter may need it one column
         * early, and the marks on the last letter of a row still belong to that row. */
        if (column + width > columns) {
            add(&out, "\r\n", 2);
            row++;
            column = 0;
        }
        if (at == e->cursor) { cursor_row = row; cursor_column = column; }
        if (at == e->length) break;
        unsigned char first = (unsigned char)e->text[at];
        if (first == '\t') add(&out, "        ", TAB_WIDTH);
        else if (first < 32 || first == 127 || (first >= 0x80 && size == 1)) add(&out, "?", 1);
        else add(&out, e->text + at, size);
        column += width;
        at += size;
    }
    add_move(&out, row - cursor_row, 'A');
    add(&out, "\r", 1);
    add_move(&out, cursor_column, 'C');
    send(out.bytes, out.length);
    free(out.bytes);
    e->cursor_row = cursor_row;
}

/* ---------- Changing the line ---------- */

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

static void delete_between(Editor *e, size_t start, size_t end) {
    memmove(e->text + start, e->text + end, e->length - end);
    e->length -= end - start;
    e->cursor = start;
    e->text[e->length] = '\0';
}

static void show_history(Editor *e, bool older) {
    if (older ? e->history_place == 0 : e->history_place == g_history_count) return;
    if (e->history_place == g_history_count) {
        free(e->unfinished);
        e->unfinished = copy_string(e->text);
    }
    e->history_place += older ? (size_t)-1 : 1;
    const char *line = e->history_place == g_history_count ? e->unfinished : g_history[e->history_place];
    delete_between(e, 0, e->length);
    insert(e, line, strlen(line));
}

void line_editor_remember(const char *line) {
    if (line[strspn(line, " \t")] == '\0') return;
    if (g_history_count > 0 && strcmp(g_history[g_history_count - 1], line) == 0) return;
    if (g_history_count == HISTORY_LINES) {
        free(g_history[0]);
        memmove(g_history, g_history + 1, (HISTORY_LINES - 1) * sizeof(g_history[0]));
        g_history_count--;
    }
    g_history[g_history_count++] = copy_string(line);
}

/* ---------- Keys ---------- */

/* Reads what's there into g_input; waits at most this long (-1: until something or Ctrl+C comes). Ctrl+C is
 * blocked while a line is typed, except in here, so it can't come unseen just before the wait. */
static bool read_input(int milliseconds) {
    struct pollfd terminal = { .fd = STDIN_FILENO, .events = POLLIN };
    struct timespec time = { .tv_sec = milliseconds / 1000, .tv_nsec = (long)(milliseconds % 1000) * 1000000 };
    if (ppoll(&terminal, 1, milliseconds < 0 ? NULL : &time, &g_usual_signals) <= 0) return false;
    if (g_input_start == g_input_end) g_input_start = g_input_end = 0;
    if (g_input_capacity - g_input_end < 4096) {
        g_input_capacity = g_input_capacity * 2 + 8192;
        g_input = realloc(g_input, g_input_capacity);
        if (!g_input) out_of_memory();
    }
    ssize_t count;
    do count = read(STDIN_FILENO, g_input + g_input_end, 4096); while (count < 0 && errno == EINTR);
    if (count <= 0) { errno = 0; return false; }
    g_input_end += (size_t)count;
    return true;
}

/* The next byte, or -1 if none comes in time. */
static int next_byte(int milliseconds) {
    if (g_input_start == g_input_end && !read_input(milliseconds)) return -1;
    return (unsigned char)g_input[g_input_start++];
}

/* The rest of a paste has to be here before a line of it runs: the terminal shows what comes while a program is running. */
static void read_whole_paste(void) {
    while (!memmem(g_input + g_input_start, g_input_end - g_input_start, "\x1b[201~", 6) && read_input(500)) { }
}

enum { KEY_OTHER = 1000, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_DELETE, KEY_WORD_LEFT, KEY_WORD_RIGHT, KEY_PASTE, KEY_PASTE_END };

/* What follows an escape byte: "[A", "OA", "[1;5D", "[3~", "b", ... */
static int read_escape(void) {
    int byte = next_byte(50);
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
                case 201:       return KEY_PASTE_END;
                default:        return KEY_OTHER;
            }
        default: return KEY_OTHER;
    }
}

#define CONTROL(letter) ((letter) & 31)

LineResult line_editor_read(const char *prompt, char **line) {
    Editor e = { .prompt = prompt, .history_place = g_history_count };
    LineResult result = LINE_END;
    *line = NULL;
    sigset_t interrupt;
    sigemptyset(&interrupt);
    sigaddset(&interrupt, SIGINT);
    sigprocmask(SIG_BLOCK, &interrupt, &g_usual_signals);
    if (!start_raw()) { sigprocmask(SIG_SETMASK, &g_usual_signals, NULL); return LINE_END; }
    insert(&e, "", 0);
    show(&e);

    for (bool reading = true; reading;) {
        int key = next_byte(-1);
        if (key < 0 && rt_take_interrupt()) key = CONTROL('C');
        else if (key < 0 && errno == EINTR) continue;   /* another signal */
        if (key < 0) break;   /* the terminal is gone */
        if (key == 27) key = read_escape();
        switch (key) {
            case '\r':
            case '\n':
                if (g_pasting) read_whole_paste();
                result = LINE_READ;
                reading = false;
                break;
            case CONTROL('C'): result = LINE_CANCELLED; reading = false; break;
            case CONTROL('D'):
                if (e.length == 0) reading = false;
                else delete_between(&e, e.cursor, after_letter(&e, e.cursor));
                break;
            case CONTROL('Z'):
                line_editor_restore();
                send("\r\n", 2);
                raise(SIGTSTP);
                if (!start_raw()) { reading = false; break; }
                e.cursor_row = 0;
                break;
            case KEY_PASTE:      g_pasting = true; break;
            case KEY_PASTE_END:  g_pasting = false; break;
            case KEY_UP:    case CONTROL('P'): show_history(&e, true); break;
            case KEY_DOWN:  case CONTROL('N'): show_history(&e, false); break;
            case KEY_LEFT:  case CONTROL('B'): e.cursor = before_letter(&e, e.cursor); break;
            case KEY_RIGHT: case CONTROL('F'): e.cursor = after_letter(&e, e.cursor); break;
            case KEY_HOME:  case CONTROL('A'): e.cursor = 0; break;
            case KEY_END:   case CONTROL('E'): e.cursor = e.length; break;
            case KEY_WORD_LEFT:  e.cursor = word_left(&e, e.cursor); break;
            case KEY_WORD_RIGHT: e.cursor = word_right(&e, e.cursor); break;
            case KEY_DELETE:   delete_between(&e, e.cursor, after_letter(&e, e.cursor)); break;
            case 127: case 8:  delete_between(&e, before_letter(&e, e.cursor), e.cursor); break;
            case CONTROL('W'): delete_between(&e, word_left(&e, e.cursor), e.cursor); break;
            case CONTROL('U'): delete_between(&e, 0, e.cursor); break;
            case CONTROL('K'): delete_between(&e, e.cursor, e.length); break;
            case CONTROL('L'): send("\x1b[H\x1b[2J", 7); e.cursor_row = 0; break;
            case '\t':         insert(&e, g_pasting ? "\t" : "  ", g_pasting ? 1 : 2); break;
            default:
                if (key >= 32 && key < 256) { char byte = (char)key; insert(&e, &byte, 1); }
                break;
        }
        /* with more input waiting (a paste, a held key) one picture at the end is enough */
        if (reading && g_input_start == g_input_end) show(&e);
    }

    if (g_raw) {
        e.cursor = e.length;
        show(&e);
        if (result == LINE_CANCELLED) send("^C", 2);
        send("\r\n", 2);
    }
    line_editor_restore();
    sigprocmask(SIG_SETMASK, &g_usual_signals, NULL);   /* a Ctrl+C after Enter arrives here, and stops what was typed */
    free(e.unfinished);
    if (result == LINE_READ) *line = e.text;
    else free(e.text);
    return result;
}
