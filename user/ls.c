// ls.c - Lists what is in a folder

#include "user.h"

#define MAX_ENTRIES 64

int main(int argc, char *argv[]) {
    static dir_entry_t entries[MAX_ENTRIES];
    const char *path = argc > 1 ? argv[1] : ".";

    long count = list_dir(path, entries, MAX_ENTRIES);
    if (count < 0) {
        print_error("ls: %s is not a folder\n", path);
        return 1;
    }
    for (long i = 0; i < count && i < MAX_ENTRIES; i++) {
        if (entries[i].is_dir)
            printf("  %s/\n", entries[i].name);
        else
            printf("  %s  (%u bytes)\n", entries[i].name, (unsigned int)entries[i].size);
    }
    if (count == 0)
        printf("(empty)\n");
    if (count > MAX_ENTRIES)
        printf("  and %d more\n", (int)count - MAX_ENTRIES);
    return 0;
}
