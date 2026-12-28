// user.h - What a user program can use

#ifndef USER_H
#define USER_H

#define USER_PROGRAM
#include "syscall.h"

// ---- System calls (see syscall.h) ----

static inline long syscall(long number, long a, long b, long c) {
    register long x8 asm("x8") = number;
    register long x0 asm("x0") = a;
    register long x1 asm("x1") = b;
    register long x2 asm("x2") = c;
    asm volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static inline long write(int fd, const void *buf, unsigned long size) {
    return syscall(SYS_WRITE, fd, (long)buf, size);
}
static inline long read(int fd, void *buf, unsigned long size) {
    return syscall(SYS_READ, fd, (long)buf, size);
}
static inline int open(const char *path, int flags) {
    return syscall(SYS_OPEN, (long)path, flags, 0);
}
static inline int close(int fd)              { return syscall(SYS_CLOSE, fd, 0, 0); }
static inline int read_key(void)             { return syscall(SYS_READKEY, 0, 0, 0); }
static inline void sleep_ms(unsigned int ms) { syscall(SYS_SLEEP, ms, 0, 0); }
static inline int getpid(void)               { return syscall(SYS_GETPID, 0, 0, 0); }
static inline void yield(void)               { syscall(SYS_YIELD, 0, 0, 0); }

static inline void __attribute__((noreturn)) exit(int code) {
    syscall(SYS_EXIT, code, 0, 0);
    __builtin_unreachable();
}

// ---- lib.c ----

// Understands %s, %d, %u, %p and %%. Prints up to 128 characters at a time, so
// a line shorter than that can't get mixed with other output.
void printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

unsigned long str_len(const char *s);

// Write all of it. Returns 0, or -1 if that failed.
int write_all(int fd, const char *data, unsigned long size);

// Read a line that the user types, without the '\n'. What doesn't fit is left for
// the next call. Returns its length, or -1 if there is no more input.
int read_line(char *buf, int size);

#endif // USER_H
