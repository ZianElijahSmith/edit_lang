/* https: encrypted connections (TLS), and asking a web server for something.
 *
 * The encryption is OpenSSL's, which nearly every Linux system and Termux have. It's opened when a program first
 * needs it, so building edit takes no more than before, and a computer without it runs everything else.
 *
 * This file, web.c, is used by builtins.c, outside.c and runtime.c. What they use is declared in edit.h and web.h. */
#include "edit.h"
#include "web.h"

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>

#define CALLER __builtin_return_address(0)

/* ---------- OpenSSL ---------- */

/* The two structs of OpenSSL are only named here, and never described: edit gets their addresses and hands them back, and only OpenSSL
 * looks inside. That's enough for a pointer, and two names instead of void * let the compiler notice when they're mixed up. */
typedef struct SSL SSL;
typedef struct SSL_CTX SSL_CTX;

/* A pointer to each function that's used. The library is opened while edit runs, so the linker can't fill them in; open_library does.
 * Without OpenSSL's headers the compiler can't check these types either: they have to fit OpenSSL's manual, also where int64_t or size_t
 * would seem better (long, int size). void * stands for the pointers that are only passed on. A wrong one would put an argument where
 * OpenSSL doesn't look for it. */
static struct {
    bool ready;
    const void *(*TLS_method)(void);
    SSL_CTX *(*SSL_CTX_new)(const void *method);
    void (*SSL_CTX_free)(SSL_CTX *context);
    long (*SSL_CTX_ctrl)(SSL_CTX *context, int command, long number, void *pointer);
    int  (*SSL_CTX_set_default_verify_paths)(SSL_CTX *context);
    void (*SSL_CTX_set_verify)(SSL_CTX *context, int mode, int (*callback)(int worked, void *certificates));
    int  (*SSL_CTX_use_certificate_chain_file)(SSL_CTX *context, const char *path);
    int  (*SSL_CTX_use_PrivateKey_file)(SSL_CTX *context, const char *path, int type);
    int  (*SSL_CTX_check_private_key)(const SSL_CTX *context);
    SSL *(*SSL_new)(SSL_CTX *context);
    void (*SSL_free)(SSL *ssl);
    long (*SSL_ctrl)(SSL *ssl, int command, long number, void *pointer);
    int  (*SSL_set1_host)(SSL *ssl, const char *host);
    void *(*SSL_get0_param)(SSL *ssl);
    int  (*X509_VERIFY_PARAM_set1_ip_asc)(void *parameters, const char *address);
    int  (*SSL_set_fd)(SSL *ssl, int fd);
    int  (*SSL_connect)(SSL *ssl);
    int  (*SSL_accept)(SSL *ssl);
    int  (*SSL_read)(SSL *ssl, void *buffer, int size);
    int  (*SSL_write)(SSL *ssl, const void *data, int size);
    int  (*SSL_shutdown)(SSL *ssl);
    int  (*SSL_get_error)(const SSL *ssl, int result);
    long (*SSL_get_verify_result)(const SSL *ssl);
    const char *(*X509_verify_cert_error_string)(long code);
    unsigned long (*ERR_get_error)(void);
    void (*ERR_clear_error)(void);
    const char *(*ERR_reason_error_string)(unsigned long code);
} ssl;

/* Numbers from OpenSSL's own headers */
enum { WANT_READ = 2, WANT_WRITE = 3, ENDED = 6, VERIFY_PEER = 1, PEM = 1, SET_HOST_NAME = 55, SET_LOWEST_VERSION = 123, TLS_1_2 = 0x0303 };

