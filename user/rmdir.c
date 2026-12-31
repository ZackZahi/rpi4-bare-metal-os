// rmdir.c - Deletes empty folders, but not files

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_error("Usage: rmdir FOLDERS\n");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; i++) {
        long count = list_dir(argv[i], 0, 0);       // Only counts what is in it
        long error = count > 0 ? ERR_NOT_EMPTY : count < 0 ? count : remove(argv[i]);
        if (error) {
            print_error("rmdir: can't delete %s: %s\n", argv[i], error_text(error));
            result = 1;
        }
    }
    return result;
}
