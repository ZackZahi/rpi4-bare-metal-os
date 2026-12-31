// head.c - Prints the first lines of a file, or of its input

#include "user.h"

int main(int argc, char *argv[]) {
    int lines = argc > 1 ? parse_number(argv[1]) : 10;
    if (lines == 0 || argc > 3) {
        print_error("Usage: head [LINES [FILE]]\n");
        return 1;
    }
    static reader_t input = { FD_KEYBOARD };
    if (argc == 3 && (input.fd = open(argv[2], OPEN_READ)) < 0) {
        print_error("head: can't open %s: %s\n", argv[2], error_text(input.fd));
        return 1;
    }
    char line[512];
    while (lines-- > 0 && read_line(&input, line, sizeof(line)) >= 0)
        printf("%s\n", line);
    return 0;
}
