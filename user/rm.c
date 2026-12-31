// rm.c - Deletes files and empty folders

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_error("Usage: rm PATHS\n");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; i++) {
        if (remove(argv[i]) != 0) {
            print_error("rm: can't delete %s (not there, or a folder that isn't empty)\n", argv[i]);
            result = 1;
        }
    }
    return result;
}
