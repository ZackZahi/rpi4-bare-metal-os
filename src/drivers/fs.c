// fs.c - The filesystem: files in RAM (ramfs), and those on the SD card in /sd
//
// Tree structure: each directory has a linked list of children.
// File content is stored via kmalloc'd buffers.
// Nodes are allocated from a static pool (no fragmentation).
//
// Files on the card (fat.c) only have a node while they are in use: find_child()
// makes one when it finds a name on the card, and tidy() frees it. So the children
// of a directory on the card are not all that it has.
//
// fs_mutex protects the whole tree. The public functions at the end of the
// file lock it and call the static _locked ones, which do the work.
//
// When a process is killed, the scheduler closes its files, and it can't wait
// for a mutex. So a second lock, node_lock, protects what closing touches:
// whether a node is in use, how many times it is open, and how many processes
// have an open file. Lock order: fs_mutex, then node_lock.
//
// Every process has its own current directory, which counts as open.

#include "fs.h"
#include "uart.h"
#include "memory.h"
#include "sync.h"
#include "smp.h"
#include "syscall.h"
#include "vm.h"
#include "pipe.h"
#include "socket.h"
#include "timer.h"

_Static_assert(DIR_NAME_MAX == FS_NAME_MAX, "programs need room for a whole name");
_Static_assert(DIR_PATH_MAX == FS_PATH_MAX, "programs need room for a whole path");

static mutex_t fs_mutex = MUTEX_INIT;
static spinlock_t node_lock = SPINLOCK_INIT;

// ---- Node pool ----

static fs_node_t node_pool[FS_MAX_NODES];       // A node without a name is free

// When one of the functions that return a node returns 0, this says why: ERR_...
// fs_mutex protects it.
static int why;

static fs_node_t *root = 0;
static fs_node_t *card_root = 0;                // /sd, if there is a card
static int card_nodes;                          // How many nodes are for the card, without /sd

// Where a relative path starts. For the kernel's own tasks that is the root.
static fs_node_t *current_dir(void) {
    fs_files_t *files = get_current_task()->files;
    return files ? files->cwd : root;
}

// ---- String helpers ----

static int fs_strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return *(unsigned char *)a - *(unsigned char *)b;
}

static void fs_strcpy(char *dst, const char *src) {
    while (*src) *dst++ = *src++;
    *dst = '\0';
}

static void fs_strncpy(char *dst, const char *src, int n) {
    while (n > 0 && *src) { *dst++ = *src++; n--; }
    *dst = '\0';
}

// ---- Allocate a new node ----

static fs_node_t *alloc_node(const char *name, fs_node_type_t type) {
    static unsigned long last_id;
    fs_node_t *node = 0;
    unsigned long flags = spin_lock_irqsave(&node_lock);
    for (int i = 0; i < FS_MAX_NODES && !node; i++)
        if (node_pool[i].name[0] == '\0') node = &node_pool[i];
    if (node) {
        fs_strncpy(node->name, name, FS_NAME_MAX - 1);
        node->type = type;
        node->parent = 0;
        node->children = 0;
        node->next_sibling = 0;
        node->data = 0;
        node->size = 0;
        node->capacity = 0;
        node->opens = 0;
        node->on_card = 0;
        node->id = ++last_id;
        node->changed = clock_get();
    }
    spin_unlock_irqrestore(&node_lock, flags);

    if (!node) {
        uart_puts("[fs] ERROR: node pool full\n");
        why = ERR_NO_MEMORY;
    }
    return node;
}

// Free a node that is in no directory, unless someone has it open. Then
// closing it does this. The caller holds node_lock. For a file on the card,
// tidy() does it, because this can't wait for the card.
static void free_if_unused(fs_node_t *node) {
    if (node->parent || node->opens || node->on_card) return;
    kfree(node->data);
    node->data = 0;
    node->size = 0;
    node->capacity = 0;
    node->name[0] = '\0';
}

// A process no longer uses this file or directory. The caller holds node_lock.
static void release_node(fs_node_t *node) {
    node->opens--;
    free_if_unused(node);
}

// ---- Add child to directory ----

static void add_child(fs_node_t *dir, fs_node_t *child) {
    child->parent = dir;
    child->next_sibling = dir->children;
    dir->children = child;
}

// ---- Remove child from directory ----

// and free it if nobody has it open
static void remove_child(fs_node_t *dir, fs_node_t *child) {
    fs_node_t **pp = &dir->children;
    while (*pp) {
        if (*pp == child) {
            *pp = child->next_sibling;
            unsigned long flags = spin_lock_irqsave(&node_lock);
            child->next_sibling = 0;
            child->parent = 0;
            free_if_unused(child);
            spin_unlock_irqrestore(&node_lock, flags);
            return;
        }
        pp = &(*pp)->next_sibling;
    }
}

// ---- Files on the card ----

