// pipe.h - Pipes: what one program writes, another one reads
//
// A pipe has two ends, which are both open files (see fs.h). It holds a limited
// number of bytes. Whoever writes waits while it is full, and whoever reads waits
// while it is empty.

#ifndef PIPE_H
#define PIPE_H

typedef struct pipe pipe_t;

#define PIPE_PIECE 512      // The most that one call can read or write

// Returns 0 if out of memory. A caller that can be killed must hold a mutex.
pipe_t *pipe_create(void);

// Both of these wait. So the caller may hold no locks, and data is in kernel memory.

// Returns the number of bytes, at least 1, or 0 if it is empty and nobody has the
// writing end open any more.
long pipe_read(pipe_t *pipe, void *data, unsigned long size);

// Write all of it in one piece, which doesn't get mixed with what others write.
// Returns 0, or ERR_PIPE if nobody has the reading end open any more.
int pipe_write(pipe_t *pipe, const void *data, unsigned long size);

// For the fd_ready system call: would reading, or writing PIPE_PIECE bytes, have to wait?
// Returns READY_...
int pipe_ready(pipe_t *pipe, int writing_end);

// Close one end, and free the pipe if the other one is closed already. Never
// waits, so the scheduler can call it for a process that was killed.
void pipe_close(pipe_t *pipe, int writing_end);

#endif // PIPE_H
