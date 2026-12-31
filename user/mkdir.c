// mkdir.c - Creates folders

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_error("Usage: mkdir PATHS\n");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; i++) {
        int error = make_dir(argv[i]);
        if (error) {
            print_error("mkdir: can't create %s: %s\n", argv[i], error_text(error));
            result = 1;
        }
    }
    return result;
}