// Free the nodes that nobody uses. The caller holds fs_mutex.
static void tidy(void) {
    int again = card_root != 0;
    while (again) {
        again = 0;
        int left = card_nodes;
        for (int i = 0; i < FS_MAX_NODES && left > 0; i++) {
            fs_node_t *node = &node_pool[i];
            if (!node->on_card || node == card_root) continue;
            left--;
            // Closing a file takes no mutex, so it can happen right now
            unsigned long flags = spin_lock_irqsave(&node_lock);
            int unused = !node->opens && !node->children;
            fs_node_t *parent = node->parent;
            if (unused) {
                if (parent) {
                    fs_node_t **pp = &parent->children;
                    while (*pp != node) pp = &(*pp)->next_sibling;
                    *pp = node->next_sibling;
                }
                node->name[0] = '\0';
                node->on_card = 0;
                card_nodes--;
            }
            spin_unlock_irqrestore(&node_lock, flags);
            if (!unused) continue;
            if (parent) again = 1;      // Maybe it was the last one in there
            else        fat_free(node->card.first, node->card.size);    // Now it is deleted
        }
    }
}

// Get the node for something on the card, or make one
static fs_node_t *card_node(fs_node_t *dir, const fat_entry_t *entry) {
    for (fs_node_t *child = dir->children; child; child = child->next_sibling)
        if (child->card.sector == entry->file.sector && child->card.offset == entry->file.offset)
            return child;
    fs_node_t *node = alloc_node(entry->name, entry->is_dir ? FS_DIR : FS_FILE);
    if (!node) return 0;
    node->on_card = 1;
    card_nodes++;
    node->card = entry->file;
    add_child(dir, node);
    return node;
}

// ---- Create a file or directory ----

// The name must not exist yet. Returns 0 if it fails.
static fs_node_t *create_child(fs_node_t *dir, const char *name, fs_node_type_t type) {
    if (dir->on_card) {
        fat_entry_t entry;
        why = fat_create(&dir->card, name, type == FS_DIR, &entry);
        if (why != 0) return 0;
        return card_node(dir, &entry);
    }
    fs_node_t *node = alloc_node(name, type);
    if (node) add_child(dir, node);
    return node;
}

// ---- Find child by name in a directory ----

static fs_node_t *find_child(fs_node_t *dir, const char *name) {
    if (!dir || dir->type != FS_DIR) {
        why = ERR_NOT_FOLDER;
        return 0;
    }
    why = ERR_NOT_FOUND;
    if (dir->on_card) {
        fat_entry_t entry;
        int result = fat_find(&dir->card, name, &entry);
        if (result < 0) why = result;
        return result == 1 ? card_node(dir, &entry) : 0;
    }
    fs_node_t *child = dir->children;
    while (child) {
        if (fs_strcmp(child->name, name) == 0)
            return child;
        child = child->next_sibling;
    }
    return 0;
}

// ---- Path resolution ----

static fs_node_t *was_removed(void) {
    why = ERR_NOT_FOUND;
    return 0;
}

// Parse next component from path. Returns length, advances *path.
static int next_component(const char **path, char *comp, int maxlen) {
    while (**path == '/') (*path)++;  // Skip leading slashes
    if (**path == '\0') return 0;

    int len = 0;
    while (**path && **path != '/' && len < maxlen - 1) {
        comp[len++] = *(*path)++;
    }
    comp[len] = '\0';
    return len;
}

// Resolve parent directory of a path, and return the final component name.
// E.g. "/foo/bar/baz" → resolves to /foo/bar, basename = "baz"
static fs_node_t *resolve_parent(const char *path, char *basename) {
    // Determine starting point
    fs_node_t *cur;
    if (path[0] == '/') {
        cur = root;
        path++;
    } else {
        cur = current_dir();
    }

    // Walk all components except the last one
    char comp[FS_NAME_MAX];
    const char *remaining = path;

    // Find the last '/' to split parent/basename
    const char *last_slash = 0;
    for (const char *p = path; *p; p++) {
        if (*p == '/') last_slash = p;
    }

    if (!last_slash) {
        // No slash — basename is the whole thing, parent is cur
        fs_strncpy(basename, path, FS_NAME_MAX - 1);
        return cur->parent ? cur : was_removed();
    }

    // Walk to the parent directory
    while (remaining < last_slash) {
        int len = next_component(&remaining, comp, FS_NAME_MAX);
        if (len == 0) break;

        if (fs_strcmp(comp, ".") == 0) continue;
        if (fs_strcmp(comp, "..") == 0) {
            if (!cur->parent) return was_removed();
            cur = cur->parent;
            continue;
        }

        fs_node_t *child = find_child(cur, comp);
        if (!child) return 0;
        if (child->type != FS_DIR) {
            why = ERR_NOT_FOLDER;
            return 0;
        }
        cur = child;
    }
    if (!cur->parent) return was_removed();

    // Extract basename (after last slash)
    last_slash++;
    fs_strncpy(basename, last_slash, FS_NAME_MAX - 1);
    return cur;
}

// ---- Setup (before the scheduler starts, so no lock) ----

void fs_init(void) {
    for (int i = 0; i < FS_MAX_NODES; i++) {
        node_pool[i].name[0] = '\0';
        node_pool[i].type = FS_DIR;
        node_pool[i].parent = 0;
        node_pool[i].children = 0;
        node_pool[i].next_sibling = 0;
        node_pool[i].data = 0;
        node_pool[i].size = 0;
    }

    root = alloc_node("/", FS_DIR);
    root->parent = root;  // Root's parent is itself
}

// ---- Operations (the caller holds fs_mutex) ----

