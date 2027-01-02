// lib.c - Small library linked into every user program

#include "user.h"

int output_fd = FD_OUTPUT;
int error_fd = FD_ERRORS;

typedef struct {
    int fd;
    char text[128];
    unsigned int used;
    unsigned long total;        // Characters since the start, for columns
} line_t;

static void output(int fd, const char *text, unsigned long size) {
    int error = write_all(fd, text, size);
    if (error == 0 || fd != FD_OUTPUT) return;
    // If nobody reads the pipe any more, that is normal, as in "cat big.txt | head 3"
    if (error != ERR_PIPE) print_error("Can't write the output: %s\n", error_text(error));
    exit(1);
}

void print_text(const char *text, unsigned long size) {
    output(output_fd, text, size);
}

static void flush(line_t *line) {
    output(line->fd, line->text, line->used);
    line->used = 0;
}

static void put(line_t *line, char c) {
    if (line->used == sizeof(line->text))
        flush(line);
    line->text[line->used++] = c;
    line->total++;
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

#define MAX_DECIMALS 20

// Print a double with this many digits after the point. Every digit is exact, and the
// last one is rounded.
static void put_double(line_t *line, double value, unsigned int decimals) {
    // value = digits * 2^(exponent - 52)
    union { double value; unsigned long bits; } d = { value };
    unsigned long digits = d.bits & 0xFFFFFFFFFFFFFUL;
    int exponent = (int)(d.bits >> 52 & 0x7FF) - 1023;
    if (d.bits >> 63) put(line, '-');
    if (exponent == 1024) {
        for (const char *s = digits ? "nan" : "inf"; *s; s++) put(line, *s);
        return;
    }
    if (exponent == -1023) exponent++;      // Very close to 0
    else                   digits |= 1UL << 52;
    if (decimals > MAX_DECIMALS) decimals = MAX_DECIMALS;

    // The whole part, as one number of 1024 bits: the biggest double has 309 digits
    unsigned int whole[34] = { 0 };
    unsigned __int128 fraction = 0;         // In units of 2^-120
    if (exponent >= 52) {
        unsigned int shift = exponent - 52;
        unsigned __int128 moved = (unsigned __int128)digits << shift % 32;
        for (int i = 0; i < 3; i++)
            whole[shift / 32 + i] = moved >> 32 * i;
    } else {
        unsigned long small = exponent >= 0 ? digits >> (52 - exponent) : 0;
        // Anything below 2^-68 is 0 in 20 decimals
        if (exponent >= -68)
            fraction = ((unsigned __int128)digits << (68 + exponent)) -
                       ((unsigned __int128)small << 120);

        char text[MAX_DECIMALS];
        for (unsigned int i = 0; i < decimals; i++) {
            fraction *= 10;
            text[i] = fraction >> 120;
            fraction &= ((unsigned __int128)1 << 120) - 1;
        }
        // Round. Exactly halfway, the last digit becomes even, as in C.
        int odd = (decimals ? text[decimals - 1] : small) & 1;
        unsigned __int128 half = (unsigned __int128)1 << 119;
        if (fraction > half || (fraction == half && odd)) {
            int i = decimals - 1;
            for (; i >= 0 && text[i] == 9; i--) text[i] = 0;
            if (i >= 0) text[i]++;
            else        small++;
        }
        put_number(line, small, 10);
        if (decimals) put(line, '.');
        for (unsigned int i = 0; i < decimals; i++) put(line, '0' + text[i]);
        return;
    }

    // Divide by 10 until nothing is left. The last digit comes out first.
    char text[310];
    int n = 0, top = 33;
    while (1) {
        while (top >= 0 && whole[top] == 0) top--;
        if (top < 0) break;
        unsigned long rest = 0;
        for (int i = top; i >= 0; i--) {
            rest = rest << 32 | whole[i];
            whole[i] = rest / 10;
            rest %= 10;
        }
        text[n++] = '0' + rest;
    }
    while (n > 0) put(line, text[--n]);
    if (decimals) put(line, '.');
    while (decimals--) put(line, '0');
}

static void print(int fd, const char *format, __builtin_va_list args) {
    line_t line;
    line.fd = fd;
    line.used = 0;
    line.total = 0;

    for (; *format; format++) {
        if (*format != '%') {
            put(&line, *format);
            continue;
        }
        format++;
        unsigned int width = 0;
        if (*format == '-')
            for (format++; *format >= '0' && *format <= '9'; format++)
                width = width * 10 + (*format - '0');
        unsigned long end = line.total + width;
        int decimals = -1;
        if (*format == '.')
            for (decimals = 0, format++; *format >= '0' && *format <= '9'; format++)
                decimals = decimals * 10 + (*format - '0');

        if (*format == 'f') {
            put_double(&line, __builtin_va_arg(args, double), decimals < 0 ? 6 : decimals);
        } else if (decimals >= 0) {
            break;      // Not supported
        } else if (*format == 's') {
            for (const char *s = __builtin_va_arg(args, const char *); *s; s++)
                put(&line, *s);
        } else if (*format == 'd') {
            long value = __builtin_va_arg(args, int);
            if (value < 0) put(&line, '-');
            put_number(&line, value < 0 ? -value : value, 10);
        } else if (*format == 'u') {
            put_number(&line, __builtin_va_arg(args, unsigned int), 10);
        } else if (*format == 'l' && format[1] == 'u') {
            format++;
            put_number(&line, __builtin_va_arg(args, unsigned long), 10);
        } else if (*format == 'p') {
            put(&line, '0');
            put(&line, 'x');
            put_number(&line, (unsigned long)__builtin_va_arg(args, void *), 16);
        } else if (*format == '%') {
            put(&line, '%');
        } else {
            break;      // Not supported, or a % at the end
        }
        while (line.total < end) put(&line, ' ');
    }

    flush(&line);
}

void printf(const char *format, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, format);
    print(output_fd, format, args);
    __builtin_va_end(args);
}

