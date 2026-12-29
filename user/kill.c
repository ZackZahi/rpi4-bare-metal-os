// kill.c - Ends tasks

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc < 2) {
        printf("Usage: run kill IDS (see run ps)\n");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; i++) {
        int id = parse_number(argv[i]);
        // 0 is the kernel's shell, and also what isn't a number
        if (id == 0 || kill(id) < 0) {
            printf("kill: can't end task %s\n", argv[i]);
            result = 1;
        }
    }
    return result;
}