static fs_node_t *resolve_locked(const char *path) {
    if (!path || !path[0]) return current_dir();

    fs_node_t *cur;
    if (path[0] == '/') {
        cur = root;
        path++;
    } else {
        cur = current_dir();
    }

    char comp[FS_NAME_MAX];
    while (next_component(&path, comp, FS_NAME_MAX) > 0) {
        if (fs_strcmp(comp, ".") == 0) continue;
        if (fs_strcmp(comp, "..") == 0) {
            if (!cur->parent) return was_removed();
            cur = cur->parent;
            continue;
        }
        fs_node_t *child = find_child(cur, comp);
        if (!child) return 0;
        cur = child;
    }

    return cur;
}

static fs_node_t *mkdir_locked(const char *path) {
    char basename[FS_NAME_MAX];
    fs_node_t *parent = resolve_parent(path, basename);

    if (!parent || parent->type != FS_DIR) {
        uart_puts("mkdir: parent directory not found\n");
        return 0;
    }

    if (basename[0] == '\0') {
        uart_puts("mkdir: missing directory name\n");
        return 0;
    }

    if (find_child(parent, basename)) {
        uart_puts("mkdir: '");
        uart_puts(basename);
        uart_puts("' already exists\n");
        return 0;
    }

    return create_child(parent, basename, FS_DIR);
}

static fs_node_t *touch_locked(const char *path) {
    // If file already exists, just return it
    fs_node_t *existing = resolve_locked(path);
    if (existing) return existing;

    char basename[FS_NAME_MAX];
    fs_node_t *parent = resolve_parent(path, basename);

    if (!parent || parent->type != FS_DIR) {
        uart_puts("touch: parent directory not found\n");
        return 0;
    }

    if (basename[0] == '\0') {
        uart_puts("touch: missing filename\n");
        return 0;
    }

    return create_child(parent, basename, FS_FILE);
}

// Make a file empty. Returns 0, or an error.
static int truncate(fs_node_t *node) {
    if (node->on_card) return fat_truncate(&node->card);
    kfree(node->data);
    node->data = 0;
    node->size = 0;
    node->capacity = 0;
    node->changed = clock_get();
    return 0;
}

static fs_node_t *write_locked(const char *path, const void *data, unsigned long size) {
    fs_node_t *file = resolve_locked(path);
    if (file && file->type != FS_FILE) {
        uart_puts("write: not a file\n");
        return 0;
    }
    if (!file) {
        char basename[FS_NAME_MAX];
        fs_node_t *parent = resolve_parent(path, basename);
        if (parent && parent->on_card) file = touch_locked(path);
    }
    if (file && file->on_card) {
        if (truncate(file) != 0 || fat_write(&file->card, 0, data, size) != (long)size) {
            uart_puts("write: the card is full or broken\n");
            return 0;
        }
        return file;
    }
    if (size > FS_MAX_FILE) {
        uart_puts("write: file too big\n");
        return 0;
    }

    // Get the new memory first, so that the old content is still there if this
    // fails
    char *copy = 0;
    if (size > 0) {
        copy = kmalloc(size);
        if (!copy) {
            uart_puts("write: allocation failed\n");
            return 0;
        }
        memcpy(copy, data, size);
    }

    // Create file if it doesn't exist
    if (!file) {
        file = touch_locked(path);
        if (!file) {
            kfree(copy);
            return 0;
        }
    }

    kfree(file->data);
    file->data = copy;
    file->size = size;
    file->capacity = size;
    file->changed = clock_get();
    return file;
}

// The other functions cut a name that is too long, but a program should get an
// error, not another file than it asked for
static int check_path(const char *path) {
    int len = 0;
    if (!path[0]) return ERR_NOT_FOUND;
    for (; *path; path++) {
        len = *path == '/' ? 0 : len + 1;
        if (len >= FS_NAME_MAX) return ERR_NAME;
    }
    return 0;
}

// Find the folder in which to create something that isn't there yet, and the name that it
// gets. Returns 0 if that is impossible.
static fs_node_t *resolve_new(const char *path, char *basename) {
    fs_node_t *parent = resolve_parent(path, basename);
    if (parent && !basename[0]) {
        why = ERR_NAME;
        return 0;
    }
    return parent;
}

// The first number from `from` up that isn't in use, or an error
static int free_fd(int from) {
    fs_files_t *files = get_current_task()->files;
    for (int fd = from < FD_FILES ? FD_FILES : from; fd < FS_MAX_FDS; fd++)
        if (!files->file[fd]) return fd;
    return ERR_TOO_MANY_FILES;
}

// Put a new open file in the current process's table. The caller holds fs_mutex, so
// if the process is killed, it only ends when the table has it. Returns the number,
// or an error.
static int add_file(fs_node_t *node, pipe_t *pipe, unsigned int flags) {
    fs_files_t *files = get_current_task()->files;
    int fd = free_fd(FD_FILES);
    if (fd < 0) return fd;
    fs_file_t *file = kmalloc(sizeof(*file));
    if (!file) return ERR_NO_MEMORY;

    file->users = 1;
    file->node = node;
    file->pipe = pipe;
    file->socket = 0;
    file->device = KIND_SERIAL;
    file->offset = 0;
    file->flags = flags;
    if (node) {
        unsigned long irq = spin_lock_irqsave(&node_lock);
        node->opens++;
        spin_unlock_irqrestore(&node_lock, irq);
    }
    files->file[fd] = file;
    return fd;
}

