/* What's outside of the program: other programs, the keyboard and the window, reading from anything that's open, and UDP.
 *
 * This file, outside.c, is used by builtins.c. What they use is declared in edit.h. */
#include "edit.h"
#include "web.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define CALLER __builtin_return_address(0)

/* A word as the number of an open file. What doesn't fit in an int becomes -1, which is never open: see file_number in runtime.c. */
static int file_number(int64_t fd) { return fd >= 0 && fd <= INT_MAX ? (int)fd : -1; }

/* A text that grows */
typedef struct { char *text; size_t length, capacity; } Builder;
static void build(Builder *builder, const char *part, size_t length) {
    if (builder->length + length + 1 > builder->capacity) {
        builder->capacity = (builder->length + length + 1) * 2;
        builder->text = realloc(builder->text, builder->capacity);
        if (!builder->text) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    }
    if (length) memcpy(builder->text + builder->length, part, length);
    builder->length += length;
    builder->text[builder->length] = '\0';
}

/* ---------- Starting other programs ---------- */

/* The words of a command, for execvp: a list of texts, or one text for the shell. "words" is new memory that the caller frees. The texts in it
 * belong to the program. char ** and not const char **, because that's what execvp takes; it doesn't change them. */
typedef struct { char **words; size_t count; bool wrong; } Command;

static void add_word(void *context, int64_t key, int64_t value) {
    (void)key;
    Command *command = context;
    char *word = (char *)(uintptr_t)value;
    if (!rt_is_text(value) || strlen(word) != rt_text_length(word)) command->wrong = true;   /* a binary with a 0 in it would be cut off */
    else command->words[command->count++] = word;
}

static bool need_command(Runtime *rt, void *caller, const char *who, int64_t word, Command *command) {
    *command = (Command){ 0 };
    if (rt_is_text(word)) {
        static char shell[] = "sh", option[] = "-c";
        command->words = rt_take_memory(4 * sizeof(char *));
        command->words[0] = shell;
        command->words[1] = option;
        command->words[2] = (char *)(uintptr_t)word;
        command->count = 3;
    } else if (rt_kind_of(word) == HANDED_LIST && rt_collection_count(word) > 0) {
        command->words = rt_take_memory((rt_collection_count(word) + 1) * sizeof(char *));
        rt_visit_collection(word, add_word, command);
    } else command->wrong = true;
    if (command->wrong) {
        free(command->words);
        rt_error(rt, caller, "%s: a command is a text for the shell, or a list of texts: the program and its words, like [\"ls\", \"-l\"]", who);
        return false;
    }
    command->words[command->count] = NULL;
    return true;
}

/* Starts it, and gives its number, or -1 with errno. input and output are what it gets as its keyboard and its screen; -1: the same as edit.
 *
 * fork makes a second edit_lang, which then becomes the other program. If it can't (there's no such program), it says why through "news", a pipe
 * that closes by itself when it works. So the caller hears about it, and not only the screen. */
static pid_t start(const Command *command, int input, int output) {
    int news[2];
    if (pipe2(news, O_CLOEXEC) != 0) return -1;
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {                        /* in here only what's allowed after a fork: no malloc, no printf */
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        if ((input < 0 || dup2(input, 0) >= 0) && (output < 0 || dup2(output, 1) >= 0)) execvp(command->words[0], command->words);
        int why = errno;
        ssize_t ignored = write(news[1], &why, sizeof(why));
        (void)ignored;
        _exit(127);
    }
    int why = child < 0 ? errno : 0;
    close(news[1]);
    if (child > 0) {
        ssize_t got;
        do got = read(news[0], &why, sizeof(why)); while (got < 0 && errno == EINTR);
        if (got == (ssize_t)sizeof(why)) { while (waitpid(child, NULL, 0) < 0 && errno == EINTR) { } child = -1; }
    }
    close(news[0]);
    errno = why;
    return child;
}

/* Exit codes as the shell gives them: what the program said, or 128 and the signal that ended it */
static int64_t exit_code_of(int status) { return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status); }

static int64_t wait_for(pid_t child) {
    int status;
    while (waitpid(child, &status, 0) < 0) if (errno != EINTR || rt_stop_wanted()) return -(int64_t)errno;
    return exit_code_of(status);
}

