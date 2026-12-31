// grep.c - Prints the lines that contain a text

#include "user.h"

static int found;

static void search(int fd, const char *text, const char *name) {
    static reader_t input;
    input.fd = fd;
    input.used = input.next = 0;
    char line[512];
    while (read_line(&input, line, sizeof(line)) >= 0) {
        if (!str_contains(line, text)) continue;
        found = 1;
        if (name) printf("%s: %s\n", name, line);
        else      printf("%s\n", line);
    }
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_error("Usage: grep TEXT [FILES]\n");
        return 1;
    }
    if (argc == 2) search(FD_KEYBOARD, argv[1], 0);
    for (int i = 2; i < argc; i++) {
        int fd = open(argv[i], OPEN_READ);
        if (fd < 0) {
            print_error("grep: can't open %s: %s\n", argv[i], error_text(fd));
            continue;
        }
        search(fd, argv[1], argc > 3 ? argv[i] : 0);
        close(fd);
    }
    return !found;      // So that "grep x file && echo yes" works
}
