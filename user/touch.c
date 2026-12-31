// touch.c - Creates empty files

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_error("Usage: touch FILES\n");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], OPEN_WRITE | OPEN_CREATE);
        if (fd < 0) {
            print_error("touch: can't create %s: %s\n", argv[i], error_text(fd));
            result = 1;
            continue;
        }
        close(fd);
    }
    return result;
}