/* Opens OpenSSL the first time it's needed, and looks up each function that's used here by its name. */
static bool open_library(char *why, size_t size) {
    if (ssl.ready) return true;
    static const char *const NAMES[] = { "libssl.so.3", "libssl.so.1.1", "libssl.so", "/data/data/com.termux/files/usr/lib/libssl.so" };
    void *library = NULL;
    for (size_t i = 0; !library && i < sizeof(NAMES) / sizeof(NAMES[0]); i++) library = dlopen(NAMES[i], RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        snprintf(why, size, "https needs OpenSSL, and libssl isn't on this computer (Debian: apt install libssl3, Termux: pkg install openssl)");
        return false;
    }
    /* "place" is where the pointer in "ssl" is. They all have different types, and void * takes the address of any of them. */
    struct { const char *name; void *place; } functions[] = {
#define FIND(name) { #name, &ssl.name }
        FIND(TLS_method), FIND(SSL_CTX_new), FIND(SSL_CTX_free), FIND(SSL_CTX_ctrl), FIND(SSL_CTX_set_default_verify_paths), FIND(SSL_CTX_set_verify),
        FIND(SSL_CTX_use_certificate_chain_file), FIND(SSL_CTX_use_PrivateKey_file), FIND(SSL_CTX_check_private_key), FIND(SSL_new), FIND(SSL_free),
        FIND(SSL_ctrl), FIND(SSL_set1_host), FIND(SSL_get0_param), FIND(X509_VERIFY_PARAM_set1_ip_asc), FIND(SSL_set_fd), FIND(SSL_connect),
        FIND(SSL_accept), FIND(SSL_read), FIND(SSL_write), FIND(SSL_shutdown), FIND(SSL_get_error), FIND(SSL_get_verify_result),
        FIND(X509_verify_cert_error_string), FIND(ERR_get_error), FIND(ERR_clear_error), FIND(ERR_reason_error_string),
#undef FIND
    };
    for (size_t i = 0; i < sizeof(functions) / sizeof(functions[0]); i++) {
        void *found = dlsym(library, functions[i].name);
        if (!found) {
            snprintf(why, size, "https needs OpenSSL 1.1 or newer: the libssl on this computer has no %s", functions[i].name);
            dlclose(library);
            return false;
        }
        memcpy(functions[i].place, &found, sizeof(found));   /* standard C has no cast from void * to a function; the bytes are the same */
    }
    ssl.ready = true;
    return true;
}

/* An encrypted connection. The program only holds its number, fd, so what belongs to it is kept in this list, with g_link_count items. */
typedef struct { int fd; SSL *ssl; SSL_CTX *context; } Link;
static Link  *g_links;
static size_t g_link_count;

/* What belongs to an encrypted connection, or NULL for an ordinary one. */
static Link *find_link(int64_t fd) {
    for (size_t i = 0; i < g_link_count; i++) if (g_links[i].fd == fd) return &g_links[i];
    return NULL;
}

/* Is this connection an encrypted one? tcp_send and the others ask this each time, so the usual answer, no, is quick. */
bool tls_is_open(int64_t fd) { return g_link_count > 0 && find_link(fd) != NULL; }

/* A connection the other side has closed gives a signal when something is written to it, which would end the program */
typedef struct { struct sigaction before; } Quiet;
/* Writing to a connection that the other side closed normally ends the whole program (SIGPIPE). While OpenSSL writes, that's switched off, so
 * that it becomes an error that can be handled. */
static void quiet_start(Quiet *quiet) {
    struct sigaction ignore = { .sa_handler = SIG_IGN };
    sigaction(SIGPIPE, &ignore, &quiet->before);
}
static void quiet_end(const Quiet *quiet) { sigaction(SIGPIPE, &quiet->before, NULL); }

/* Calls again as long as OpenSSL only wants to wait. More than 0 if it worked. "step" is the function to call: SSL_connect for a client,
 * SSL_accept for a server. */
static int keep_trying(SSL *link, int (*step)(SSL *ssl)) {
    for (;;) {
        ssl.ERR_clear_error();
        errno = 0;
        int result = step(link);
        if (result > 0) return result;
        int reason = ssl.SSL_get_error(link, result);
        if ((reason != WANT_READ && reason != WANT_WRITE) || rt_stop_wanted()) return result;
    }
}

/* Sends everything, encrypted. SSL_write takes its length as an int, at most 2 GB, and "length" is a size_t. So it goes in parts of 1 MB
 * (1 << 20), and the cast to int can't cut anything off. */
bool tls_write(int64_t fd, const char *data, size_t length) {
    const Link *link = find_link(fd);
    Quiet quiet;
    quiet_start(&quiet);
    size_t sent = 0;
    while (link && sent < length) {
        size_t part = length - sent < 1 << 20 ? length - sent : 1 << 20;
        ssl.ERR_clear_error();
        int count = ssl.SSL_write(link->ssl, data + sent, (int)part);
        if (count > 0) { sent += (size_t)count; continue; }
        int reason = ssl.SSL_get_error(link->ssl, count);
        if ((reason != WANT_READ && reason != WANT_WRITE) || rt_stop_wanted()) break;
    }
    quiet_end(&quiet);
    return sent == length;
}

