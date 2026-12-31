// wc.c - Counts the lines, words and bytes in files, or in its input

#include "user.h"

static void count(int fd, const char *name) {
    static char buf[512];
    unsigned long lines = 0, words = 0, bytes = 0;
    int in_word = 0;
    long n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        bytes += n;
        for (long i = 0; i < n; i++) {
            int space = buf[i] == ' ' || buf[i] == '\n' || buf[i] == '\t';
            if (buf[i] == '\n') lines++;
            if (!space && !in_word) words++;
            in_word = !space;
        }
    }
    printf("%lu lines, %lu words, %lu bytes%s%s\n", lines, words, bytes, *name ? "  " : "", name);
}

int main(int argc, char *argv[]) {
    if (argc < 2) count(FD_KEYBOARD, "");
    int result = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], OPEN_READ);
        if (fd < 0) {
            print_error("wc: can't open %s\n", argv[i]);
            result = 1;
            continue;
        }
        count(fd, argv[i]);
        close(fd);
    }
    return result;
}
