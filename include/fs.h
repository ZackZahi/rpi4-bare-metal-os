// fs.h - In-memory filesystem (ramfs)
//
// Simple tree-structured filesystem stored entirely in RAM.
// Supports directories and files with read/write content.
//
// Path format: /dir/subdir/file (absolute paths, '/' as root)
//
// Any task can call these, except while holding a spinlock such as
// uart_lock(): a mutex lets one task at a time into the filesystem.

#ifndef FS_H
#define FS_H

#define FS_NAME_MAX     32      // Max filename length
#define FS_PATH_MAX     128     // Max path length
#define FS_MAX_NODES    64      // Max total files + directories
#define FS_MAX_FILE     (1024 * 1024)   // Max file content size

typedef enum {
    FS_FILE,
    FS_DIR
} fs_node_type_t;

typedef struct fs_node {
    char name[FS_NAME_MAX];
    fs_node_type_t type;
    struct fs_node *parent;
    // For directories: linked list of children
    struct fs_node *children;
    struct fs_node *next_sibling;
    // For files: content
    char *data;
    unsigned long size;
} fs_node_t;

// Initialize filesystem with root directory
void fs_init(void);

// Navigation
fs_node_t *fs_get_root(void);
fs_node_t *fs_get_cwd(void);
int fs_chdir(const char *path);                 // Returns 0, or -1 on error

// Path resolution: returns node at path, or 0 if not found
// Supports absolute (/foo/bar) and relative (foo/bar) paths
fs_node_t *fs_resolve(const char *path);

// Directory operations
fs_node_t *fs_mkdir(const char *path);          // Create directory
int fs_rmdir(const char *path);                  // Remove empty directory

// File operations
fs_node_t *fs_touch(const char *path);           // Create empty file

// Replace a file's content, or create it. The data can be anything, not only
// text. Returns 0 on failure, and then a file that existed is unchanged.
fs_node_t *fs_write(const char *path, const void *data, unsigned long size);

#define FS_ERR_NOT_FOUND (-1)
#define FS_ERR_IS_DIR    (-2)
#define FS_ERR_NO_MEMORY (-3)

// Copy up to size bytes of a file into buf, starting at offset. Returns the
// number of bytes, which is 0 at the end of the file, or an error.
long fs_read(const char *path, unsigned long offset, void *buf, unsigned long size);

// Copy a whole file into new memory, which the caller has to kfree(). Returns
// the file's size, or an error. *data is 0 if there is nothing to free.
long fs_load(const char *path, void **data);

int fs_rm(const char *path);                     // Remove file

// Listing
void fs_ls(const char *path);                    // List directory contents

// Build full path string for a node
void fs_get_path(fs_node_t *node, char *buf, int bufsize);

#endif // FS_H
