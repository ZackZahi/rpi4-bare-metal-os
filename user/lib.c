// lib.c - Small library linked into every user program

#include "user.h"

typedef struct {
    char text[128];
    unsigned int used;
} line_t;

static void flush(line_t *line) {
    write(1, line->text, line->used);
    line->used = 0;
}

static void put(line_t *line, char c) {
    if (line->used == sizeof(line->text))
        flush(line);
    line->text[line->used++] = c;
}

static void put_number(line_t *line, unsigned long value, unsigned int base) {
    char digits[20];
    int n = 0;
    do {
        digits[n++] = "0123456789ABCDEF"[value % base];
        value /= base;
    } while (value);
    while (n > 0)
        put(line, digits[--n]);
}

void printf(const char *format, ...) {
    line_t line;
    line.used = 0;
    __builtin_va_list args;
    __builtin_va_start(args, format);

    for (; *format; format++) {
        if (*format != '%') {
            put(&line, *format);
            continue;
        }
        format++;
        if (*format == 's') {
            for (const char *s = __builtin_va_arg(args, const char *); *s; s++)
                put(&line, *s);
        } else if (*format == 'd') {
            long value = __builtin_va_arg(args, int);
            if (value < 0) put(&line, '-');
            put_number(&line, value < 0 ? -value : value, 10);
        } else if (*format == 'u') {
            put_number(&line, __builtin_va_arg(args, unsigned int), 10);
        } else if (*format == 'p') {
            put(&line, '0');
            put(&line, 'x');
            put_number(&line, (unsigned long)__builtin_va_arg(args, void *), 16);
        } else if (*format == '%') {
            put(&line, '%');
        } else {
            break;      // Not supported, or a % at the end
        }
    }

    __builtin_va_end(args);
    flush(&line);
}

unsigned long str_len(const char *s) {
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

int write_all(int fd, const char *data, unsigned long size) {
    while (size > 0) {
        long n = write(fd, data, size);
        if (n <= 0) return -1;
        data += n;
        size -= n;
    }
    return 0;
}

int read_line(char *buf, int size) {
    long n = read(FD_KEYBOARD, buf, size - 1);
    if (n <= 0) return -1;
    if (buf[n - 1] == '\n') n--;
    buf[n] = '\0';
    return n;
}

int parse_number(const char *s) {
    long n = 0;
    for (; *s >= '0' && *s <= '9'; s++) {
        n = n * 10 + (*s - '0');
        if (n > 0x7FFFFFFF) return 0;
    }
    return *s ? 0 : n;
}

int str_equal(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

int spawn_named(char *const argv[], int flags) {
    const char *name = argv[0];
    for (const char *p = name; *p; p++)
        if (*p == '/') return spawn(name, argv, flags);

    char path[128] = "/bin/";
    unsigned long length = str_len(name);
    if (length > sizeof(path) - 6) return -1;
    for (unsigned long i = 0; i <= length; i++)
        path[5 + i] = name[i];
    return spawn(path, argv, flags);
}

const char *end_text(const process_end_t *end, char *buf) {
    const char *text = end->reason == END_EXIT   ? "exited with code " :
                       end->reason == END_FAULT  ? "was stopped by a fault" :
                       end->reason == END_CTRL_C ? "was stopped with Ctrl+C" : "was killed";
    line_t line;
    line.used = 0;
    while (*text)
        put(&line, *text++);
    if (end->reason == END_EXIT) {
        long code = end->code;
        if (code < 0) put(&line, '-');
        put_number(&line, code < 0 ? -code : code, 10);
    }
    for (unsigned int i = 0; i < line.used; i++)
        buf[i] = line.text[i];
    buf[line.used] = '\0';
    return buf;
}
