// copy.c - Copies a file

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc != 3) {
        print_error("Usage: copy FROM TO\n");
        return 1;
    }

    int from = open(argv[1], OPEN_READ);
    if (from < 0) {
        print_error("copy: can't open %s: %s\n", argv[1], error_text(from));
        return 1;
    }
    int to = open(argv[2], OPEN_WRITE | OPEN_CREATE | OPEN_TRUNCATE);
    if (to < 0) {
        // The kernel doesn't empty a file that we have open to read
        print_error("copy: can't write to %s: %s\n", argv[2],
                    to == ERR_IN_USE ? "it is the same file" : error_text(to));
        return 1;
    }

    static char buf[4096];
    unsigned int total = 0;
    long n;
    while ((n = read(from, buf, sizeof(buf))) > 0) {
        int error = write_all(to, buf, n);
        if (error) {
            print_error("copy: can't write to %s: %s\n", argv[2], error_text(error));
            return 1;
        }
        total += n;
    }
    if (n < 0) {
        print_error("copy: can't read %s: %s\n", argv[1], error_text(n));
        return 1;
    }
    printf("Copied %u bytes\n", total);
    return 0;           // The kernel closes the files
}
