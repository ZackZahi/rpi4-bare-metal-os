// fat.h - FAT32, the filesystem on the SD card
//
// FAT32 is what the Pi's own firmware reads, and every computer can use it. fs.c
// uses this to show the card as a folder.
//
// Nothing here locks: fs.c holds its mutex around every call. Everything goes through
// a cache, and what is written gets to the card with fat_sync().
//
// Errors are the numbers in syscall.h. If this says nothing else, it is ERR_CARD: the
// card can't be read or written, or what is on it is damaged.

#ifndef FAT_H
#define FAT_H

#define FAT_NAME_MAX 256        // With the 0 at the end. Same as FS_NAME_MAX.

// A file or folder on the card
typedef struct {
    unsigned int first;         // Its first cluster, or 0 if it has none
    unsigned int size;          // In bytes. 0 for a folder.
    int read_only;
    unsigned int changed;       // When, in seconds since 1970
    // Its entry in the folder that it is in. sector is 0 if it has none: it was
    // deleted, or it is the root.
    unsigned int sector, offset;
    unsigned int slot, slots;   // Position in the folder, and how many it takes there
    // The last cluster that we used: its number in the file, and where it is.
    // Without this, every read would follow the chain from the start.
    unsigned int near_index, near_cluster;
} fat_file_t;

typedef struct {
    char name[FAT_NAME_MAX];
    int is_dir;
    fat_file_t file;
} fat_entry_t;

// Find the card and its FAT32 partition, and fill in root. Returns 0, or what went
// wrong. Must be called before anything else here.
const char *fat_mount(fat_file_t *root);

// Go through a folder, from *position = 0. Returns 1 if there is an entry, 0 at the
// end, or an error.
int fat_next(fat_file_t *dir, unsigned int *position, fat_entry_t *entry);

// Find a name in a folder. Capitals make no difference. Returns 1, 0 if it isn't
// there, or an error.
int fat_find(fat_file_t *dir, const char *name, fat_entry_t *entry);

// Add an empty file or folder. Returns 0, ERR_NAME, ERR_EXISTS, ERR_DISK_FULL or
// ERR_CARD.
int fat_create(fat_file_t *dir, const char *name, int is_dir, fat_entry_t *entry);

// Delete the entry of a file or an empty folder from the folder that it is in. Its
// content is still there until fat_free(). Returns 0, or an error.
int fat_remove(fat_file_t *dir, fat_file_t *file);

// Make the content free for others, once nobody uses the deleted file any more. first,
// size: from its fat_file_t.
void fat_free(unsigned int first, unsigned int size);

// Give a file or folder another name, and maybe put it in another folder. from, to: the
// folder that it is in, and the new one. target: 0, or what has that name now, which must
// be of the same kind, and an empty folder if it is one. This takes its place, and its
// content is still there until fat_free(). Returns 0, or an error.
int fat_rename(fat_file_t *from, fat_file_t *file, int is_dir, fat_file_t *to, const char *name,
               fat_file_t *target);

int fat_truncate(fat_file_t *file);     // Make it empty. Returns 0, or an error.

// Cut off the end of a file. size: less than it has now. Returns 0, or an error.
int fat_shrink(fat_file_t *file, unsigned int size);

// Change when a file was changed, in seconds since 1970. Returns 0, or an error.
int fat_set_time(fat_file_t *file, unsigned long seconds);

// Get the content at an offset, which must be before the end of the file. *data
// points into the cache, until the next call here. wanted: how much the caller will
// read from there. Returns how many bytes *data has, or an error.
long fat_read(fat_file_t *file, unsigned int offset, unsigned long wanted,
              const unsigned char **data);

// Write at an offset, at most at the end of the file. If data is 0, write zeroes.
// Returns the number of bytes, less than size if it could only write a part, or
// ERR_DISK_FULL or ERR_CARD.
long fat_write(fat_file_t *file, unsigned int offset, const void *data, unsigned long size);

// Write to the card what is only in the cache. Returns 0, or an error.
int fat_sync(void);
int fat_needs_sync(void);

// In bytes. Both 0 without a card.
void fat_space(unsigned long *total, unsigned long *free);

#endif // FAT_H