/* Reads what has arrived, decrypted. 0 at the end, -1 if something went wrong. */
ssize_t tls_read(int64_t fd, char *buffer, size_t size) {
    const Link *link = find_link(fd);
    if (!link) return -1;
    Quiet quiet;
    quiet_start(&quiet);
    ssize_t result = -1;
    for (;;) {
        ssl.ERR_clear_error();
        int count = ssl.SSL_read(link->ssl, buffer, (int)(size < 1 << 20 ? size : 1 << 20));
        if (count > 0) { result = count; break; }
        int reason = ssl.SSL_get_error(link->ssl, count);
        if (reason == ENDED) { result = 0; break; }
        if ((reason != WANT_READ && reason != WANT_WRITE) || rt_stop_wanted()) break;
    }
    quiet_end(&quiet);
    return result;
}

/* Ends the encryption, before the connection itself is closed. "say_goodbye" tells the other side that this is really the end, and nobody cut
 * the line. */
void tls_end(int64_t fd, bool say_goodbye) {
    Link *link = g_link_count ? find_link(fd) : NULL;
    if (!link) return;
    Quiet quiet;
    quiet_start(&quiet);
    ssl.ERR_clear_error();
    if (say_goodbye) ssl.SSL_shutdown(link->ssl);
    ssl.SSL_free(link->ssl);
    ssl.SSL_CTX_free(link->context);
    quiet_end(&quiet);
    *link = g_links[--g_link_count];
}

/* Why the last thing failed, in the words of OpenSSL. */
static const char *openssl_reason(void) {
    unsigned long code = ssl.ERR_get_error();
    const char *reason = code ? ssl.ERR_reason_error_string(code) : NULL;
    return reason ? reason : errno ? strerror(errno) : "the other side closed the connection";
}

/* Encrypts an open connection. For a client "host" is the name the certificate has to be for; for a server it's NULL.
 *
 *   int fd               here it's surely a connection of Linux, no longer any word of the program: so it's an int, like in SSL_set_fd
 *   certificate, key     paths of files, for a server; NULL for a client
 *   bool *their_fault    a second answer: did it fail because of the other side? Then a server goes on with the next client. NULL if the
 *                        caller doesn't ask
 *   char *why, size      the caller's room for a message */
static bool encrypt(int fd, const char *host, const char *certificate, const char *key, bool *their_fault, char *why, size_t size) {
    if (their_fault) *their_fault = false;
    if (!open_library(why, size)) return false;
    ssl.ERR_clear_error();
    SSL_CTX *context = ssl.SSL_CTX_new(ssl.TLS_method());
    if (!context) { snprintf(why, size, "OpenSSL can't start: %s", openssl_reason()); return false; }
    ssl.SSL_CTX_ctrl(context, SET_LOWEST_VERSION, TLS_1_2, NULL);
    bool ok = true;
    if (host) {
        ssl.SSL_CTX_set_default_verify_paths(context);
        ssl.SSL_CTX_set_verify(context, VERIFY_PEER, NULL);
    } else {
        errno = 0;
        if (access(certificate, R_OK) != 0) { snprintf(why, size, "can't read the certificate %.100s: %s", certificate, strerror(errno)); ok = false; }
        else if (access(key, R_OK) != 0) { snprintf(why, size, "can't read the key %.100s: %s", key, strerror(errno)); ok = false; }
        else if (ssl.SSL_CTX_use_certificate_chain_file(context, certificate) != 1) { snprintf(why, size, "%.100s isn't a certificate (a .pem file): %s", certificate, openssl_reason()); ok = false; }
        else if (ssl.SSL_CTX_use_PrivateKey_file(context, key, PEM) != 1 || ssl.SSL_CTX_check_private_key(context) != 1) {
            snprintf(why, size, "%.100s isn't the key of this certificate: %s", key, openssl_reason());
            ok = false;
        }
    }
    SSL *link = ok ? ssl.SSL_new(context) : NULL;
    if (ok && !link) { snprintf(why, size, "OpenSSL can't start: %s", openssl_reason()); ok = false; }
    if (ok && host) {
        struct in_addr address;
        if (inet_pton(AF_INET, host, &address) == 1) ok = ssl.X509_VERIFY_PARAM_set1_ip_asc(ssl.SSL_get0_param(link), host) == 1;
        else {
            char *name = copy_string(host);
            ok = ssl.SSL_ctrl(link, SET_HOST_NAME, 0, name) == 1 && ssl.SSL_set1_host(link, host) == 1;
            free(name);
        }
        if (!ok) snprintf(why, size, "%.100s isn't a name a certificate can be for", host);
    }
    if (ok) {
        ssl.SSL_set_fd(link, fd);
        Quiet quiet;
        quiet_start(&quiet);
        ok = keep_trying(link, host ? ssl.SSL_connect : ssl.SSL_accept) > 0;
        quiet_end(&quiet);
        if (!ok) {
            if (their_fault) *their_fault = true;
            long wrong = host ? ssl.SSL_get_verify_result(link) : 0;
            if (wrong) snprintf(why, size, "the certificate of %.100s isn't good: %s", host, ssl.X509_verify_cert_error_string(wrong));
            else snprintf(why, size, "%.100s doesn't speak https there: %s", host ? host : "the other side", openssl_reason());
        }
    }
    if (ok) {
        tls_end(fd, false);   /* an older one with this number, that was closed in another way */
        g_links = realloc(g_links, (g_link_count + 1) * sizeof(Link));
        if (!g_links) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        g_links[g_link_count++] = (Link){ .fd = fd, .ssl = link, .context = context };
        return true;
    }
    if (link) ssl.SSL_free(link);
    ssl.SSL_CTX_free(context);
    return false;
}

