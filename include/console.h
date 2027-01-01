// console.h - The keyboard, as programs see it
//
// Only a process in the foreground can read it (see task.h).

#ifndef CONSOLE_H
#define CONSOLE_H

// For the read system call. Waits until the user has typed a line, with echo,
// and copies it to the process with a '\n' at the end. If it doesn't fit, the
// next call returns the rest, unless another process has read a line in the
// meantime. Returns the number of bytes, 0 if the user pressed
// Ctrl+D to end the input, or ERR_ADDRESS if buf isn't the process's own memory.
// If the process catches Ctrl+C, that gives an empty line: only a '\n'.
long console_read(unsigned long user_buf, unsigned long size);

// Is there something typed that the current process hasn't read? It may be only a part of a
// line, and then console_read() waits for the rest.
int console_ready(void);

#endif // CONSOLE_H
