/* Encrypted connections. tls_connect and tls_accept give an ordinary connection number; tcp_send, tcp_recv, tcp_close
 * and close ask here whether it's one of these. */
#ifndef EDIT_WEB_H
#define EDIT_WEB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

bool    tls_is_open(int64_t fd);
bool    tls_write(int64_t fd, const char *data, size_t length);
ssize_t tls_read(int64_t fd, char *buffer, size_t size);      /* 0 at the end; -1 if something is wrong */
void    tls_end(int64_t fd, bool say_goodbye);                /* forgets it, and leaves closing the connection to the caller */

#endif