/* Connects, and encrypts the connection if it should be "secure". */
static int64_t open_connection(const char *host, int64_t port, bool secure, char *why, size_t size) {
    if (secure && !open_library(why, size)) return -1;
    int64_t fd = rt_builtin_tcp_connect(host, port);
    if (fd < 0) { snprintf(why, size, "can't connect to %.100s, port %lld", host, (long long)port); return -1; }
    if (secure && !encrypt((int)fd, host, NULL, NULL, NULL, why, size)) { close((int)fd); return -1; }
    return fd;
}

/* tls_connect(host, port). */
int64_t rt_builtin_tls_connect(Runtime *rt, const char *host, int64_t port) {
    char why[400];
    if (!host || port < 1 || port > 65535) snprintf(why, sizeof(why), "it takes a name and a port, like tls_connect(\"example.com\", 443)");
    else {
        int64_t fd = open_connection(host, port, true, why, sizeof(why));
        if (fd >= 0) return fd;
    }
    rt_error(rt, CALLER, "tls_connect: %s", why);
    return -1;
}

/* The next client of a server from tcp_listen. -1 if that one doesn't get as far as an encrypted connection: a server goes on with the next. */
int64_t rt_builtin_tls_accept(Runtime *rt, int64_t server, const char *certificate, const char *key) {
    char why[400] = "it takes the server, and the paths of its certificate and key (.pem files)";
    bool their_fault = false;
    if (certificate && key) {
        if (!open_library(why, sizeof(why))) { rt_error(rt, CALLER, "tls_accept: %s", why); return -1; }
        int64_t fd = rt_builtin_tcp_accept(server);
        if (fd < 0) return -1;
        if (encrypt((int)fd, NULL, certificate, key, &their_fault, why, sizeof(why))) return fd;
        close((int)fd);
        if (their_fault) return -1;
    }
    rt_error(rt, CALLER, "tls_accept: %s", why);
    return -1;
}

/* ---------- http ---------- */

/* The parts of a web address. A computer's name has at most 253 letters (a rule of the DNS), so it fits in the struct. A path can have
 * any length: it gets its own memory, and who has the Address frees it. */
typedef struct { bool secure; char host[256]; int port; char *path; } Address;

