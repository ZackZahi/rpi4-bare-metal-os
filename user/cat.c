// cat.c - Prints files, or its input if you name none (Ctrl+D ends what you type)

#include "user.h"

static int print_all(int fd) {
    char buf[256];
    char last = '\n';
    int to_screen = fd_kind(FD_OUTPUT) == KIND_SERIAL;
    long n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        // Text has no zero bytes, but a program has them near the start
        for (long i = 0; to_screen && i < n; i++) {
            if (buf[i] == '\0') {
                print_error("cat: that is not a text file\n");
                return 1;
            }
        }
        print_text(buf, n);
        last = buf[n - 1];
    }
    if (to_screen && last != '\n') printf("\n");      // So the prompt gets its own line
    return n;       // 0 at the end, -1 if it can't be read
}

int main(int argc, char *argv[]) {
    if (argc < 2 && print_all(FD_KEYBOARD) < 0) {
        print_error("cat: can't read the keyboard in the background\n");
        return 1;
    }

    int result = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], OPEN_READ);
        if (fd < 0) {
            print_error("cat: can't open %s\n", argv[i]);
            result = 1;
            continue;
        }
        if (print_all(fd) != 0) result = 1;
        close(fd);
    }
    return result;
}
