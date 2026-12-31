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
        const char *problem = count < 0              ? "is not a folder" :
                              count > 0              ? "is not empty" :
                              remove(argv[i]) != 0   ? "can't be deleted" : 0;
        if (problem) {
            print_error("rmdir: %s %s\n", argv[i], problem);
            result = 1;
        }
    }
    return result;
}
