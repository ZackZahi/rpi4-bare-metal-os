// tar.c - Unpacks a tar archive into the filesystem (see tar.h)
//
// A tar archive is a row of 512-byte blocks: for each file one block with its
// name and size, then its content, filled up to a whole block. A block of zeroes
// ends it. Numbers are octal text.

#include "tar.h"
#include "fs.h"
#include "uart.h"

#define BLOCK 512

typedef struct {
    char name[100];
    char mode[8], uid[8], gid[8];
    char size[12];
    char mtime[12];
    char checksum[8];       // Sum of all bytes of the block, with this as spaces
    char type;              // '0' or 0 = file, '5' = directory
    char link[100];
    char magic[6];          // "ustar"
    char version[2];
    char user[32], group[32];
    char major[8], minor[8];
    char prefix[155];       // If not empty, goes before the name, with a '/'
    char unused[12];
} tar_header_t;

static unsigned long parse_octal(const char *text, int len) {
    unsigned long value = 0;
    for (int i = 0; i < len && text[i] >= '0' && text[i] <= '7'; i++)
        value = value * 8 + (text[i] - '0');
    return value;
}

// If nothing was loaded, there can be anything in this memory
static int is_header(const tar_header_t *h) {
    const char *magic = "ustar";
    for (int i = 0; i < 5; i++)
        if (h->magic[i] != magic[i]) return 0;

    const unsigned char *bytes = (const unsigned char *)h;
    unsigned long sum = 0;
    for (unsigned long i = 0; i < BLOCK; i++) {
        int in_checksum = i >= __builtin_offsetof(tar_header_t, checksum) &&
                          i < __builtin_offsetof(tar_header_t, type);
        sum += in_checksum ? ' ' : bytes[i];
    }
    // Some versions of tar put a space in front
    const char *text = h->checksum;
    int len = sizeof(h->checksum);
    while (len > 0 && *text == ' ') { text++; len--; }
    return sum == parse_octal(text, len);
}

// "/prefix/name", without a '/' at the end. Returns 0 if it is too long.
static int get_path(const tar_header_t *h, char *path) {
    const char *parts[2] = { h->prefix, h->name };
    int lengths[2] = { sizeof(h->prefix), sizeof(h->name) };
    int n = 0;
    for (int p = 0; p < 2; p++) {
        if (parts[p][0] == '\0') continue;
        if (n + 1 >= FS_PATH_MAX) return 0;
        path[n++] = '/';
        for (int i = 0; i < lengths[p] && parts[p][i]; i++) {
            if (n + 1 >= FS_PATH_MAX) return 0;
            path[n++] = parts[p][i];
        }
    }
    while (n > 0 && path[n - 1] == '/') n--;
    path[n] = '\0';
    return 1;
}

int tar_unpack(const void *archive, unsigned long max, unsigned long *newest) {
    const unsigned char *bytes = archive;
    unsigned long pos = 0;
    int files = 0;
    *newest = 0;

    while (max - pos >= BLOCK) {
        const tar_header_t *h = (const tar_header_t *)(bytes + pos);
        if (!is_header(h)) break;
        pos += BLOCK;

        unsigned long size = parse_octal(h->size, sizeof(h->size));
        if (size > max - pos) {
            uart_puts("  ERROR: the archive is cut off\n");
            break;
        }

        char path[FS_PATH_MAX];
        if (!get_path(h, path)) {
            uart_puts("  ERROR: skipped a file with a name that is too long\n");
        } else if (h->type == '5') {
            if (!fs_resolve(path)) fs_mkdir(path);
        } else if (h->type == '0' || h->type == '\0') {
            unsigned long changed = parse_octal(h->mtime, sizeof(h->mtime));
            fs_node_t *file = fs_write(path, bytes + pos, size);
            if (file) {
                files++;
                file->changed = changed * 1000000;
                if (changed > *newest) *newest = changed;
            }
        }   // Other types are links and extra information

        size = (size + BLOCK - 1) & ~(BLOCK - 1UL);
        if (size > max - pos) break;
        pos += size;
    }
    return files;
}
