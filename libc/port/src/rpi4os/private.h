// private.h - What syscall.c, socket.c, terminal.c and signal.c share

#include <features.h>
#include "rpi4os_impl.h"

#define PROCESS_TOP 0x10000000000UL	// PROCESS_END in the kernel's vm.h: where the stack ends

#define os(n, a, b, c) rpi4os_call(n, (long)(a), (long)(b), (long)(c), 0)

#define __RPI4OS_FDS 64			// How many files a program can have open

// ---- syscall.c ----

hidden long __rpi4os_kind(int fd);			// KIND_..., or -EBADF
hidden int __rpi4os_nonblock(int fd);
hidden void __rpi4os_set_flags(int fd, int nonblock, int close_on_exec);
// Of what the kernel gave us (or its error), make a file number for the program (or an errno)
hidden long __rpi4os_new_fd(long fd, int nonblock, int close_on_exec);

// ---- socket.c ----

// All calls that only sockets have, with Linux's numbers
hidden long __rpi4os_socket_call(long n, long a, long b, long c, long d, long e, long f);
hidden long __rpi4os_socket_read(int fd, void *buf, unsigned long size);
hidden long __rpi4os_socket_write(int fd, const void *buf, unsigned long size);
hidden void __rpi4os_socket_copied(int from, int to);

// ---- signal.c ----

struct k_sigaction;

hidden void __rpi4os_send_signal(int signal);		// To this program

// Look if the user has pressed Ctrl+C. If so, call the handler. Returns 1 if a handler was
// called and the system call that is busy should fail with EINTR.
hidden int __rpi4os_interrupted(void);

// While above 0, the library is busy with something that on_ctrl_c (signal.c) could disturb
extern hidden volatile int __rpi4os_busy;

// Does this program do something else with Ctrl+C than ending?
hidden int __rpi4os_catches(void);
hidden void __rpi4os_update_catch(void);		// Tell the kernel

hidden unsigned long __rpi4os_mask(void);		// Blocked signals, 1 bit for each
hidden unsigned long __rpi4os_set_mask(unsigned long mask);	// Returns the old one

hidden long __rpi4os_sigaction(int signal, const struct k_sigaction *new, struct k_sigaction *old);
hidden long __rpi4os_sigprocmask(int how, const unsigned long *new, unsigned long *old);
hidden long __rpi4os_sigpending(unsigned long *set);

// ---- terminal.c ----

hidden long __rpi4os_terminal_read(int fd, char *buf, unsigned long size, int nonblock);
hidden int __rpi4os_terminal_ready(void);		// Is there something to read in here?
hidden int __rpi4os_raw_keys(void);			// Ctrl+C is a normal key (no ISIG)

// Take all keys that were typed so far. Returns 1 if one was Ctrl+C. That isn't kept.
hidden void __rpi4os_forget_keys(void);
hidden void __rpi4os_forget_line(void);
hidden long __rpi4os_ioctl(int fd, int request, void *argument);
