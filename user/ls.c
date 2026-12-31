// ls.c - Lists what is in a folder

#include "user.h"

int main(int argc, char *argv[]) {
    const char *path = argc > 1 ? argv[1] : ".";
    dir_entry_t *entries = 0;
    long room = 0;

    // First ask how many there are. If more were added since then, try again.
    long count;
    while ((count = list_dir(path, entries, room)) > room) {
        free(entries);
        room = count;
        entries = malloc(room * sizeof(*entries));
        if (!entries) {
            print_error("ls: not enough memory\n");
            return 1;
        }
    }
    if (count < 0) {
        print_error("ls: can't list %s: %s\n", path, error_text(count));
        return 1;
    }
    for (long i = 0; i < count; i++) {
        if (entries[i].is_dir)
            printf("  %s/\n", entries[i].name);
        else
            printf("  %s  (%u bytes)\n", entries[i].name, (unsigned int)entries[i].size);
    }
    if (count == 0)
        printf("(empty)\n");
    return 0;
}
