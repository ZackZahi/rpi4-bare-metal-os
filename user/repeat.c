// repeat.c - Runs a program several times, one after the other

#include "user.h"

// Returns 0 if it isn't a number
static int parse_number(const char *s) {
    int n = 0;
    for (; *s >= '0' && *s <= '9' && n < 100000; s++)
        n = n * 10 + (*s - '0');
    return *s ? 0 : n;
}

int main(int argc, char *argv[]) {
    int times = argc > 2 ? parse_number(argv[1]) : 0;
    if (times == 0) {
        printf("Usage: run repeat TIMES PROGRAM ARGUMENTS\n");
        return 1;
    }

    // Our own arguments, from the third one on, are the program's
    char **command = argv + 2;
    for (int i = 0; i < times; i++) {
        int id = spawn_named(command, SPAWN_KEYBOARD);
        if (id < 0) {
            printf("repeat: can't start %s\n", command[0]);
            return 1;
        }
        process_end_t end;
        wait(id, &end, 0);
        if (end.reason != END_EXIT || end.code != 0) {
            char text[END_TEXT_MAX];
            printf("repeat: %s %s, so I'm stopping\n", command[0], end_text(&end, text));
            return 1;
        }
    }
    return 0;
}