static int open_pipe_locked(int fds[2]) {
    pipe_t *pipe = pipe_create();
    if (!pipe) return ERR_NO_MEMORY;
    fds[0] = add_file(0, pipe, OPEN_READ);
    fds[1] = fds[0] < 0 ? fds[0] : add_file(0, pipe, OPEN_WRITE);
    if (fds[1] >= 0) return 0;

    fs_files_t *files = get_current_task()->files;
    if (fds[0] >= 0) {
        fs_close(files->file[fds[0]]);
        files->file[fds[0]] = 0;
    } else {
        pipe_close(pipe, 0);
    }
    pipe_close(pipe, 1);        // Now both ends are closed, which frees it
    return fds[1];
}

static int open_locked(const char *path, unsigned int flags) {
    int error = check_path(path);
    if (error) return error;
    fs_node_t *node = resolve_locked(path);
    if (!node && why == ERR_NOT_FOUND && (flags & OPEN_CREATE)) {
        char basename[FS_NAME_MAX];
        fs_node_t *parent = resolve_new(path, basename);
        if (parent) node = create_child(parent, basename, FS_FILE);
    } else if (node && (flags & OPEN_NEW)) {
        return ERR_EXISTS;
    }
    if (!node) return why;
    if (flags & OPEN_FOLDER) return node->type == FS_DIR ? add_file(node, 0, flags) : ERR_NOT_FOLDER;
    if (node->type != FS_FILE) return ERR_IS_FOLDER;
    if (node->on_card && node->card.read_only && (flags & OPEN_WRITE)) return ERR_READ_ONLY;

    fs_files_t *files = get_current_task()->files;
    // A program that empties a file which it has open would lose what it was going to
    // read: "copy a.txt A.TXT" is the same file on the card
    if (flags & OPEN_TRUNCATE)
        for (int i = 0; i < FS_MAX_FDS; i++)
            if (files->file[i] && files->file[i]->node == node &&
                (files->file[i]->flags & OPEN_READ)) return ERR_IN_USE;

    int fd = add_file(node, 0, flags);
    if (fd >= 0 && (flags & OPEN_TRUNCATE) && (error = truncate(node)) != 0) {
        fs_file_t *file = files->file[fd];
        files->file[fd] = 0;
        fs_close(file);
        return error;
    }
    return fd;
}

static long read_card(fs_file_t *file, unsigned long user_buf, unsigned long size) {
    fat_file_t *card = &file->node->card;
    unsigned long done = 0;
    while (done < size && file->offset < card->size) {
        const unsigned char *data;
        long n = fat_read(card, file->offset, size - done, &data);
        long error = n < 0 ? n : vm_copy_to_user(user_buf + done, data, n);
        if (error) return done ? (long)done : error;
        file->offset += n;
        done += n;
    }
    return done;
}

static long write_card(fs_file_t *file, const void *data, unsigned long size) {
    fat_file_t *card = &file->node->card;
    unsigned long offset = (file->flags & OPEN_APPEND) ? card->size : file->offset;
    if (size == 0) return 0;
    if (offset >= 0xFFFFFFFFu) return ERR_TOO_BIG;
    // With seek(), or if someone else made the file shorter, we can be past its end
    while (card->size < offset) {
        long added = fat_write(card, card->size, 0, offset - card->size);
        if (added <= 0) return added ? added : ERR_TOO_BIG;
    }
    long written = fat_write(card, offset, data, size);
    if (written < 0) return written;
    if (written == 0) return ERR_TOO_BIG;
    file->offset = offset + written;
    return written;
}

static long read_open_locked(fs_file_t *file, unsigned long user_buf, unsigned long size) {
    fs_node_t *node = file->node;
    if (node->on_card) return read_card(file, user_buf, size);
    if (file->offset >= node->size) return 0;
    if (size > node->size - file->offset) size = node->size - file->offset;
    if (vm_copy_to_user(user_buf, node->data + file->offset, size) != 0) return ERR_ADDRESS;
    file->offset += size;
    return size;
}

// Make room for a file to grow. Twice what it had, so that a program that
// writes many small pieces doesn't have the whole file copied for each one.
static int reserve(fs_node_t *node, unsigned long needed) {
    if (needed <= node->capacity) return 1;
    unsigned long capacity = node->capacity * 2;
    if (capacity < 64) capacity = 64;
    if (capacity > FS_MAX_FILE) capacity = FS_MAX_FILE;
    if (capacity < needed) capacity = needed;

    char *data = kmalloc(capacity);
    if (!data && capacity > needed) {
        capacity = needed;
        data = kmalloc(capacity);
    }
    if (!data) return 0;
    memcpy(data, node->data, node->size);
    kfree(node->data);
    node->data = data;
    node->capacity = capacity;
    return 1;
}

static int resize_open_locked(fs_file_t *file, unsigned long size) {
    fs_node_t *node = file->node;
    if (node->on_card) {
        fat_file_t *card = &node->card;
        if (size > 0xFFFFFFFFu) return ERR_TOO_BIG;
        if (size < card->size) return fat_shrink(card, size);
        while (card->size < size) {
            long added = fat_write(card, card->size, 0, size - card->size);
            if (added <= 0) return added ? added : ERR_TOO_BIG;
        }
        return 0;
    }
    if (size > FS_MAX_FILE) return ERR_TOO_BIG;
    if (size > node->size) {
        if (!reserve(node, size)) return ERR_NO_MEMORY;
        memset(node->data + node->size, 0, size - node->size);
    }
    node->size = size;
    node->changed = clock_get();
    return 0;
}

