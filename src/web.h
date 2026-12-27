/* Encrypted connections. tls_connect and tls_accept give an ordinary connection number; tcp_send, tcp_recv, tcp_close
 * and close ask here whether it's one of these.
 *
 * This file, web.h, is used by outside.c, runtime.c and web.c. */
#ifndef EDIT_WEB_H
#define EDIT_WEB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* int64_t fd     Linux's own number for a connection is an int. But this one is a word from the program, which can be anything, and it's
 *                compared as it is: cut down to an int first, 4294967299 would be connection 3
 * const char *   the data is a text or a binary of the program, and runtime.c has those as char *. "length", because a 0 can be in it
 * bool, ssize_t  tls_write sends all of it or fails, so yes or no is enough. tls_read gives what's there, and that can be less than
 *                "size" */
bool    tls_is_open(int64_t fd);
bool    tls_write(int64_t fd, const char *data, size_t length);
ssize_t tls_read(int64_t fd, char *buffer, size_t size);      /* 0 at the end; -1 if something is wrong */
void    tls_end(int64_t fd, bool say_goodbye);                /* forgets it, and leaves closing the connection to the caller */

#endif