/* Reads "https://example.com:8443/a/b?c=d". What a web server never gets to see (#part) is left out. */
static bool read_address(const char *url, Address *address, char *why, size_t size) {
    *address = (Address){ 0 };
    for (const char *c = url; *c; c++) {
        if ((unsigned char)*c <= 32 || *c == 127) { snprintf(why, size, "there's a space or a line end in the address (a space is written as %%20)"); return false; }
    }
    if (strncasecmp(url, "https://", 8) == 0) { address->secure = true; url += 8; }
    else if (strncasecmp(url, "http://", 7) == 0) url += 7;
    else { snprintf(why, size, "\"%.100s\" isn't a web address: it starts with https:// or http://", url); return false; }
    size_t length = strcspn(url, "/?#");
    const char *colon = memchr(url, ':', length);
    size_t name = colon ? (size_t)(colon - url) : length;
    if (memchr(url, '@', length)) { snprintf(why, size, "an address with a name and password in it (the @) isn't supported"); return false; }
    if (name == 0 || name >= sizeof(address->host) || url[0] == '[') { snprintf(why, size, "there's no computer's name in the address"); return false; }
    memcpy(address->host, url, name);
    address->port = address->secure ? 443 : 80;
    if (colon) {
        size_t digits = strspn(colon + 1, "0123456789");
        long port = digits > 0 && digits < 6 && colon + 1 + digits == url + length ? strtol(colon + 1, NULL, 10) : 0;
        if (port < 1 || port > 65535) { snprintf(why, size, "what comes after the : in the address isn't a port (1 to 65535)"); return false; }
        address->port = (int)port;
    }
    size_t rest = strcspn(url + length, "#");
    address->path = malloc(rest + 2);
    if (!address->path) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    size_t slash = url[length] == '/' ? 0 : 1;   /* a path always starts with one */
    address->path[0] = '/';
    memcpy(address->path + slash, url + length, rest);
    address->path[slash + rest] = '\0';
    return true;
}

/* char * and not uint8_t *, although an answer can be a picture: most of it is lines of text, for strchr and strncmp, and there's always
 * a 0 behind the last byte. The length counts, not that 0. */
typedef struct { char *bytes; size_t length, capacity; } Bytes;

/* Adds bytes to a buffer that grows by itself. */
static void add_bytes(Bytes *to, const char *bytes, size_t length) {
    if (to->length + length + 1 > to->capacity) {
        to->capacity = (to->length + length + 1) * 2;
        to->bytes = realloc(to->bytes, to->capacity);
        if (!to->bytes) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    }
    if (length) memcpy(to->bytes + to->length, bytes, length);
    to->length += length;
    to->bytes[to->length] = '\0';
}
static void add_format(Bytes *to, const char *format, ...) __attribute__((format(printf, 2, 3)));
/* The same, written like printf. */
static void add_format(Bytes *to, const char *format, ...) {
    char *made = NULL;
    va_list arguments;
    va_start(arguments, format);
    int length = vasprintf(&made, format, arguments);
    va_end(arguments);
    if (length < 0) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    add_bytes(to, made, (size_t)length);
    free(made);
}

/* What has arrived from the server, and how much of it has been used. "at" is a number and not an address, because held.bytes moves when
 * it grows, and an address into the old memory would be wrong then. */
typedef struct { int64_t fd; Bytes held; size_t at; bool ended, broken; } Reader;

/* Gets some more of the answer. False at its end. */
static bool read_more(Reader *reader) {
    char part[16384];
    if (reader->ended || rt_stop_wanted()) return false;
    ssize_t count;
    if (tls_is_open(reader->fd)) count = tls_read(reader->fd, part, sizeof(part));
    else do { count = recv((int)reader->fd, part, sizeof(part), 0); } while (count < 0 && errno == EINTR && !rt_stop_wanted());
    if (count <= 0) { reader->ended = true; reader->broken = count < 0; return false; }
    if (reader->at > 1 << 20) {   /* what's been used already goes */
        memmove(reader->held.bytes, reader->held.bytes + reader->at, reader->held.length - reader->at);
        reader->held.length -= reader->at;
        reader->at = 0;
    }
    add_bytes(&reader->held, part, (size_t)count);
    return true;
}

/* The next line without its end, in "line" (which is reused). False if there's none, or it goes on for ever. */
static bool read_line(Reader *reader, Bytes *line) {
    size_t looked = 0;
    for (;;) {
        size_t left = reader->held.length - reader->at;
        const char *start = left ? reader->held.bytes + reader->at : NULL, *end = left > looked ? memchr(start + looked, '\n', left - looked) : NULL;
        if (end) {
            size_t length = (size_t)(end - start);
            reader->at += length + 1;
            if (length > 0 && start[length - 1] == '\r') length--;
            line->length = 0;
            add_bytes(line, start, length);
            return true;
        }
        looked = left;
        if (left > 256 * 1024 || !read_more(reader)) return false;
    }
}

/* Reads this many bytes of the answer: first what's already here, then from the connection. "length" is what the server says, up to 64
 * bits from strtoull. No memory is taken for it beforehand; only what really arrives is stored. */
