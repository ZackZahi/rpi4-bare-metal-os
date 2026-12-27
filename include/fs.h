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
#define FS_MAX_DATA     4096    // Max file content size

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
fs_node_t *fs_write(const char *path, const char *content);  // Write content

// Copy a file's content into buf, plus a '\0'. Returns the number of bytes, or
// an error. A buffer of FS_MAX_DATA + 1 bytes fits any file.
#define FS_ERR_NOT_FOUND (-1)
#define FS_ERR_IS_DIR    (-2)
long fs_read(const char *path, char *buf, unsigned long bufsize);
int fs_rm(const char *path);                     // Remove file

// Listing
void fs_ls(const char *path);                    // List directory contents

// Build full path string for a node
void fs_get_path(fs_node_t *node, char *buf, int bufsize);

#endif // FS_H
