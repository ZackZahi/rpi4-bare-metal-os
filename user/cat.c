// cat.c - Prints files, or what you type if you name none (Ctrl+D ends it)

#include "user.h"

static int print_all(int fd) {
    char buf[256];
    long n;
    while ((n = read(fd, buf, sizeof(buf))) > 0)
        write_all(FD_OUTPUT, buf, n);
    return n;       // 0 at the end, -1 if it can't be read
}

int main(int argc, char *argv[]) {
    if (argc < 2 && print_all(FD_KEYBOARD) != 0) {
        printf("cat: can't read the keyboard in the background\n");
        return 1;
    }

    int result = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], OPEN_READ);
        if (fd < 0) {
            printf("cat: can't open %s\n", argv[i]);
            result = 1;
            continue;
        }
        print_all(fd);
        close(fd);
    }
    return result;
}