static bool read_exactly(Reader *reader, uint64_t length, Bytes *body) {
    while (length > 0) {
        size_t left = reader->held.length - reader->at, part = left < length ? left : (size_t)length;
        if (part > 0) add_bytes(body, reader->held.bytes + reader->at, part);
        reader->at += part;
        length -= part;
        if (length > 0 && !read_more(reader)) return false;
    }
    return true;
}

/* What came back. The headers are a map with their names in small letters: a map of edit, and so a word, because the program gets it in
 * the end. */
typedef struct { int status; int64_t headers; Bytes body; } Answer;

/* One header of the answer, like "content-type", or NULL. */
static const char *header(Runtime *rt, const Answer *answer, const char *name) {
    int64_t value = rt_builtin_map_get(rt, answer->headers, rt_intern_string(rt, name));
    return value ? (const char *)(uintptr_t)value : NULL;
}

/* Takes the line "Name: value" apart and keeps it. Names in small letters, because servers write them in every way. */
static void keep_header(Runtime *rt, Answer *answer, const Bytes *line) {
    const char *colon = memchr(line->bytes, ':', line->length);
    if (!colon) return;
    char *name = copy_string_part(line->bytes, (size_t)(colon - line->bytes));
    const char *value = colon + 1 + strspn(colon + 1, " \t");
    size_t length = strlen(value);
    while (length > 0 && isspace((unsigned char)value[length - 1])) length--;
    for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
    int64_t key = rt_hand_out(name, HANDED_TEXT, 0), before = rt_builtin_map_get(rt, answer->headers, key);
    Bytes all = { 0 };
    if (before) add_format(&all, "%s%s", (const char *)(uintptr_t)before, strcmp(name, "set-cookie") == 0 ? "\n" : ", ");   /* the same one again */
    add_bytes(&all, value, length);
    rt_builtin_map_set(rt, answer->headers, key, rt_hand_out(all.bytes, HANDED_TEXT, 0));
    if (before) rt_builtin_free(rt, before);
    rt_builtin_free(rt, key);
}

/* Reads the answer of a server: its number (200 is "fine", 404 "not found"), its headers, and then the body, whose length can be told in three
 * ways. */
static bool read_answer(Runtime *rt, Reader *reader, const char *method, Answer *answer, char *why, size_t size) {
    Bytes line = { 0 };
    bool ok = false;
    do {   /* 100 to 199: "go on", the real answer comes after it */
        const char *number;
        if (!read_line(reader, &line)) { snprintf(why, size, "the server closed the connection without an answer"); goto done; }
        number = strchr(line.bytes, ' ');
        if (strncmp(line.bytes, "HTTP/1.", 7) != 0 || !number) { snprintf(why, size, "what came back isn't http"); goto done; }
        long status = strtol(number + 1, NULL, 10);   /* a long, because a server can send anything, and this one always ends in a number */
        if (status < 100 || status > 999) { snprintf(why, size, "what came back isn't http: its number has to be 100 to 999"); goto done; }
        answer->status = (int)status;
        if (answer->headers) rt_builtin_free_all(rt, answer->headers);
        answer->headers = rt_map_new();
        for (;;) {
            if (!read_line(reader, &line)) { snprintf(why, size, "the answer stopped halfway"); goto done; }
            if (line.length == 0) break;
            keep_header(rt, answer, &line);
        }
    } while (answer->status >= 100 && answer->status < 200 && answer->status != 101);

    add_bytes(&answer->body, "", 0);
    if (strcasecmp(method, "HEAD") == 0 || answer->status == 204 || answer->status == 304) { ok = true; goto done; }
    const char *how = header(rt, answer, "transfer-encoding"), *length = header(rt, answer, "content-length");
    if (how && strcasestr(how, "chunked")) {   /* in pieces, each with its size (hexadecimal) in front */
        for (;;) {
            if (!read_line(reader, &line) || !isxdigit((unsigned char)line.bytes[0])) break;
            uint64_t piece = strtoull(line.bytes, NULL, 16);
            if (piece == 0) {
                while (read_line(reader, &line) && line.length > 0) { }
                ok = true;
                break;
            }
            if (!read_exactly(reader, piece, &answer->body) || !read_line(reader, &line) || line.length != 0) break;
        }
    } else if (length) ok = isdigit((unsigned char)length[0]) && read_exactly(reader, strtoull(length, NULL, 10), &answer->body);
    else {
        do {
            if (reader->held.length > reader->at) add_bytes(&answer->body, reader->held.bytes + reader->at, reader->held.length - reader->at);
            reader->at = reader->held.length;
        } while (read_more(reader));
        ok = !reader->broken;
    }
    if (!ok) snprintf(why, size, rt_stop_wanted() ? "stopped" : "the answer stopped halfway");
done:
    free(line.bytes);
    return ok;
}