void print_error(const char *format, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, format);
    print(error_fd, format, args);
    __builtin_va_end(args);
}

const char *error_text(long error) {
    static const char *const texts[] = {
        [-ERR_ARGUMENT]       = "the kernel doesn't know that call or argument",
        [-ERR_ADDRESS]        = "that is not the program's own memory",
        [-ERR_NOT_FOUND]      = "there is no such file or folder",
        [-ERR_EXISTS]         = "it exists already",
        [-ERR_NOT_FOLDER]     = "that is not a folder",
        [-ERR_IS_FOLDER]      = "that is a folder",
        [-ERR_NOT_EMPTY]      = "the folder is not empty",
        [-ERR_NAME]           = "the name is too long, or has a character that isn't allowed",
        [-ERR_READ_ONLY]      = "the file is read-only",
        [-ERR_IN_USE]         = "this program is reading that file",
        [-ERR_NOT_OPEN]       = "the file isn't open for that",
        [-ERR_TOO_MANY_FILES] = "this program has too many files open",
        [-ERR_NO_MEMORY]      = "there is not enough memory",
        [-ERR_DISK_FULL]      = "the SD card is full",
        [-ERR_TOO_BIG]        = "that is too big",
        [-ERR_CARD]           = "there is no SD card, or it can't be used",
        [-ERR_PIPE]           = "nobody reads the pipe any more",
        [-ERR_KEYBOARD]       = "a program in the background can't use the keyboard, or draw",
        [-ERR_NOT_PROGRAM]    = "it is not a program that can run here",
        [-ERR_TOO_MANY_TASKS] = "there are too many tasks (see ps and kill)",
        [-ERR_NO_TASK]        = "there is no such task",
        [-ERR_NOT_ALLOWED]    = "that is not allowed",
        [-ERR_SCREEN]         = "there is no screen",
        [-ERR_NO_POSITION]    = "only a file has a position",
        [-ERR_OTHER_DISK]     = "one is on the SD card and the other isn't, so it has to be copied",
        [-ERR_NO_NETWORK]     = "this system was built without the network",
        [-ERR_WAIT]           = "that isn't possible yet",
        [-ERR_REFUSED]        = "nobody listens at that port",
        [-ERR_RESET]          = "the other side has broken off the connection",
        [-ERR_NO_ANSWER]      = "the other side doesn't answer",
        [-ERR_NO_ROUTE]       = "there is no way to that address",
        [-ERR_ADDRESS_USED]   = "another program uses that port",
        [-ERR_NO_ADDRESS]     = "this system doesn't have that address",
        [-ERR_NOT_CONNECTED]  = "it isn't connected",
        [-ERR_CONNECTED]      = "it is connected already",
        [-ERR_NOT_SOCKET]     = "that is not a socket",
    };
    unsigned long i = -error;       // Huge if error isn't below 0
    return i > 0 && i < sizeof(texts) / sizeof(texts[0]) ? texts[i] : "unknown error";
}

