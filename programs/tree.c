// tree.c - Shows a folder and everything in it. An example with the C library.

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static int files, folders;

static int not_hidden(const struct dirent *entry) { return entry->d_name[0] != '.'; }

static void show(const char *path, const char *lines) {
    struct dirent **entries;
    int count = scandir(path, &entries, not_hidden, alphasort);
    if (count < 0) {
        fprintf(stderr, "tree: %s: %s\n", path, strerror(errno));
        return;
    }
    for (int i = 0; i < count; i++) {
        int last = i == count - 1;
        char full[PATH_MAX], deeper[PATH_MAX];
        struct stat info;
        snprintf(full, sizeof(full), "%s/%s", path, entries[i]->d_name);
        if (stat(full, &info) != 0) memset(&info, 0, sizeof(info));

        printf("%s%s %s", lines, last ? "`--" : "|--", entries[i]->d_name);
        if (S_ISDIR(info.st_mode)) {
            folders++;
            printf("/\n");
            snprintf(deeper, sizeof(deeper), "%s%s", lines, last ? "    " : "|   ");
            show(full, deeper);
        } else {
            files++;
            char date[32];
            strftime(date, sizeof(date), "%d %b %Y %H:%M", localtime(&info.st_mtime));
            printf("  (%.1f KB, %s)\n", info.st_size / 1024.0, date);
        }
        free(entries[i]);
    }
    free(entries);
}

int main(int argc, char *argv[]) {
    const char *path = argc > 1 ? argv[1] : ".";
    printf("%s\n", path);
    show(path, "");
    printf("\n%d folders, %d files\n", folders, files);
    return 0;
}
