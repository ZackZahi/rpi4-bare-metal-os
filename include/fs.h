// fs.h - The filesystem
//
// One tree of directories and files. What is in /sd is on the SD card (fat.h) and
// stays there. Everything else is in RAM (ramfs) and starts empty at every boot.
//
// Path format: /dir/subdir/file (absolute paths, '/' as root)
//
// Any task can call these, except while holding a spinlock such as
// uart_lock(): a mutex lets one task at a time into the filesystem.
//
// Where a function can return an error, that is one of the ERR_... numbers in syscall.h,
// which are all below 0.

#ifndef FS_H
#define FS_H

#include "syscall.h"
#include "fat.h"

#define FS_NAME_MAX     256     // Max filename length, with the 0 at the end
#define FS_PATH_MAX     512     // Max path length
#define FS_MAX_NODES    1024    // Max total files + directories in RAM. Those on the
                                // card only count while they are in use.
#define FS_MAX_FILE     (64 * 1024 * 1024)  // Max file size in RAM, and for fs_load()
#define FS_CARD_PATH    "/sd"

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
    // For files in RAM: content
    char *data;
    unsigned long size;
    unsigned long capacity;     // Bytes that data has room for
    unsigned int opens;         // How many times programs have it open, or are in
                                // it if it is a directory
    int on_card;                // It is on the SD card. Then it is described by this,
    fat_file_t card;            // and not by data, size and capacity.
    unsigned long id;           // Another number for every file in RAM
    unsigned long changed;      // When, in microseconds since 1970. Also only for RAM.
} fs_node_t;

// Initialize filesystem with root directory
void fs_init(void);

// Find the SD card and show it as the directory FS_CARD_PATH. Returns 0, or what went
// wrong. Call it once. Needs the scheduler and interrupts.
const char *fs_mount_card(void);

// What programs write to the card is in memory first. This makes sure that it is on
// the card. It is called when a program ends or closes a file, and once a second.
void fs_sync(void);

// For the disk_info system call. Returns 0, or an error.
int fs_card_space(disk_info_t *info);

// Path resolution: returns node at path, or 0 if not found
// Supports absolute (/foo/bar) and relative (foo/bar) paths. Relative ones start
// at the current directory of the process that calls this, or else at the root.
fs_node_t *fs_resolve(const char *path);

// Directory operations
fs_node_t *fs_mkdir(const char *path);          // Create directory

// File operations

// Replace a file's content, or create it. The data can be anything, not only
// text. Returns 0 on failure, and then a file that existed is unchanged.
fs_node_t *fs_write(const char *path, const void *data, unsigned long size);

// Copy a whole file into new memory, which the caller has to kfree(). Returns
// the file's size, or an error. *data is 0 if there is nothing to free.
long fs_load(const char *path, void **data);

// ---- For the system calls ----
// These print no messages. A file that is removed while it is open keeps its
// content until the last one who has it open closes it, as on Unix. A directory
// can also be removed while a process is in it. Then it is empty, nothing can be
// created in it, and the process can only leave it with an absolute path.

#define FS_MAX_OPEN     61      // Files that a process can have open at once
#define FS_MAX_FDS      (FD_FILES + FS_MAX_OPEN)

struct pipe;
struct socket;

// An open file or folder, one end of a pipe, or a device. Several processes can have the same one, and
// then they share the offset: what they write comes one after the other.
typedef struct fs_file {
    unsigned int users;         // How many tables it is in
    fs_node_t *node;            // The file or folder, or 0
    struct pipe *pipe;
    struct socket *socket;
    int device;                 // If it is none of these: KIND_SERIAL or KIND_NULL
    unsigned long offset;       // Where the next read or write starts
    unsigned int flags;         // OPEN_... from syscall.h
} fs_file_t;

// What the filesystem keeps for one process
typedef struct fs_files {
    // By number (fd). 0 = not open. For the first three (FD_KEYBOARD, FD_OUTPUT and
    // FD_ERRORS) that means the serial port.
    fs_file_t *file[FS_MAX_FDS];
    fs_node_t *cwd;             // Its current directory
    char *environment;          // For the set_environment system call, or 0
    unsigned long environment_size;
} fs_files_t;

// For a new process, which starts in the current directory of the caller, and gets a
// copy of its environment.
// fds: which of the caller's files the new process gets as its first three. If it is
// 0, those are the caller's own first three. Returns 0 if out of memory. A caller
// that can be killed must hold a mutex.
fs_files_t *fs_files_create(const int fds[FD_FILES]);

// Close everything and free the table. Doesn't wait for the mutex, so the
// scheduler can call it for a process that was killed. Not while holding
// scheduler_lock.
void fs_files_destroy(fs_files_t *files);

// Open a file for the current process. Returns its number, or an error.
int fs_open(const char *path, unsigned int flags);

// Open KIND_SERIAL or KIND_NULL. Returns its number, or an error.
int fs_open_device(int kind, unsigned int flags);

// For the copy_fd system call
int fs_copy_fd(int fd, int to, int exact);

// Create a pipe for the current process. fds gets the number of the end to read
// from, and then the one to write to. Returns 0, or an error.
int fs_open_pipe(int fds[2]);

// Add a socket to the open files of the current process. Returns its number, or an error.
int fs_open_socket(struct socket *socket);

void fs_close(fs_file_t *file);

// These are only for files, not for pipes. The first two move file->offset.

// Read into the current process's memory. Returns the number of bytes, 0 at the end
// of the file, or an error.
long fs_read_open(fs_file_t *file, unsigned long user_buf, unsigned long size);

// Returns the number of bytes written, which can be less than size if the file gets
// too big, or an error.
long fs_write_open(fs_file_t *file, const void *data, unsigned long size);

int fs_resize_open(fs_file_t *file, unsigned long size);    // Returns 0, or an error
long fs_seek(fs_file_t *file, long offset, int from);       // For the seek system call

// For the read_folder system call. Moves file->offset.
long fs_read_folder(fs_file_t *file, unsigned long user_entries, unsigned long max);

// For path_info() and fd_info(). Returns 0, or an error.
int fs_info(const char *path, file_info_t *info);
void fs_open_info(fs_file_t *file, file_info_t *info);

int fs_set_time(const char *path, unsigned long us);        // Returns 0, or an error

// For the rename system call. Returns 0, or an error.
int fs_rename(const char *old_path, const char *new_path);

// Fill an array of dir_entry_t (syscall.h) in the current process's memory with
// what is in a folder. Returns how many entries it has, which can be more than
// max, or an error.
long fs_list(const char *path, unsigned long user_entries, unsigned long max);

// Delete a file or an empty folder. Returns 0, or an error.
int fs_remove(const char *path);

int fs_make_dir(const char *path);              // Returns 0, or an error

// Change the current directory of the current process. Returns 0, or an error.
int fs_change_dir(const char *path);

// Get the path of the current process's directory. path needs room for FS_PATH_MAX
// characters. Returns its length, ERR_TOO_BIG, or ERR_NOT_FOUND if the directory is gone.
// dir: the open folder to get it for instead, or 0
int fs_current_path(char *path, const fs_file_t *dir);

#endif // FS_H