/* While a command has the screen, Ctrl+C is for the command, and edit goes on: what system() in C does. */
typedef struct { struct sigaction interrupt, quit; } Held;
static void hold_signals(Held *held) {
    struct sigaction ignore = { .sa_handler = SIG_IGN };
    sigaction(SIGINT, &ignore, &held->interrupt);
    sigaction(SIGQUIT, &ignore, &held->quit);
}
static void give_signals_back(const Held *held) {
    sigaction(SIGINT, &held->interrupt, NULL);
    sigaction(SIGQUIT, &held->quit, NULL);
}

/* run_command("ls | wc -l") goes to the shell. run_command(["rm", name]) starts the program itself: whatever is in name, it's only a name. */
int64_t rt_builtin_run_command(Runtime *rt, int64_t word) {
    Command command;
    if (!need_command(rt, CALLER, "run_command", word, &command)) return 0;
    Held held;
    hold_signals(&held);
    pid_t child = start(&command, -1, -1);
    int64_t code = child < 0 ? -(int64_t)errno : wait_for(child);
    give_signals_back(&held);
    free(command.words);
    rt_line_ended();
    return code;
}

/* command_output("ls"), or a list: what it prints comes back as a text. */
int64_t rt_builtin_command_output(Runtime *rt, int64_t word) {
    Command command;
    if (!need_command(rt, CALLER, "command_output", word, &command)) return 0;
    int output[2];
    if (pipe2(output, O_CLOEXEC) != 0) { free(command.words); rt_error(rt, CALLER, "command_output: %s", strerror(errno)); return 0; }
    pid_t child = start(&command, -1, output[1]);
    int why = errno;
    close(output[1]);
    char name[80];
    snprintf(name, sizeof(name), "%.70s", command.words[0]);
    free(command.words);
    if (child < 0) { close(output[0]); rt_error(rt, CALLER, "command_output: %s: %s", name, strerror(why)); return 0; }
    Builder builder = { 0 };
    build(&builder, "", 0);
    char buffer[4096];
    for (;;) {
        ssize_t count = read(output[0], buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR && !rt_stop_wanted()) continue;
        if (count <= 0) break;
        build(&builder, buffer, (size_t)count);
    }
    close(output[0]);
    wait_for(child);
    return rt_hand_out_read(builder.text, builder.length);
}

/* start_program(command): it runs next to this one. A map with its number, and two open files: what's written to "input" it reads as if it were
 * typed, and what it prints can be read from "output". */
int64_t rt_builtin_start_program(Runtime *rt, int64_t word) {
    Command command;
    if (!need_command(rt, CALLER, "start_program", word, &command)) return 0;
    int input[2] = { -1, -1 }, output[2] = { -1, -1 };
    pid_t child = -1;
    if (pipe2(input, O_CLOEXEC) == 0 && pipe2(output, O_CLOEXEC) == 0) child = start(&command, input[0], output[1]);
    int why = errno;
    char name[80];
    snprintf(name, sizeof(name), "%.70s", command.words[0]);
    free(command.words);
    if (input[0] >= 0) close(input[0]);
    if (output[1] >= 0) close(output[1]);
    if (child < 0) {
        if (input[1] >= 0) close(input[1]);
        if (output[0] >= 0) close(output[0]);
        rt_error(rt, CALLER, "start_program: %s: %s", name, strerror(why));
        return 0;
    }
    int64_t map = rt_map_new();
    rt_map_put(rt, map, "pid", child);
    rt_map_put(rt, map, "input", input[1]);
    rt_map_put(rt, map, "output", output[0]);
    return map;
}

/* wait_program(pid): waits until it ends, and gives its exit code. Only for programs that this one started. */
int64_t rt_builtin_wait_program(int64_t pid) {
    fflush(stdout);
    return pid > 0 && pid <= INT_MAX ? wait_for((pid_t)pid) : -ECHILD;   /* waitpid(-1) would take any of them */
}

