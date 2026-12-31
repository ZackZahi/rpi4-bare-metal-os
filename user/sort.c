// sort.c - Prints the lines of files, or of its input, in alphabetical order

#include "user.h"

// All the text, one line after the other
static char *text;
static unsigned long used, room;

static void need(const void *p) {
    if (p) return;
    print_error("sort: not enough memory\n");
    exit(1);
}

// Returns 0, or an error
static long read_all(int fd) {
    while (1) {
        if (room - used < 4096) {
            room = room ? room * 2 : 16384;
            text = realloc(text, room);
            need(text);
        }
        // One byte stays free for the '\n' of the last line, if it has none
        long n = read(fd, text + used, room - used - 1);
        if (n < 0) return n;
        if (n == 0) break;
        used += n;
    }
    if (used > 0 && text[used - 1] != '\n') text[used++] = '\n';
    return 0;
}

static int compare(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

// Merge sort: sort both halves, then take the first line of either one, again and again.
// other: room for as many lines.
static void sort(char **lines, char **other, unsigned long count, int reverse) {
    if (count < 2) return;
    unsigned long half = count / 2;
    sort(lines, other, half, reverse);
    sort(lines + half, other, count - half, reverse);

    memcpy(other, lines, half * sizeof(*lines));
    unsigned long a = 0, b = half, out = 0;
    while (a < half) {
        int order = b < count ? compare(other[a], lines[b]) : -1;
        if (reverse && b < count) order = -order;
        lines[out++] = order <= 0 ? other[a++] : lines[b++];
    }
}

int main(int argc, char *argv[]) {
    int reverse = argc > 1 && str_equal(argv[1], "-r");
    int first = 1 + reverse;
    int result = 0;
    long error = first == argc ? read_all(FD_KEYBOARD) : 0;
    if (error) {
        print_error("sort: can't read: %s\n", error_text(error));
        return 1;
    }
    for (int i = first; i < argc; i++) {
        int fd = open(argv[i], OPEN_READ);
        error = fd < 0 ? fd : read_all(fd);
        if (error) {
            print_error("sort: can't read %s: %s\n", argv[i], error_text(error));
            result = 1;
        }
        if (fd >= 0) close(fd);
    }

    unsigned long count = 0;
    for (unsigned long i = 0; i < used; i++)
        if (text[i] == '\n') count++;
    char **lines = malloc(count * sizeof(*lines));
    char **other = malloc(count * sizeof(*lines));
    need(lines);
    need(other);
    char *start = text;
    for (unsigned long i = 0, line = 0; i < used; i++) {
        if (text[i] != '\n') continue;
        text[i] = '\0';
        lines[line++] = start;
        start = text + i + 1;
    }

    sort(lines, other, count, reverse);
    for (unsigned long i = 0; i < count; i++) printf("%s\n", lines[i]);
    return result;
}