typedef struct { Bytes *request; bool agent, accept, type, bad; } Headers;

/* Adds one of the caller's headers to the request. */
static void add_header(void *context, int64_t name, int64_t value) {
    Headers *to = context;
    char number[24];
    const char *key = rt_is_text(name) ? (const char *)(uintptr_t)name : "", *shown = number;
    if (rt_is_text(value)) shown = (const char *)(uintptr_t)value;
    else snprintf(number, sizeof(number), "%lld", (long long)value);
    if (!*key || strpbrk(key, "\r\n: ") || strpbrk(shown, "\r\n")) { to->bad = true; return; }
    /* edit writes these itself: they have to agree with what it sends */
    if (strcasecmp(key, "Content-Length") == 0 || strcasecmp(key, "Connection") == 0 || strcasecmp(key, "Host") == 0 || strcasecmp(key, "Transfer-Encoding") == 0) return;
    if (strcasecmp(key, "User-Agent") == 0) to->agent = true;
    if (strcasecmp(key, "Accept") == 0) to->accept = true;
    add_format(to->request, "%s: %s\r\n", key, shown);
}

/* Sends one request and reads its answer. */
static bool ask(Runtime *rt, const char *method, const Address *address, int64_t headers, const char *body, size_t body_length, Answer *answer, char *why, size_t size) {
    Bytes request = { 0 };
    bool usual_port = address->port == (address->secure ? 443 : 80);
    add_format(&request, "%s %s HTTP/1.1\r\nHost: %s", method, address->path, address->host);
    if (!usual_port) add_format(&request, ":%d", address->port);
    add_format(&request, "\r\nConnection: close\r\n");
    Headers given = { .request = &request };
    if (headers) rt_visit_collection(headers, add_header, &given);
    if (given.bad) { snprintf(why, size, "a header has a name and a value that are one line each, like %%{\"Accept\" => \"text/html\"}"); free(request.bytes); return false; }
    if (!given.agent) add_format(&request, "User-Agent: edit_lang/%s\r\n", EDIT_VERSION);
    if (!given.accept) add_format(&request, "Accept: */*\r\n");
    if (body || strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0) add_format(&request, "Content-Length: %zu\r\n", body_length);
    add_bytes(&request, "\r\n", 2);
    if (body) add_bytes(&request, body, body_length);

    int64_t fd = open_connection(address->host, address->port, address->secure, why, size);
    bool ok = fd >= 0;
    if (ok) {
        size_t sent = 0;
        bool secure = tls_is_open(fd);
        if (secure) sent = tls_write(fd, request.bytes, request.length) ? request.length : 0;
        while (!secure && sent < request.length) {
            ssize_t count = send((int)fd, request.bytes + sent, request.length - sent, MSG_NOSIGNAL);
            if (count < 0 && errno == EINTR && !rt_stop_wanted()) continue;
            if (count < 0) break;
            sent += (size_t)count;
        }
        /* a server can answer "no" and close before it has read everything: then its answer still counts */
        Reader reader = { .fd = fd };
        ok = read_answer(rt, &reader, method, answer, why, size);
        if (!ok && sent < request.length) snprintf(why, size, "the server closed the connection before it had everything");
        free(reader.held.bytes);
        tls_end(fd, true);
        close((int)fd);
    }
    free(request.bytes);
    if (!ok) {
        if (answer->headers) rt_builtin_free_all(rt, answer->headers);
        free(answer->body.bytes);
        *answer = (Answer){ 0 };
    }
    return ok;
}

/* %{"status" => 200, "headers" => %{...}, "body" => "..."} */
static int64_t answer_map(Runtime *rt, Answer *answer) {
    int64_t map = rt_map_new();
    rt_builtin_map_set(rt, map, rt_intern_string(rt, "status"), answer->status);
    rt_builtin_map_set(rt, map, rt_intern_string(rt, "headers"), answer->headers);
    rt_builtin_map_set(rt, map, rt_intern_string(rt, "body"), rt_hand_out_read(answer->body.bytes, answer->body.length));
    return map;
}