/* send_signal(pid, "end"). The names are what a signal is for; the ones Linux has work too. */
int64_t rt_builtin_send_signal(Runtime *rt, int64_t pid, int64_t signal_word) {
    static const struct { const char *name, *in_linux; int number; } SIGNALS[] = {
        { "end", "TERM", SIGTERM }, { "kill", "KILL", SIGKILL }, { "interrupt", "INT", SIGINT }, { "pause", "STOP", SIGSTOP }, { "continue", "CONT", SIGCONT },
        { "reload", "HUP", SIGHUP }, { "user_1", "USR1", SIGUSR1 }, { "user_2", "USR2", SIGUSR2 },
    };
    /* kill(0) and kill(-1) in C mean a whole group of programs, or all of them. Nobody means that by mistake twice. */
    if (pid <= 0 || pid > INT_MAX) { rt_error(rt, CALLER, "send_signal: %lld is no number of a program", (long long)pid); return 0; }
    int number = -1;
    if (rt_is_text(signal_word)) {
        const char *name = (const char *)(uintptr_t)signal_word;
        if (strncmp(name, "SIG", 3) == 0) name += 3;
        for (size_t i = 0; i < sizeof(SIGNALS) / sizeof(SIGNALS[0]); i++) if (strcmp(name, SIGNALS[i].name) == 0 || strcmp(name, SIGNALS[i].in_linux) == 0) number = SIGNALS[i].number;
        if (number < 0) { rt_error(rt, CALLER, "send_signal: there's no signal \"%.40s\": end, kill, interrupt, pause, continue, reload, user_1, user_2, or a number", name); return 0; }
    } else if (signal_word >= 0 && signal_word <= 64) number = (int)signal_word;
    else { rt_error(rt, CALLER, "send_signal: %lld is no signal", (long long)signal_word); return 0; }
    return kill((pid_t)pid, number) == 0 ? 0 : -(int64_t)errno;
}

/* set_environment(name, value): a setting for this program, and for those it starts from now on. nil takes it away. */
int64_t rt_builtin_set_environment(Runtime *rt, const char *name, int64_t value) {
    if (value && !rt_is_text(value)) { rt_error(rt, CALLER, "set_environment: the value has to be a text, or nil to take the setting away"); return 0; }
    int result = value ? setenv(name, (const char *)(uintptr_t)value, 1) : unsetenv(name);
    return result == 0 ? 0 : -(int64_t)errno;
}

int64_t rt_builtin_change_folder(const char *path) { return path && chdir(path) == 0 ? 0 : path ? -(int64_t)errno : -EFAULT; }

/* ---------- Reading and writing texts: files, programs, connections ---------- */

/* What's there, at most "size" bytes. 0 at the end, -1 with errno. An encrypted connection has a read of its own. */
static ssize_t read_some(int64_t fd, char *buffer, size_t size) {
    if (tls_is_open(fd)) { errno = EIO; return tls_read(fd, buffer, size); }
    ssize_t count;
    do count = read(file_number(fd), buffer, size); while (count < 0 && errno == EINTR && !rt_stop_wanted());
    return count;
}

/* read_text(fd, most): waits until something is there. "" is the end. */
int64_t rt_builtin_read_text(Runtime *rt, int64_t fd, int64_t most) {
    fflush(stdout);
    if (most <= 0) { rt_error(rt, CALLER, "read_text: at least 1 byte, not %lld", (long long)most); return 0; }
    size_t size = most > 1 << 24 ? 1 << 24 : (size_t)most;
    char *buffer = rt_take_memory(size + 1);
    ssize_t count = read_some(fd, buffer, size);
    if (count < 0 && !rt_stop_wanted()) { int why = errno; free(buffer); rt_error(rt, CALLER, "read_text: %s", strerror(why)); return 0; }
    if (count < 0) count = 0;
    buffer[count] = '\0';
    char *smaller = realloc(buffer, (size_t)count + 1);
    return rt_hand_out_read(smaller ? smaller : buffer, (size_t)count);
}

/* read_line(fd): a line without its end; nil when there's no more. One byte at a time, because what's behind the line has to stay there for the
 * next one who reads. */
int64_t rt_builtin_read_line_from(Runtime *rt, int64_t fd) {
    fflush(stdout);
    Builder builder = { 0 };
    char one;
    for (;;) {
        ssize_t count = read_some(fd, &one, 1);
        if (count < 0 && !rt_stop_wanted()) { int why = errno; free(builder.text); rt_error(rt, CALLER, "read_line: %s", strerror(why)); return 0; }
        if (count <= 0) { if (builder.length == 0) { free(builder.text); return 0; } break; }
        build(&builder, &one, 1);
        if (one == '\n') { builder.length--; break; }
    }
    if (builder.length > 0 && builder.text[builder.length - 1] == '\r') builder.length--;
    builder.text[builder.length] = '\0';
    return rt_hand_out_read(builder.text, builder.length);
}

/* write_text(fd, text): all of it. The number of bytes, or an error code, also if nobody reads it anymore (-32). That would be a signal which ends
 * the whole program, so it's switched off for the moment. */