static long write_open_locked(fs_file_t *file, const void *data, unsigned long size) {
    fs_node_t *node = file->node;
    if (node->on_card) return write_card(file, data, size);
    unsigned long offset = (file->flags & OPEN_APPEND) ? node->size : file->offset;
    if (size == 0) return 0;
    if (offset >= FS_MAX_FILE) return ERR_TOO_BIG;
    if (size > FS_MAX_FILE - offset) size = FS_MAX_FILE - offset;
    if (!reserve(node, offset + size)) return ERR_NO_MEMORY;

    // With seek(), or if someone else made the file shorter, we can be past its end. The gap must
    // not show what was in this memory before.
    if (node->size < offset) memset(node->data + node->size, 0, offset - node->size);
    memcpy(node->data + offset, data, size);
    node->changed = clock_get();
    file->offset = offset + size;
    if (file->offset > node->size) node->size = file->offset;
    return size;
}

static unsigned long node_id(const fs_node_t *node) {
    // On the card, where its entry is. No other file has its entry there, and it is the
    // same every time, also after the node was freed.
    return node->on_card ? node->card.sector * 16UL + node->card.offset / 32 : node->id;
}

static void fill_entry(dir_entry_t *entry, const fs_node_t *node) {
    memset(entry, 0, sizeof(*entry));       // The program shouldn't see old kernel memory
    fs_strcpy(entry->name, node->name);
    entry->size = node->size;
    entry->is_dir = node->type == FS_DIR;
    entry->changed = node->on_card ? node->card.changed * 1000000UL : node->changed;
    entry->id = node_id(node);
}

static void fill_card_entry(dir_entry_t *entry, const fat_entry_t *found) {
    memset(entry, 0, sizeof(*entry));
    fs_strcpy(entry->name, found->name);
    entry->size = found->file.size;
    entry->is_dir = found->is_dir;
    entry->changed = found->file.changed * 1000000UL;
    entry->id = found->file.sector * 16UL + found->file.offset / 32;
}

static long read_folder_locked(fs_file_t *file, unsigned long user_entries, unsigned long max) {
    fs_node_t *dir = file->node;
    unsigned long count = 0;
    if (!dir->parent) return 0;                 // It was deleted, so it is empty
    for (; count < max; count++) {
        dir_entry_t entry;
        unsigned long next;
        if (dir->on_card) {
            fat_entry_t found;
            unsigned int position = file->offset;
            int result = fat_next(&dir->card, &position, &found);
            if (result < 0) return result;
            if (result == 0) break;
            fill_card_entry(&entry, &found);
            next = position;
        } else {
            // In the order of their numbers. So if the program deletes files while it goes
            // through the folder, it doesn't miss any others.
            fs_node_t *first = 0;
            for (fs_node_t *node = dir->children; node; node = node->next_sibling)
                if (node->id >= file->offset && (!first || node->id < first->id)) first = node;
            if (!first) break;
            fill_entry(&entry, first);
            next = first->id + 1;
        }
        if (vm_copy_to_user(user_entries + count * sizeof(entry), &entry, sizeof(entry)) != 0)
            return ERR_ADDRESS;
        file->offset = next;
    }
    return count;
}

static long list_card(fs_node_t *dir, unsigned long user_entries, unsigned long max) {
    unsigned long count = 0;
    unsigned int position = 0;
    fat_entry_t found;
    int result;
    while ((result = fat_next(&dir->card, &position, &found)) > 0) {
        if (count++ >= max) continue;   // Only count the rest
        dir_entry_t entry;
        fill_card_entry(&entry, &found);
        if (vm_copy_to_user(user_entries + (count - 1) * sizeof(entry), &entry,
                            sizeof(entry)) != 0)
            return ERR_ADDRESS;
    }
    return result < 0 ? result : (long)count;
}

static long list_locked(const char *path, unsigned long user_entries, unsigned long max) {
    int error = check_path(path);
    if (error) return error;
    fs_node_t *dir = resolve_locked(path);
    if (!dir) return why;
    if (dir->type != FS_DIR) return ERR_NOT_FOLDER;
    if (dir->on_card) return list_card(dir, user_entries, max);

    unsigned long count = 0;
    for (fs_node_t *node = dir->children; node; node = node->next_sibling, count++) {
        if (count >= max) continue;     // Only count the rest
        dir_entry_t entry;
        fill_entry(&entry, node);
        if (vm_copy_to_user(user_entries + count * sizeof(entry), &entry, sizeof(entry)) != 0)
            return ERR_ADDRESS;
    }
    return count;
}

static int remove_locked(const char *path) {
    int error = check_path(path);
    if (error) return error;
    fs_node_t *node = resolve_locked(path);
    if (!node) return why;
    if (node == root || node == card_root) return ERR_NOT_ALLOWED;
    if (node->children) return ERR_NOT_EMPTY;
    if (!node->parent) return ERR_NOT_FOUND;    // Removed already, but we are still in it
    if (node->on_card) {
        fat_entry_t entry;
        unsigned int position = 0;
        if (node->card.read_only) return ERR_READ_ONLY;
        int found = node->type == FS_DIR ? fat_next(&node->card, &position, &entry) : 0;
        if (found != 0) return found < 0 ? found : ERR_NOT_EMPTY;
        if ((error = fat_remove(&node->parent->card, &node->card)) != 0) return error;
    }
    remove_child(node->parent, node);
    return 0;
}