/* Where a 301 or 302 sends us: "https://...", "//host/...", "/path" or "path" */
static char *next_address(const Address *from, const char *location) {
    char *made = NULL;
    const char *scheme = from->secure ? "https" : "http";
    char port[16] = "";
    if (from->port != (from->secure ? 443 : 80)) snprintf(port, sizeof(port), ":%d", from->port);
    int length;
    if (strncasecmp(location, "http://", 7) == 0 || strncasecmp(location, "https://", 8) == 0) length = asprintf(&made, "%s", location);
    else if (strncmp(location, "//", 2) == 0) length = asprintf(&made, "%s:%s", scheme, location);
    else if (location[0] == '/') length = asprintf(&made, "%s://%s%s%s", scheme, from->host, port, location);
    else {
        size_t folder = strcspn(from->path, "?");
        while (folder > 0 && from->path[folder - 1] != '/') folder--;
        length = asprintf(&made, "%s://%s%s%.*s%s", scheme, from->host, port, (int)folder, from->path, location);
    }
    if (length < 0) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    return made;
}

#define MOST_STEPS 10

/* http_get(url): the page as a text. It follows if the server says that the page moved, but never from https to http, because that would drop
 * the encryption. */
int64_t rt_builtin_http_get(Runtime *rt, const char *url) {
    char why[400] = "it takes a web address, like \"https://example.com\"";
    char *current = url ? copy_string(url) : NULL;
    bool was_secure = false;
    for (int step = 0; current; step++) {
        Address address;
        Answer answer = { 0 };
        bool ok = read_address(current, &address, why, sizeof(why));
        free(current);
        current = NULL;
        if (!ok) break;
        if (was_secure && !address.secure) { snprintf(why, sizeof(why), "the server sends us on from https to an address without encryption, http://%.200s", address.host); free(address.path); break; }
        was_secure = address.secure;
        ok = ask(rt, "GET", &address, 0, NULL, 0, &answer, why, sizeof(why));
        if (ok) {
            int status = answer.status;
            const char *location = status == 301 || status == 302 || status == 303 || status == 307 || status == 308 ? header(rt, &answer, "location") : NULL;
            if (!location) { free(address.path); return answer_map(rt, &answer); }
            if (step >= MOST_STEPS) snprintf(why, sizeof(why), "the server keeps sending us on to another address");
            else current = next_address(&address, location);
            rt_builtin_free_all(rt, answer.headers);
            free(answer.body.bytes);
        }
        free(address.path);
    }
    rt_error(rt, CALLER, "http_get: %s", why);
    return 0;
}

/* http_request(method, url, headers, body): gives a map with everything, and doesn't follow. The last two are int64_t, because both can
 * be nil, which is 0, and what else they are has to be checked first (rt_kind_of, rt_is_text). */
int64_t rt_builtin_http_request(Runtime *rt, const char *method, const char *url, int64_t headers, int64_t body) {
    char why[400];
    Address address = { 0 };
    Answer answer = { 0 };
    bool ok = false;
    size_t letters = method && rt_is_text((int64_t)(uintptr_t)method) ? strspn(method, "ABCDEFGHIJKLMNOPQRSTUVWXYZ") : 0;
    if (letters == 0 || method[letters]) snprintf(why, sizeof(why), "the first argument is what to do: \"GET\", \"POST\", \"PUT\", \"DELETE\", ...");
    else if (headers && rt_kind_of(headers) != HANDED_MAP) snprintf(why, sizeof(why), "the headers are a map, like %%{\"Accept\" => \"text/html\"}, or nil");
    else if (body && !rt_is_text(body)) snprintf(why, sizeof(why), "the last argument is the text or binary to send, or nil (value_to_json(x) makes a text of a list or map)");
    else if (!url) snprintf(why, sizeof(why), "the second argument is a web address, like \"https://example.com\"");
    else if (read_address(url, &address, why, sizeof(why))) {
        const char *data = body ? (const char *)(uintptr_t)body : NULL;
        ok = ask(rt, method, &address, headers, data, data ? rt_text_length(data) : 0, &answer, why, sizeof(why));
    }
    free(address.path);
    if (ok) return answer_map(rt, &answer);
    rt_error(rt, CALLER, "http_request: %s", why);
    return 0;
}
