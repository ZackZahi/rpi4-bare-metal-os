// together.c - Runs programs at the same time, and tells how each one ended

#include "user.h"

#define MAX_PROGRAMS 16

int main(int argc, char *argv[]) {
    if (argc < 2 || argc > MAX_PROGRAMS + 1) {
        print_error("Usage: together PROGRAM PROGRAM ...\n");
        return 1;
    }

    int ids[MAX_PROGRAMS + 1];
    for (int i = 1; i < argc; i++) {
        char *command[] = { argv[i], 0 };
        ids[i] = spawn_named(command, 0);       // They run in the background
        if (ids[i] < 0)
            print_error("together: can't start %s: %s\n", argv[i], error_text(ids[i]));
    }

    int id;
    process_end_t end;
    while ((id = wait(WAIT_ANY, &end, 0)) > 0) {
        char text[END_TEXT_MAX];
        for (int i = 1; i < argc; i++)
            if (ids[i] == id)
                printf("together: %s (%d) %s\n", argv[i], id, end_text(&end, text));
    }
    return 0;           // wait() has nothing left to wait for
}