unsigned long str_len(const char *s) {
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

void *memcpy(void *to, const void *from, unsigned long size) {
    unsigned char *d = to;
    const unsigned char *s = from;
    // 8 bytes at a time is a lot faster, but only works for aligned addresses
    if ((((unsigned long)d | (unsigned long)s) & 7) == 0)
        for (; size >= 8; size -= 8, d += 8, s += 8)
            *(unsigned long *)d = *(const unsigned long *)s;
    while (size--) *d++ = *s++;
    return to;
}

void *memset(void *p, int value, unsigned long size) {
    unsigned char *d = p;
    unsigned long word = (unsigned char)value * 0x0101010101010101UL;
    if (((unsigned long)d & 7) == 0)
        for (; size >= 8; size -= 8, d += 8)
            *(unsigned long *)d = word;
    while (size--) *d++ = value;
    return p;
}

int write_all(int fd, const char *data, unsigned long size) {
    while (size > 0) {
        long n = write(fd, data, size);
        if (n < 0) return n;
        data += n;
        size -= n;
    }
    return 0;
}

int read_line(reader_t *reader, char *buf, int size) {
    int length = 0;
    while (length < size - 1) {
        if (reader->next == reader->used) {
            long n = read(reader->fd, reader->data, sizeof(reader->data));
            reader->next = 0;
            reader->used = n > 0 ? n : 0;
            if (n <= 0) {
                if (length == 0) return -1;
                break;          // The last line had no '\n'
            }
        }
        char c = reader->data[reader->next++];
        if (c == '\n') {
            buf[length] = '\0';
            return length;
        }
        buf[length++] = c;
    }
    // A line that fits exactly shouldn't be followed by an empty one
    if (length == size - 1 && reader->next < reader->used && reader->data[reader->next] == '\n')
        reader->next++;
    buf[length] = '\0';
    return length;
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

int str_contains(const char *text, const char *part) {
    for (; ; text++) {
        int i = 0;
        while (part[i] && text[i] == part[i]) i++;
        if (part[i] == '\0') return 1;
        if (*text == '\0') return 0;
    }
}

const char *program_path(const char *name, char *buf) {
    static const char folder[] = "/bin/";
    unsigned long n = 0;
    int has_slash = 0;
    for (const char *p = name; *p; p++)
        if (*p == '/') has_slash = 1;
    if (!has_slash)
        for (; folder[n]; n++) buf[n] = folder[n];
    for (; *name; name++) {
        if (n == DIR_PATH_MAX - 1) return 0;
        buf[n++] = *name;
    }
    buf[n] = '\0';
    return buf;
}

int spawn_named(char *const argv[], int flags) {
    char path[DIR_PATH_MAX];
    return program_path(argv[0], path) ? spawn(path, argv, flags) : ERR_NAME;
}

const char *end_text(const process_end_t *end, char *buf) {
    const char *text = end->reason == END_EXIT   ? "exited with code " :
                       end->reason == END_FAULT  ? "was stopped by a fault" :
                       end->reason == END_CTRL_C ? "was stopped with Ctrl+C" : "was killed";
    line_t line;
    line.used = 0;
    line.total = 0;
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

int print_tasks(void) {
    task_info_t tasks[32];
    int max = sizeof(tasks) / sizeof(tasks[0]);
    int count = list_tasks(tasks, max);

    printf("ID    PARENT  NAME            STATE    CORE  WAITING FOR\n");
    for (int i = 0; i < count && i < max; i++) {
        task_info_t *task = &tasks[i];
        const char *state = task->state == STATE_READY   ? "ready" :
                            task->state == STATE_RUNNING ? "running" : "waiting";
        char core[2] = { task->core < 0 ? '-' : '0' + task->core, 0 };
        // One printf for the whole line, so other output can't get in between
        if (task->sleep_left)
            printf("%-6u%-8u%-15s %-9s%-6s%s, %lu ms left\n", task->id, task->parent,
                   task->name, state, core, task->waiting_for, task->sleep_left);
        else
            printf("%-6u%-8u%-15s %-9s%-6s%s\n", task->id, task->parent,
                   task->name, state, core, task->waiting_for);
    }
    return count;
}
