// socket.h - Sockets: connections of programs to other computers, or to other programs here
//
// These are for the system calls. None of them waits: if something can't be done yet, they return
// ERR_WAIT, and io_event (task.h) says when to try again. All addresses are as in syscall.h.

#ifndef SOCKET_H
#define SOCKET_H

#include "syscall.h"

typedef struct socket socket_t;

// Both return the number of a new open file, or an error
int socket_open(unsigned long kind);
int socket_accept(socket_t *socket);

int socket_bind(socket_t *socket, unsigned long address);
int socket_connect(socket_t *socket, unsigned long address);
int socket_listen(socket_t *socket, unsigned long backlog);

// user_buf is the current process's memory. address: 0 is for what the socket is connected to
long socket_send(socket_t *socket, unsigned long user_buf, unsigned long size,
                 unsigned long address);
long socket_receive(socket_t *socket, unsigned long user_buf, unsigned long size,
                    receive_info_t *info);

int socket_get_info(socket_t *socket, socket_info_t *info);
long socket_option(socket_t *socket, unsigned long option, long value);
int socket_ready(socket_t *socket);     // READY_...

// Nobody has it open any more. The scheduler can call this for a process that was killed, so it only
// makes a note. Whoever calls net_lock() next does the work, and that is at once.
void socket_close(socket_t *socket);

// For net_lock()
void socket_sweep(void);

#endif // SOCKET_H
