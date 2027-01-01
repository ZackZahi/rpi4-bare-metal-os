// mv.c - Gives a file or folder another name, or puts it in another folder

#include "user.h"

static const char *base_name(const char *path) {
    const char *name = path;
    for (; *path; path++)
        if (path[0] == '/' && path[1]) name = path + 1;
    return name;
}

// For a file that goes from RAM to the SD card, or back
static int copy(const char *from, const char *to) {
    static char buf[4096];
    int in = open(from, OPEN_READ);
    if (in < 0) return in;
    int out = open(to, OPEN_WRITE | OPEN_CREATE | OPEN_TRUNCATE);
    if (out < 0) return out;
    long n = 0;
    int error = 0;
    while (!error && (n = read(in, buf, sizeof(buf))) > 0) error = write_all(out, buf, n);
    if (!error) error = n;
    close(in);
    close(out);
    if (error) remove(to);
    return error ? error : remove(from);
}

static int move(const char *from, const char *to) {
    char path[DIR_PATH_MAX];
    file_info_t info;
    if (path_info(to, &info) == 0 && info.kind == KIND_FOLDER) {
        const char *name = base_name(from);
        unsigned long n = str_len(to), size = str_len(name);
        if (n + 1 + size >= sizeof(path)) return ERR_NAME;
        memcpy(path, to, n);
        path[n] = '/';
        memcpy(path + n + 1, name, size + 1);
        to = path;
    }
    int error = rename(from, to);
    if (error != ERR_OTHER_DISK) return error;
    if (path_info(from, &info) == 0 && info.kind == KIND_FOLDER) return error;
    return copy(from, to);
}

int main(int argc, char *argv[]) {
    file_info_t info;
    if (argc < 3 || (argc > 3 && (path_info(argv[argc - 1], &info) != 0 ||
                                  info.kind != KIND_FOLDER))) {
        print_error("Usage: mv OLD NEW\n       mv FILE... FOLDER\n");
        return 1;
    }
    int failed = 0;
    for (int i = 1; i < argc - 1; i++) {
        int error = move(argv[i], argv[argc - 1]);
        if (error) {
            print_error("mv: %s: %s\n", argv[i], error_text(error));
            failed = 1;
        }
    }
    return failed;
}