int64_t rt_builtin_write_text(Runtime *rt, int64_t fd, int64_t text) {
    if (!rt_is_text(text)) { rt_error(rt, CALLER, "write_text: the second value has to be a text (\"#{x}\" makes one of a number)"); return 0; }
    fflush(stdout);
    const char *data = (const char *)(uintptr_t)text;
    size_t length = rt_text_length(data), done = 0;
    if (tls_is_open(fd)) return tls_write(fd, data, length) ? (int64_t)length : -EIO;
    struct sigaction ignore = { .sa_handler = SIG_IGN }, before;
    sigaction(SIGPIPE, &ignore, &before);
    int why = 0;
    while (done < length && !why) {
        ssize_t count = write(file_number(fd), data + done, length - done);
        if (count >= 0) done += (size_t)count;
        else if (errno != EINTR || rt_stop_wanted()) why = errno;
    }
    sigaction(SIGPIPE, &before, NULL);
    return why ? -(int64_t)why : (int64_t)done;
}

/* copy_file(path, new_path): the bytes copied, or an error code. The new file gets the rights of the old one. */
int64_t rt_builtin_copy_file(const char *path, const char *new_path) {
    if (!path || !new_path) return -EFAULT;
    int from = open(path, O_RDONLY | O_CLOEXEC);
    if (from < 0) return -(int64_t)errno;
    struct stat old, new;
    int why = 0;
    if (fstat(from, &old) != 0) why = errno;
    else if (S_ISDIR(old.st_mode)) why = EISDIR;
    else if (stat(new_path, &new) == 0 && new.st_dev == old.st_dev && new.st_ino == old.st_ino) why = EEXIST;   /* onto itself: opening it would empty it */
    int to = why ? -1 : open(new_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, old.st_mode & 0777);
    if (!why && to < 0) why = errno;
    int64_t copied = 0;
    char *buffer = rt_take_memory(1 << 16);
    while (!why && !rt_stop_wanted()) {
        ssize_t count = read(from, buffer, 1 << 16);
        if (count == 0) break;
        if (count < 0) { if (errno != EINTR) why = errno; continue; }
        for (ssize_t done = 0; done < count && !why;) {
            ssize_t wrote = write(to, buffer + done, (size_t)(count - done));
            if (wrote >= 0) done += wrote; else if (errno != EINTR) why = errno;
        }
        copied += count;
    }
    free(buffer);
    close(from);
    if (to >= 0 && close(to) != 0 && !why) why = errno;   /* a full disk can show only now */
    return why ? -(int64_t)why : copied;
}

/* ---------- The keyboard and the window ---------- */

/* Is there something to read? Waits so many milliseconds, or forever for -1. Ctrl+C ends the waiting: poll never starts again by itself. */
static bool wait_for_key(int milliseconds) {
    struct pollfd keyboard = { .fd = 0, .events = POLLIN };
    int result;
    do result = poll(&keyboard, 1, milliseconds); while (result < 0 && errno == EINTR && !rt_stop_wanted() && milliseconds < 0);
    return result > 0;
}

/* The next byte, or -1. An int, because all 256 bytes are possible answers. */
static int next_byte(int milliseconds) {
    unsigned char byte;
    if (!wait_for_key(milliseconds)) return -1;
    return read(0, &byte, 1) == 1 ? byte : -1;
}

/* What a key sends when it isn't a letter: ESC [ A is the up key, ESC [ 1 ; 5 A is ctrl and up, ESC [ 3 ~ is delete. "start" is the byte behind
 * the ESC, [ or O. */
