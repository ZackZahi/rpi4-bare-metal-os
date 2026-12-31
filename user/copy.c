// copy.c - Copies a file

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc != 3) {
        print_error("Usage: copy FROM TO\n");
        return 1;
    }

    int from = open(argv[1], OPEN_READ);
    if (from < 0) {
        print_error("copy: can't open %s\n", argv[1]);
        return 1;
    }
    int to = open(argv[2], OPEN_WRITE | OPEN_CREATE | OPEN_TRUNCATE);
    if (to < 0) {
        // The kernel doesn't empty a file that we have open to read
        print_error("copy: can't write to %s, or it is the same file\n", argv[2]);
        return 1;
    }

    static char buf[4096];
    unsigned int total = 0;
    long n;
    while ((n = read(from, buf, sizeof(buf))) > 0) {
        if (write_all(to, buf, n) != 0) {
            print_error("copy: can't write to %s\n", argv[2]);
            return 1;
        }
        total += n;
    }
    printf("Copied %u bytes\n", total);
    return 0;           // The kernel closes the files
}