static void fill_info(const fs_node_t *node, file_info_t *info) {
    info->kind = node->type == FS_DIR ? KIND_FOLDER : KIND_FILE;
    info->size = node->on_card ? node->card.size : node->size;
    info->changed = node->on_card ? node->card.changed * 1000000UL : node->changed;
    info->id = node_id(node);
    info->disk = node->on_card;
    info->read_only = node->on_card && node->card.read_only;
    info->flags = 0;
}

static int info_locked(const char *path, file_info_t *info) {
    int error = check_path(path);
    if (error) return error;
    const fs_node_t *node = resolve_locked(path);
    if (!node) return why;
    fill_info(node, info);
    return 0;
}

static int set_time_locked(const char *path, unsigned long us) {
    int error = check_path(path);
    if (error) return error;
    fs_node_t *node = resolve_locked(path);
    if (!node) return why;
    if (node->on_card) return fat_set_time(&node->card, us / 1000000);
    node->changed = us;
    return 0;
}

// Give a node another name and another folder in the tree
static void move_node(fs_node_t *node, fs_node_t *to, const char *name) {
    fs_node_t **pp = &node->parent->children;
    while (*pp != node) pp = &(*pp)->next_sibling;
    *pp = node->next_sibling;
    fs_strncpy(node->name, name, FS_NAME_MAX - 1);
    add_child(to, node);
}

static int rename_locked(const char *old_path, const char *new_path) {
    int error = check_path(old_path);
    if (!error) error = check_path(new_path);
    if (error) return error;
    fs_node_t *node = resolve_locked(old_path);
    if (!node) return why;
    if (!node->parent) return ERR_NOT_FOUND;    // Removed already, but we are still in it

    char name[FS_NAME_MAX];
    fs_node_t *to = resolve_new(new_path, name);
    if (!to) return why;
    if (fs_strcmp(name, ".") == 0 || fs_strcmp(name, "..") == 0) return ERR_NOT_ALLOWED;
    fs_node_t *target = find_child(to, name);
    if (!target && why != ERR_NOT_FOUND) return why;
    if (node == root || node == card_root || (target && target == card_root)) return ERR_NOT_ALLOWED;
    if (node->on_card != to->on_card) return ERR_OTHER_DISK;
    // Not into itself
    for (fs_node_t *dir = to; dir != root; dir = dir->parent)
        if (dir == node) return ERR_ARGUMENT;

    if (target == node) {
        if (fs_strcmp(node->name, name) == 0) return 0;
        // On the card, capitals make no difference, so the new name is in use: by this
        // file. Go there in two steps.
        static const char step[] = "RENAME~0.TMP";
        if (find_child(to, step)) return ERR_EXISTS;
        if (why != ERR_NOT_FOUND) return why;
        int is_dir = node->type == FS_DIR;
        error = fat_rename(&to->card, &node->card, is_dir, &to->card, step, 0);
        if (!error) error = fat_rename(&to->card, &node->card, is_dir, &to->card, name, 0);
        if (!error) move_node(node, to, name);
        return error;
    }
    if (target) {
        if (node->type != target->type)
            return target->type == FS_DIR ? ERR_IS_FOLDER : ERR_NOT_FOLDER;
        if (target->children) return ERR_NOT_EMPTY;
        if (target->on_card && target->type == FS_DIR) {
            fat_entry_t entry;
            unsigned int position = 0;
            int found = fat_next(&target->card, &position, &entry);
            if (found != 0) return found < 0 ? found : ERR_NOT_EMPTY;
        }
        // On the card, this name stays as it is
        if (target->on_card) fs_strcpy(name, target->name);
    }
    if (node->on_card) {
        error = fat_rename(&node->parent->card, &node->card, node->type == FS_DIR, &to->card, name,
                           target ? &target->card : 0);
        if (error) return error;
    }
    if (target) remove_child(to, target);
    move_node(node, to, name);
    return 0;
}

static int make_dir_locked(const char *path) {
    int error = check_path(path);
    if (error) return error;
    if (resolve_locked(path)) return ERR_EXISTS;        // Also for "." and ".."
    if (why != ERR_NOT_FOUND) return why;

    char basename[FS_NAME_MAX];
    fs_node_t *parent = resolve_new(path, basename);
    return parent && create_child(parent, basename, FS_DIR) ? 0 : why;
}

static int change_dir_locked(const char *path) {
    int error = check_path(path);
    if (error) return error;
    fs_node_t *dir = resolve_locked(path);
    if (!dir) return why;
    if (dir->type != FS_DIR) return ERR_NOT_FOLDER;

    fs_files_t *files = get_current_task()->files;
    unsigned long flags = spin_lock_irqsave(&node_lock);
    dir->opens++;               // First, because it can be the one we are in
    release_node(files->cwd);
    files->cwd = dir;
    spin_unlock_irqrestore(&node_lock, flags);
    return 0;
}

