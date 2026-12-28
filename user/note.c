// note.c - Adds lines that you type to the end of a file

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc != 2) {
        printf("Usage: run note FILE\n");
        return 1;
    }
    int fd = open(argv[1], OPEN_WRITE | OPEN_CREATE | OPEN_APPEND);
    if (fd < 0) {
        printf("note: can't open %s\n", argv[1]);
        return 1;
    }

    printf("Type your note, and an empty line to finish.\n");
    char line[256];
    int count = 0;
    while (1) {
        printf("> ");
        int length = read_line(line, sizeof(line));
        if (length <= 0) break;
        line[length] = '\n';        // Instead of the 0 at the end
        if (write_all(fd, line, length + 1) != 0) {
            printf("note: can't write to %s\n", argv[1]);
            return 1;
        }
        count++;
    }
    printf("Added %d line%s to %s\n", count, count == 1 ? "" : "s", argv[1]);
    return 0;
}