static void name_sequence(int start, char *name, size_t size) {
    static const struct { char last; const char *name; } LETTERS[] = {
        { 'A', "up" }, { 'B', "down" }, { 'C', "right" }, { 'D', "left" }, { 'H', "home" }, { 'F', "end" }, { 'P', "f1" }, { 'Q', "f2" }, { 'R', "f3" }, { 'S', "f4" },
    };
    static const struct { int number; const char *name; } NUMBERS[] = {
        { 1, "home" }, { 2, "insert" }, { 3, "delete" }, { 4, "end" }, { 5, "page_up" }, { 6, "page_down" }, { 7, "home" }, { 8, "end" }, { 11, "f1" }, { 12, "f2" }, { 13, "f3" },
        { 14, "f4" }, { 15, "f5" }, { 17, "f6" }, { 18, "f7" }, { 19, "f8" }, { 20, "f9" }, { 21, "f10" }, { 23, "f11" }, { 24, "f12" },
    };
    int numbers[2] = { 0, 0 }, count = 0, byte;
    while ((byte = next_byte(50)) >= 0 && (byte < 0x40 || byte > 0x7e || byte == '[')) {
        if (byte >= '0' && byte <= '9' && count < 2 && numbers[count] < 1000) numbers[count] = numbers[count] * 10 + (byte - '0');
        else if (byte == ';') count++;
    }
    const char *found = NULL;
    if (byte == 'Z' && start == '[') { snprintf(name, size, "shift+tab"); return; }
    for (size_t i = 0; i < sizeof(LETTERS) / sizeof(LETTERS[0]); i++) if (byte == LETTERS[i].last) found = LETTERS[i].name;
    for (size_t i = 0; byte == '~' && i < sizeof(NUMBERS) / sizeof(NUMBERS[0]); i++) if (numbers[0] == NUMBERS[i].number) found = NUMBERS[i].name;
    int with = numbers[1] > 1 ? numbers[1] - 1 : 0;   /* 1 shift, 2 alt, 4 ctrl, together */
    snprintf(name, size, "%s%s%s%s", found && with & 4 ? "ctrl+" : "", found && with & 2 ? "alt+" : "", found && with & 1 ? "shift+" : "", found ? found : "unknown");
}

/* The name of the key that begins with this byte. A letter is itself, with all the bytes it has in UTF-8. */
static void name_key(int byte, char *name, size_t size) {
    if (byte == '\r' || byte == '\n') snprintf(name, size, "enter");
    else if (byte == '\t') snprintf(name, size, "tab");
    else if (byte == 127 || byte == 8) snprintf(name, size, "backspace");
    else if (byte == 0) snprintf(name, size, "ctrl+space");
    else if (byte < 27) snprintf(name, size, "ctrl+%c", 'a' + byte - 1);
    else if (byte == 27) {
        int next = next_byte(50);            /* the escape key alone sends nothing behind it */
        if (next < 0) snprintf(name, size, "escape");
        else if (next == '[' || next == 'O') name_sequence(next, name, size);
        else { char other[12]; name_key(next, other, sizeof(other)); snprintf(name, size, "alt+%s", other); }
    } else if (byte < 32) snprintf(name, size, "unknown");
    else {
        size_t length = byte >= 0xf0 ? 4 : byte >= 0xe0 ? 3 : byte >= 0xc0 ? 2 : 1;
        name[0] = (char)byte;
        for (size_t i = 1; i < length; i++) { int more = next_byte(50); if (more < 0) { length = i; break; } name[i] = (char)more; }
        name[length] = '\0';
    }
}

/* Behind read_key. The terminal usually keeps a line until Enter, and shows what's typed. Both are off only while this waits: so whatever happens
 * to the program later, the terminal is as it was. Ctrl+C still stops the program. */
static int64_t key(int milliseconds) {
    fflush(stdout);
    struct termios before, raw;
    bool terminal = tcgetattr(0, &before) == 0;
    if (terminal) {
        raw = before;
        raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        raw.c_iflag &= ~(tcflag_t)(ICRNL | IXON);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        raw.c_cc[VSUSP] = _POSIX_VDISABLE;
        tcsetattr(0, TCSANOW, &raw);
    }
    char name[40] = "";
    int byte = next_byte(milliseconds);
    if (byte >= 0) name_key(byte, name, sizeof(name));
    if (terminal) tcsetattr(0, TCSANOW, &before);
    return *name ? rt_new_text(name) : 0;
}
/* read_key(): waits for a key. "a", "enter", "up", "ctrl+x". nil at the end of a file in a pipe */
int64_t rt_builtin_read_key(void) { return key(-1); }
/* read_key(milliseconds): nil if none was pressed in that time; 0 only looks */
int64_t rt_builtin_read_key_within(int64_t milliseconds) { return key(milliseconds < 0 ? 0 : milliseconds > INT_MAX ? INT_MAX : (int)milliseconds); }

/* read_secret("Password: "): a line, without showing it. */
int64_t rt_builtin_read_secret(Runtime *rt, int64_t question) {
    if (rt_is_text(question)) rt_builtin_write_string(rt, (const char *)(uintptr_t)question);
    fflush(stdout);
    struct termios before, hidden;
    bool terminal = tcgetattr(0, &before) == 0;
    if (terminal) {
        hidden = before;
        hidden.c_lflag &= ~(tcflag_t)ECHO;
        tcsetattr(0, TCSAFLUSH, &hidden);
    }
    int64_t line = rt_builtin_read_line();
    if (terminal) {
        tcsetattr(0, TCSANOW, &before);
        putchar('\n');                       /* the Enter wasn't shown either */
        fflush(stdout);
    }
    return line;
}