static int current_path_locked(char *path, fs_node_t *dir) {
    // From the last directory to the first, so fill it from the end
    char text[FS_PATH_MAX];
    int start = FS_PATH_MAX - 1;
    text[start] = '\0';
    for (; dir != root; dir = dir->parent) {
        if (!dir->parent) return ERR_NOT_FOUND; // It was removed
        int len = 0;
        while (dir->name[len]) len++;
        if (len + 1 > start) return ERR_TOO_BIG;
        start -= len;
        memcpy(&text[start], dir->name, len);
        text[--start] = '/';
    }
    if (text[start] == '\0') text[--start] = '/';       // The root itself
    fs_strcpy(path, &text[start]);
    return FS_PATH_MAX - 1 - start;
}

static long load_card(fat_file_t *file, void **data) {
    if (file->size == 0) return 0;
    if (file->size > FS_MAX_FILE) return ERR_TOO_BIG;
    unsigned char *copy = kmalloc(file->size);
    if (!copy) return ERR_NO_MEMORY;
    unsigned long done = 0;
    while (done < file->size) {
        const unsigned char *piece;
        long n = fat_read(file, done, file->size - done, &piece);
        if (n < 0) {
            kfree(copy);
            return n;
        }
        memcpy(copy + done, piece, n);
        done += n;
    }
    *data = copy;
    return done;
}

static long load_locked(const char *path, void **data) {
    *data = 0;
    int error = check_path(path);
    if (error) return error;
    fs_node_t *file = resolve_locked(path);
    if (!file) return why;
    if (file->type != FS_FILE) return ERR_IS_FOLDER;
    if (file->on_card) return load_card(&file->card, data);

    if (file->size == 0) return 0;
    *data = kmalloc(file->size);
    if (!*data) return ERR_NO_MEMORY;
    memcpy(*data, file->data, file->size);
    return file->size;
}

// ---- Public API ----

static void unlock(void) {
    tidy();
    mutex_unlock(&fs_mutex);
}

const char *fs_mount_card(void) {
    fat_file_t file;
    const char *error;
    mutex_lock(&fs_mutex);
    if (resolve_locked(FS_CARD_PATH)) {
        error = "there is something else at " FS_CARD_PATH;
    } else {
        error = fat_mount(&file);
        fs_node_t *node = error ? 0 : mkdir_locked(FS_CARD_PATH);
        if (node) {
            node->on_card = 1;
            node->card = file;
            node->opens = 1;            // So that it always stays
            card_root = node;
        } else if (!error) {
            error = "not enough memory";
        }
    }
    unlock();
    return error;
}

void fs_sync(void) {
    if (!card_root) return;
    mutex_lock(&fs_mutex);
    tidy();
    fat_sync();
    mutex_unlock(&fs_mutex);
}

int fs_card_space(disk_info_t *info) {
    mutex_lock(&fs_mutex);
    fat_space(&info->size, &info->free);
    unlock();
    return card_root ? 0 : ERR_CARD;
}

fs_node_t *fs_resolve(const char *path) {
    mutex_lock(&fs_mutex);
    fs_node_t *result = resolve_locked(path);
    unlock();
    return result;
}

fs_node_t *fs_mkdir(const char *path) {
    mutex_lock(&fs_mutex);
    fs_node_t *result = mkdir_locked(path);
    unlock();
    return result;
}

fs_node_t *fs_write(const char *path, const void *data, unsigned long size) {
    mutex_lock(&fs_mutex);
    fs_node_t *result = write_locked(path, data, size);
    unlock();
    return result;
}

long fs_load(const char *path, void **data) {
    mutex_lock(&fs_mutex);
    long result = load_locked(path, data);
    unlock();
    return result;
}

fs_files_t *fs_files_create(const int fds[FD_FILES]) {
    fs_files_t *files = kmalloc(sizeof(*files));
    if (!files) return 0;
    fs_files_t *own = get_current_task()->files;    // 0 for the kernel's own task

    files->environment = 0;
    files->environment_size = 0;
    if (own && own->environment) {
        files->environment = kmalloc(own->environment_size + 1);
        if (!files->environment) {
            kfree(files);
            return 0;
        }
        files->environment_size = own->environment_size;
        for (unsigned long i = 0; i < own->environment_size; i++)
            files->environment[i] = own->environment[i];
    }

    // The caller has all this open itself, so it can't go away meanwhile
    unsigned long flags = spin_lock_irqsave(&node_lock);
    for (int i = 0; i < FS_MAX_FDS; i++) {
        files->file[i] = own && i < FD_FILES ? own->file[fds ? fds[i] : i] : 0;
        if (files->file[i]) files->file[i]->users++;
    }
    files->cwd = current_dir();
    files->cwd->opens++;
    spin_unlock_irqrestore(&node_lock, flags);
    return files;
}

void fs_files_destroy(fs_files_t *files) {
    for (int i = 0; i < FS_MAX_FDS; i++)
        if (files->file[i]) fs_close(files->file[i]);
    unsigned long flags = spin_lock_irqsave(&node_lock);
    release_node(files->cwd);
    spin_unlock_irqrestore(&node_lock, flags);
    kfree(files->environment);
    kfree(files);
}

int fs_open(const char *path, unsigned int flags) {
    mutex_lock(&fs_mutex);
    int result = open_locked(path, flags);
    unlock();
    return result;
}

