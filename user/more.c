// more.c - Shows a file, or its input, one screen at a time

#include "user.h"

#define SCREEN_LINES 23         // One less than a normal terminal, for our question
#define SCREEN_WIDTH 80

int main(int argc, char *argv[]) {
    static reader_t input = { FD_KEYBOARD };
    if (argc > 2 || (argc < 2 && fd_kind(FD_KEYBOARD) == KIND_SERIAL)) {
        print_error("Usage: more FILE, or PROGRAM | more\n");
        return 1;
    }
    if (argc == 2 && (input.fd = open(argv[1], OPEN_READ)) < 0) {
        print_error("more: can't open %s: %s\n", argv[1], error_text(input.fd));
        return 1;
    }

    // If nobody is looking, there is nothing to wait for
    int ask = fd_kind(FD_OUTPUT) == KIND_SERIAL;
    int left = SCREEN_LINES;
    char line[SCREEN_WIDTH + 1];        // A longer line counts as several
    while (read_line(&input, line, sizeof(line)) >= 0) {
        if (ask && left == 0) {
            printf("-- Space: next screen, Enter: next line, q: stop --");
            int key = read_key();       // Not our input: always the keyboard
            printf("\r                                                   \r");
            if (key == 'q') return 0;
            left = key == '\r' || key == '\n' ? 1 : SCREEN_LINES;
            if (key < 0) ask = 0;       // In the background
        }
        printf("%s\n", line);
        left--;
    }
    return 0;
}
