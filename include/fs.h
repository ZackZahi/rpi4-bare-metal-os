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
    unsigned long capacity;     // Bytes that data has room for
    unsigned int opens;         // How many times programs have it open, or are in
                                // it if it is a directory
} fs_node_t;

// Initialize filesystem with root directory
void fs_init(void);

// Navigation
fs_node_t *fs_get_root(void);
fs_node_t *fs_get_cwd(void);                    // The shell's
int fs_chdir(const char *path);                 // The shell's. Returns 0, or -1 on error

// Path resolution: returns node at path, or 0 if not found
// Supports absolute (/foo/bar) and relative (foo/bar) paths. Relative ones start
// at the current directory of the process that calls this, or else the shell's.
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

// ---- For the system calls ----
// These print no messages. A file that is removed while it is open keeps its
// content until the last one who has it open closes it, as on Unix. A directory
// can also be removed while a process is in it. Then it is empty, nothing can be
// created in it, and the process can only leave it with an absolute path.

#define FS_MAX_OPEN     8       // Files that a process can have open at once

typedef struct {
    fs_node_t *node;            // 0 = this entry is free
    unsigned long offset;       // Where the next read or write starts
    unsigned int flags;         // OPEN_... from syscall.h
} fs_file_t;

// What the filesystem keeps for one process
typedef struct fs_files {
    fs_file_t file[FS_MAX_OPEN];
    fs_node_t *cwd;             // Its current directory
} fs_files_t;

// For a new process, which starts in the current directory of the caller. Returns
// 0 if out of memory. A caller that can be killed must hold a mutex.
fs_files_t *fs_files_create(void);

// Close everything and free the table. Doesn't wait for the mutex, so the
// scheduler can call it for a process that was killed.
void fs_files_destroy(fs_files_t *files);

// Open a file in a free entry. Returns 0, or -1 on error.
int fs_open(fs_file_t *file, const char *path, unsigned int flags);
void fs_close(fs_file_t *file);

// Returns the number of bytes read, 0 at the end of the file. The caller moves
// file->offset.
long fs_read_open(fs_file_t *file, void *buf, unsigned long size);

// Write and move file->offset. Returns the number of bytes written, which can
// be less than size if the file gets too big, or -1.
long fs_write_open(fs_file_t *file, const void *data, unsigned long size);

// Fill an array of dir_entry_t (syscall.h) in the current process's memory with
// what is in a folder. Returns how many entries it has, which can be more than
// max, or -1.
long fs_list(const char *path, unsigned long user_entries, unsigned long max);

// Delete a file or an empty folder. Returns 0, or -1.
int fs_remove(const char *path);

int fs_make_dir(const char *path);              // Returns 0, or -1

// Change the current directory of the current process. Returns 0, or -1.
int fs_change_dir(const char *path);

// Get the path of the current process's directory. path needs room for FS_PATH_MAX
// characters. Returns its length, or -1 if it is too long or the directory is gone.
int fs_current_path(char *path);

// Listing
void fs_ls(const char *path);                    // List directory contents

// Build full path string for a node
void fs_get_path(fs_node_t *node, char *buf, int bufsize);

#endif // FS_H