int fs_open_device(int kind, unsigned int flags) {
    mutex_lock(&fs_mutex);      // So that we aren't killed halfway
    int fd = add_file(0, 0, flags);
    if (fd >= 0) get_current_task()->files->file[fd]->device = kind;
    unlock();
    return fd;
}

int fs_open_socket(struct socket *socket) {
    mutex_lock(&fs_mutex);
    int fd = add_file(0, 0, OPEN_READ | OPEN_WRITE);
    if (fd >= 0) get_current_task()->files->file[fd]->socket = socket;
    unlock();
    return fd;
}

int fs_copy_fd(int fd, int to, int exact) {
    mutex_lock(&fs_mutex);      // For the same reason
    fs_files_t *files = get_current_task()->files;
    fs_file_t *file = files->file[fd];
    if (!exact) to = free_fd(to);
    if (to < 0 || to == fd) {
        // Too many files, or nothing to do
    } else if (!file && to >= FD_FILES) {
        // The serial port. Above 2, that needs an entry.
        fs_file_t *old = files->file[to];
        files->file[to] = 0;
        if (old) fs_close(old);
        int added = add_file(0, 0, OPEN_READ | OPEN_WRITE);
        if (added >= 0 && added != to) {
            files->file[to] = files->file[added];
            files->file[added] = 0;
        }
        if (added < 0) to = added;
    } else {
        unsigned long flags = spin_lock_irqsave(&node_lock);
        if (file) file->users++;
        fs_file_t *old = files->file[to];
        files->file[to] = file;
        spin_unlock_irqrestore(&node_lock, flags);
        if (old) fs_close(old);
    }
    unlock();
    return to;
}

int fs_open_pipe(int fds[2]) {
    // The mutex is only so that we aren't killed halfway
    mutex_lock(&fs_mutex);
    int result = open_pipe_locked(fds);
    unlock();
    return result;
}

void fs_close(fs_file_t *file) {
    unsigned long flags = spin_lock_irqsave(&node_lock);
    int last = --file->users == 0;
    if (last && file->node) release_node(file->node);
    spin_unlock_irqrestore(&node_lock, flags);
    if (!last) return;
    if (file->pipe) pipe_close(file->pipe, file->flags & OPEN_WRITE);
    if (file->socket) socket_close(file->socket);
    kfree(file);
}

long fs_read_open(fs_file_t *file, unsigned long user_buf, unsigned long size) {
    mutex_lock(&fs_mutex);
    long result = read_open_locked(file, user_buf, size);
    unlock();
    return result;
}

long fs_write_open(fs_file_t *file, const void *data, unsigned long size) {
    mutex_lock(&fs_mutex);
    long result = write_open_locked(file, data, size);
    unlock();
    return result;
}

int fs_resize_open(fs_file_t *file, unsigned long size) {
    mutex_lock(&fs_mutex);
    int result = resize_open_locked(file, size);
    unlock();
    return result;
}

long fs_seek(fs_file_t *file, long offset, int from) {
    mutex_lock(&fs_mutex);
    fs_node_t *node = file->node;
    long start = from == SEEK_FROM_START ? 0 : from == SEEK_FROM_HERE ? (long)file->offset :
                 node->on_card ? (long)node->card.size : (long)node->size;
    long result = ERR_ARGUMENT;
    // Far more than a file can have, so that adding them can't go wrong
    const long limit = 1L << 60;
    if (offset <= limit && offset >= -limit && start + offset >= 0 && start + offset <= limit)
        result = file->offset = start + offset;
    unlock();
    return result;
}

long fs_read_folder(fs_file_t *file, unsigned long user_entries, unsigned long max) {
    mutex_lock(&fs_mutex);
    long result = read_folder_locked(file, user_entries, max);
    unlock();
    return result;
}

int fs_info(const char *path, file_info_t *info) {
    mutex_lock(&fs_mutex);
    int result = info_locked(path, info);
    unlock();
    return result;
}

void fs_open_info(fs_file_t *file, file_info_t *info) {
    mutex_lock(&fs_mutex);
    fill_info(file->node, info);
    info->flags = file->flags;
    unlock();
}

int fs_set_time(const char *path, unsigned long us) {
    mutex_lock(&fs_mutex);
    int result = set_time_locked(path, us);
    unlock();
    return result;
}

int fs_rename(const char *old_path, const char *new_path) {
    mutex_lock(&fs_mutex);
    int result = rename_locked(old_path, new_path);
    unlock();
    return result;
}

long fs_list(const char *path, unsigned long user_entries, unsigned long max) {
    mutex_lock(&fs_mutex);
    long result = list_locked(path, user_entries, max);
    unlock();
    return result;
}

int fs_remove(const char *path) {
    mutex_lock(&fs_mutex);
    int result = remove_locked(path);
    unlock();
    return result;
}

int fs_make_dir(const char *path) {
    mutex_lock(&fs_mutex);
    int result = make_dir_locked(path);
    unlock();
    return result;
}

int fs_change_dir(const char *path) {
    mutex_lock(&fs_mutex);
    int result = change_dir_locked(path);
    unlock();
    return result;
}

int fs_current_path(char *path, const fs_file_t *dir) {
    mutex_lock(&fs_mutex);
    int result = current_path_locked(path, dir ? dir->node : current_dir());
    unlock();
    return result;
}
