// repeat.c - Runs a program several times, one after the other

#include "user.h"

int main(int argc, char *argv[]) {
    int times = argc > 2 ? parse_number(argv[1]) : 0;
    if (times == 0) {
        print_error("Usage: repeat TIMES PROGRAM ARGUMENTS\n");
        return 1;
    }

    // Our own arguments, from the third one on, are the program's
    char **command = argv + 2;
    for (int i = 0; i < times; i++) {
        int id = spawn_named(command, SPAWN_KEYBOARD);
        if (id < 0) {
            print_error("repeat: can't start %s: %s\n", command[0], error_text(id));
            return 1;
        }
        process_end_t end;
        wait(id, &end, 0);
        if (end.reason != END_EXIT || end.code != 0) {
            char text[END_TEXT_MAX];
            print_error("repeat: %s %s, so I'm stopping\n", command[0], end_text(&end, text));
            return 1;
        }
    }
    return 0;
}
