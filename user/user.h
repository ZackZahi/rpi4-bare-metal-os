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
// argv: the arguments, with the program's name first and a 0 at the end
static inline int spawn(const char *path, char *const argv[], int flags) {
    return syscall(SYS_SPAWN, (long)path, (long)argv, flags);
}
static inline int wait(int id, process_end_t *end, int flags) {
    return syscall(SYS_WAIT, id, (long)end, flags);
}
static inline long list_dir(const char *path, dir_entry_t *entries, unsigned long max) {
    return syscall(SYS_LIST, (long)path, (long)entries, max);
}
static inline int remove(const char *path)   { return syscall(SYS_REMOVE, (long)path, 0, 0); }
static inline int make_dir(const char *path)   { return syscall(SYS_MAKEDIR, (long)path, 0, 0); }
static inline int change_dir(const char *path) { return syscall(SYS_CHDIR, (long)path, 0, 0); }
static inline int get_dir(char *buf, unsigned long size) {
    return syscall(SYS_GETDIR, (long)buf, size, 0);
}
static inline int list_tasks(task_info_t *tasks, unsigned long max) {
    return syscall(SYS_TASKS, (long)tasks, max, 0);
}
static inline int kill(int id)               { return syscall(SYS_KILL, id, 0, 0); }
static inline int catch_ctrl_c(int on)       { return syscall(SYS_CATCH, on, 0, 0); }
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

// Read a whole number above 0. Returns 0 if the text is anything else, or too big.
int parse_number(const char *s);

int str_equal(const char *a, const char *b);

// spawn() for a program that is named as in the shell's run command: argv[0]
// without a '/' is a program in /bin, and anything else is the path of a file
int spawn_named(char *const argv[], int flags);

// Describe how a program ended, such as "exited with code 1". buf needs room for
// END_TEXT_MAX characters. Returns buf.
#define END_TEXT_MAX 32
const char *end_text(const process_end_t *end, char *buf);

#endif // USER_H
