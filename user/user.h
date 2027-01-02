// user.h - What a user program can use

#ifndef USER_H
#define USER_H

#define USER_PROGRAM
#include "syscall.h"

// ---- System calls (see syscall.h) ----
// Below 0, a result is an error. error_text() turns it into text.

static inline long syscall(long number, long a, long b, long c) {
    register long x8 asm("x8") = number;
    register long x0 asm("x0") = a;
    register long x1 asm("x1") = b;
    register long x2 asm("x2") = c;
    asm volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

// With SPAWN_FILES, spawn has a fourth argument
static inline int spawn_with(const char *path, char *const argv[], int flags, const int fds[3]) {
    register long x8 asm("x8") = SYS_SPAWN;
    register long x0 asm("x0") = (long)path;
    register long x1 asm("x1") = (long)argv;
    register long x2 asm("x2") = flags | SPAWN_FILES;
    register long x3 asm("x3") = (long)fds;
    asm volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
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
static inline int try_key(void)              { return syscall(SYS_READKEY, KEY_NOWAIT, 0, 0); }
static inline int system_info(system_info_t *info) {
    return syscall(SYS_INFO, (long)info, 0, 0);
}
static inline int network_info(network_info_t *info) {
    return syscall(SYS_NETINFO, (long)info, 0, 0);
}
static inline int disk_info(disk_info_t *info) {
    return syscall(SYS_DISK, (long)info, 0, 0);
}
// Returns 0 if there is not enough memory. Don't use this in a program with malloc().
static inline void *resize_heap(unsigned long size) {
    long start = syscall(SYS_HEAP, size, 0, 0);
    return start < 0 ? 0 : (void *)start;
}
static inline int make_pipe(int fds[2])      { return syscall(SYS_PIPE, (long)fds, 0, 0); }
static inline int fd_kind(int fd)            { return syscall(SYS_KIND, fd, 0, 0); }
static inline int screen_info(screen_info_t *info) {
    return syscall(SYS_SCREEN, (long)info, 0, 0);
}
static inline int draw(const screen_area_t *area) { return syscall(SYS_DRAW, (long)area, 0, 0); }
static inline long seek(int fd, long offset, int from) {
    return syscall(SYS_SEEK, fd, offset, from);
}
static inline int path_info(const char *path, file_info_t *info) {
    return syscall(SYS_PATHINFO, (long)path, (long)info, 0);
}
static inline int fd_info(int fd, file_info_t *info) {
    return syscall(SYS_FDINFO, fd, (long)info, 0);
}
static inline int rename(const char *old_path, const char *new_path) {
    return syscall(SYS_RENAME, (long)old_path, (long)new_path, 0);
}
static inline int resize_file(int fd, unsigned long size) {
    return syscall(SYS_RESIZE, fd, size, 0);
}
static inline int set_file_time(const char *path, unsigned long us) {
    return syscall(SYS_SETTIME, (long)path, us, 0);
}
static inline int copy_fd(int fd, int to, int exact) { return syscall(SYS_COPYFD, fd, to, exact); }
static inline long read_folder(int fd, dir_entry_t *entries, unsigned long max) {
    return syscall(SYS_READDIR, fd, (long)entries, max);
}
static inline long get_clock(int which)      { return syscall(SYS_CLOCK, which, 0, 0); }
static inline int set_clock(unsigned long us) { return syscall(SYS_SETCLOCK, us, 0, 0); }
// Below 0, the address is an error
static inline long map_memory(unsigned long size) { return syscall(SYS_MAP, size, 0, 0); }
static inline int unmap_memory(void *address, unsigned long size) {
    return syscall(SYS_UNMAP, (long)address, size, 0);
}
static inline int fd_ready(int fd)           { return syscall(SYS_READY, fd, 0, 0); }
static inline int raw_output(int on)         { return syscall(SYS_RAWOUT, on, 0, 0); }
static inline void sleep_ms(unsigned int ms) { syscall(SYS_SLEEP, ms, 0, 0); }
static inline int getpid(void)               { return syscall(SYS_GETPID, 0, 0, 0); }
static inline void yield(void)               { syscall(SYS_YIELD, 0, 0, 0); }

static inline void __attribute__((noreturn)) exit(int code) {
    syscall(SYS_EXIT, code, 0, 0);
    __builtin_unreachable();
}

// ---- malloc.c ----

// Get memory of any size, aligned to 16 bytes. It isn't zeroed. Returns 0 if there is not
// enough. The kernel frees everything when the program ends.
void *malloc(unsigned long size);

// Memory for count things of this size, zeroed
void *calloc(unsigned long count, unsigned long size);

// Make memory from malloc() bigger or smaller. It keeps its content, but it can move, so
// use the address that this returns. If that is 0, there is not enough memory, and the
// old memory is still there. With p = 0, this is malloc().
void *realloc(void *p, unsigned long size);

// p: from the functions above, or 0. Anything else, or freeing something twice, ends the
// program with a message.
void free(void *p);

// ---- math.c ----

#define PI 3.14159265358979323846

static inline double sqrt(double x)  { return __builtin_sqrt(x); }      // One instruction
static inline double fabs(double x)  { return __builtin_fabs(x); }
static inline double floor(double x) { return __builtin_floor(x); }

// Angles are in radians. Above a billion, the result is "not a number" (nan).
double sin(double x);
double cos(double x);
double exp(double x);
double log(double x);           // With base e

// Read a number such as 3.14, -2 or 6.02e23 from the start of a text. Returns the first
// character after it, or 0 if there is no number. Exact up to 15 digits, if what comes
// after the e is small. Otherwise the last digit can be off.
const char *read_double(const char *s, double *value);

// ---- lib.c ----

// Understands %s, %d, %u, %lu, %p, %f and %%. A minus sign and a number, as in %-16s,
// add spaces after it up to that width. %.2f prints 2 digits after the point. Without
// that it is 6, and 20 is the most. Prints up to 128 characters at a time, so
// a line shorter than that can't get mixed with other output.
//
// If the output can't be written, the program ends: the file is full, or it is a
// pipe and nobody reads it any more, such as in "cat big.txt | head 3".
void printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

// The same, to FD_ERRORS: seen on the screen even if the output goes to a file
void print_error(const char *format, ...) __attribute__((format(printf, 1, 2)));

// Print text of any length, with the same rule as printf()
void print_text(const char *text, unsigned long size);

// Where the above go. A shell changes these for the commands that it runs itself.
// Unless it is FD_OUTPUT, a write that fails doesn't end the program.
extern int output_fd, error_fd;

// Describe an error from a system call, such as "there is no such file or folder"
const char *error_text(long error);

unsigned long str_len(const char *s);

// The two areas must not overlap
void *memcpy(void *to, const void *from, unsigned long size);
void *memset(void *p, int value, unsigned long size);

// Write all of it. Returns 0, or an error.
int write_all(int fd, const char *data, unsigned long size);

// Reads lines from a file, a pipe or the keyboard. Start with { fd } and the rest 0.
typedef struct {
    int fd;
    int used, next;             // Bytes in data, and how many of those are read
    char data[512];
} reader_t;

// Read a line, without the '\n'. What doesn't fit is left for the next call. Returns
// its length, or -1 if there is no more input.
int read_line(reader_t *reader, char *buf, int size);

// Read a whole number above 0. Returns 0 if the text is anything else, or too big.
int parse_number(const char *s);

int str_equal(const char *a, const char *b);

// Does text contain part?
int str_contains(const char *text, const char *part);

// The file of a program that is named as in the shell: a name without a '/' is a
// program in /bin, and anything else is a path already. buf needs room for
// DIR_PATH_MAX characters. Returns buf, or 0 if the name is too long.
const char *program_path(const char *name, char *buf);

// spawn() for a program that is named like that in argv[0]
int spawn_named(char *const argv[], int flags);

// Describe how a program ended, such as "exited with code 1". buf needs room for
// END_TEXT_MAX characters. Returns buf.
#define END_TEXT_MAX 32
const char *end_text(const process_end_t *end, char *buf);

// Print a table of all tasks. Returns how many there are, or an error.
int print_tasks(void);

#endif // USER_H