/* window_size(): a map with "width" and "height" in letters, or nil if there's no window. */
int64_t rt_builtin_window_size(Runtime *rt) {
    struct winsize size;
    for (int fd = 0; fd < 3; fd++) {
        if (ioctl(fd, TIOCGWINSZ, &size) != 0 || size.ws_col == 0) continue;
        int64_t map = rt_map_new();
        rt_map_put(rt, map, "width", size.ws_col);
        rt_map_put(rt, map, "height", size.ws_row);
        return map;
    }
    return 0;
}

/* ---------- Names and UDP ---------- */

/* The IPv4 address of a computer. A numeric one is only read; a name is looked up. */
static bool find_address(const char *host, struct in_addr *address) {
    if (inet_pton(AF_INET, host, address) == 1) return true;
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *found = NULL;
    if (getaddrinfo(host, NULL, &hints, &found) != 0) return false;
    *address = ((const struct sockaddr_in *)(const void *)found->ai_addr)->sin_addr;
    freeaddrinfo(found);
    return true;
}

/* host_address("freepi.dev") is "93.184.215.14" or what it is today; nil if nobody knows the name. */
int64_t rt_builtin_host_address(const char *host) {
    struct in_addr address;
    char text[INET_ADDRSTRLEN];
    fflush(stdout);
    return host && *host && find_address(host, &address) && inet_ntop(AF_INET, &address, text, sizeof(text)) ? rt_new_text(text) : 0;
}

static bool good_port(int64_t port, int64_t least) { return port >= least && port <= 65535; }

/* udp_open(address, port): a place that gets and sends UDP packets. "" is every address, and port 0 means that any free one will do. */
int64_t rt_builtin_udp_open(const char *host, int64_t port) {
    struct sockaddr_in here = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (!host || !good_port(port, 0) || (*host && !find_address(host, &here.sin_addr))) return -1;
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0), yes = 1;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));   /* so that 255.255.255.255 reaches everyone in this network */
    if (bind(fd, (const struct sockaddr *)&here, sizeof(here)) != 0) { close(fd); return -1; }
    return fd;
}

/* udp_send(fd, host, port, data): one packet. The bytes sent, or -1. That it was sent doesn't mean that it arrives. */
int64_t rt_builtin_udp_send(Runtime *rt, int64_t fd, const char *host, int64_t port, int64_t data) {
    if (!rt_is_text(data)) { rt_error(rt, CALLER, "udp_send: the data has to be a text or a binary"); return 0; }
    struct sockaddr_in there = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    if (!host || !good_port(port, 1) || !find_address(host, &there.sin_addr)) return -1;
    const char *bytes = (const char *)(uintptr_t)data;
    return sendto(file_number(fd), bytes, rt_text_length(bytes), 0, (const struct sockaddr *)&there, sizeof(there));
}

/* udp_receive(fd): waits for a packet. A map with "data", and "address" and "port" of who sent it: an answer goes back there. */
int64_t rt_builtin_udp_receive(Runtime *rt, int64_t fd) {
    fflush(stdout);
    struct sockaddr_in from = { 0 };
    socklen_t size = sizeof(from);
    char *buffer = rt_take_memory(65536), address[INET_ADDRSTRLEN] = "";   /* no packet is longer */
    ssize_t count;
    do count = recvfrom(file_number(fd), buffer, 65535, 0, (struct sockaddr *)&from, &size); while (count < 0 && errno == EINTR && !rt_stop_wanted());
    if (count < 0) {
        int why = errno;
        free(buffer);
        if (!rt_stop_wanted()) rt_error(rt, CALLER, "udp_receive: %s", strerror(why));
        return 0;
    }
    buffer[count] = '\0';
    char *smaller = realloc(buffer, (size_t)count + 1);
    inet_ntop(AF_INET, &from.sin_addr, address, sizeof(address));
    int64_t map = rt_map_new();
    rt_map_put(rt, map, "data", rt_hand_out_read(smaller ? smaller : buffer, (size_t)count));
    rt_map_put(rt, map, "address", rt_new_text(address));
    rt_map_put(rt, map, "port", ntohs(from.sin_port));
    return map;
}
