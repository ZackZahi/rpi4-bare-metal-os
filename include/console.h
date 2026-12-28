// console.h - The keyboard, as programs see it
//
// Only the foreground process can read it (see task.h), so there is no lock.

#ifndef CONSOLE_H
#define CONSOLE_H

// Forget what the previous process hasn't read. Call before starting a new one.
void console_reset(void);

// For the read system call. Waits until the user has typed a line, with echo,
// and copies it to the process with a '\n' at the end. If it doesn't fit, the
// next call returns the rest. Returns the number of bytes, 0 if the user pressed
// Ctrl+D to end the input, or -1 if buf isn't the process's own memory.
long console_read(unsigned long user_buf, unsigned long size);

#endif // CONSOLE_H
