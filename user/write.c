// write.c - Replaces what is in a file with what you type, or with its input

#include "user.h"

#define MAX_TEXT 4096

int main(int argc, char *argv[]) {
    if (argc != 2) {
        print_error("Usage: write FILE\n");
        return 1;
    }
    // Now, so that a wrong name doesn't cost the user what they typed. The old
    // text stays until then, in case they press Ctrl+C.
    int fd = open(argv[1], OPEN_WRITE | OPEN_CREATE);
    if (fd < 0) {
        print_error("write: can't write to %s: %s\n", argv[1], error_text(fd));
        return 1;
    }
    close(fd);

    int typed = fd_kind(FD_KEYBOARD) == KIND_SERIAL;
    if (typed) printf("Type the text, and Ctrl+D on an empty line to finish.\n");
    static char text[MAX_TEXT];
    long size = 0;
    while (size < MAX_TEXT) {
        if (typed && (size == 0 || text[size - 1] == '\n')) printf("> ");
        long n = read(FD_KEYBOARD, text + size, MAX_TEXT - size);
        if (n < 0) {
            print_error("write: can't read: %s\n", error_text(n));
            return 1;
        }
        if (n == 0) break;
        size += n;
    }
    if (typed) printf("\n");
    if (size == MAX_TEXT) printf("That is the most that fits, %d bytes.\n", MAX_TEXT);

    fd = open(argv[1], OPEN_WRITE | OPEN_CREATE | OPEN_TRUNCATE);
    int error = fd < 0 ? fd : write_all(fd, text, size);
    if (error) {
        print_error("write: can't write to %s: %s\n", argv[1], error_text(error));
        return 1;
    }
    printf("Wrote %d bytes to %s\n", (int)size, argv[1]);
    return 0;
}
