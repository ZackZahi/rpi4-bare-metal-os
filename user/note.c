// note.c - Adds lines that you type, or its input, to the end of a file

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc != 2) {
        print_error("Usage: note FILE\n");
        return 1;
    }
    int fd = open(argv[1], OPEN_WRITE | OPEN_CREATE | OPEN_APPEND);
    if (fd < 0) {
        print_error("note: can't open %s: %s\n", argv[1], error_text(fd));
        return 1;
    }

    int typed = fd_kind(FD_KEYBOARD) == KIND_SERIAL;
    if (typed) printf("Type your note, and an empty line to finish.\n");
    static reader_t input = { FD_KEYBOARD };
    char line[256];
    int count = 0;
    while (1) {
        if (typed) printf("> ");
        int length = read_line(&input, line, sizeof(line));
        if (length < 0 || (typed && length == 0)) break;
        line[length] = '\n';        // Instead of the 0 at the end
        int error = write_all(fd, line, length + 1);
        if (error) {
            print_error("note: can't write to %s: %s\n", argv[1], error_text(error));
            return 1;
        }
        count++;
    }
    printf("Added %d line%s to %s\n", count, count == 1 ? "" : "s", argv[1]);
    return 0;
}
