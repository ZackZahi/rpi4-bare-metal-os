// mkdir.c - Creates folders

#include "user.h"

int main(int argc, char *argv[]) {
    if (argc < 2) {
        printf("Usage: run mkdir PATHS\n");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; i++) {
        if (make_dir(argv[i]) != 0) {
            printf("mkdir: can't create %s (it exists, or the folder it goes in doesn't)\n",
                   argv[i]);
            result = 1;
        }
    }
    return result;
}
