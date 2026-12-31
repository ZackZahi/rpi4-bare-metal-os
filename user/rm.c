// rm.c - Deletes files and empty folders

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_error("Usage: rm PATHS\n");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; i++) {
        int error = remove(argv[i]);
        if (error) {
            print_error("rm: can't delete %s: %s\n", argv[i], error_text(error));
            result = 1;
        }
    }
    return result;
}
