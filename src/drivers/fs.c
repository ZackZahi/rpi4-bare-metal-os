// fs.c - In-memory filesystem (ramfs)
//
// Tree structure: each directory has a linked list of children.
// File content is stored via kmalloc'd buffers.
// Nodes are allocated from a static pool (no fragmentation).
//
// fs_mutex protects the whole tree. The public functions at the end of the
// file lock it and call the static _locked ones, which do the work.
//
// When a process is killed, the scheduler closes its files, and it can't wait
// for a mutex. So a second lock, node_lock, protects what closing touches:
// whether a node is in use, and how many times it is open. Lock order:
// fs_mutex, then node_lock.
//
// Every process has its own current directory, which counts as open. The shell
// has cwd below. That isn't counted: if it is removed, the shell moves up.

#include "fs.h"
#include "uart.h"
#include "memory.h"
#include "sync.h"
#include "smp.h"
#include "syscall.h"
#include "vm.h"

_Static_assert(DIR_NAME_MAX == FS_NAME_MAX, "programs need room for a whole name");
_Static_assert(DIR_PATH_MAX == FS_PATH_MAX, "programs need room for a whole path");

static mutex_t fs_mutex = MUTEX_INIT;
static spinlock_t node_lock = SPINLOCK_INIT;

// ---- Node pool ----

static fs_node_t node_pool[FS_MAX_NODES];       // A node without a name is free

static fs_node_t *root = 0;
static fs_node_t *cwd = 0;                      // The shell's current directory

// Where a relative path starts
static fs_node_t *current_dir(void) {
    fs_files_t *files = get_current_task()->files;
    return files ? files->cwd : cwd;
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

static void copy_bytes(void *dst, const void *src, unsigned long size) {
    unsigned char *d = dst;
    const unsigned char *s = src;
    while (size--) *d++ = *s++;
}

// ---- Allocate a new node ----

static fs_node_t *alloc_node(const char *name, fs_node_type_t type) {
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
    }
    spin_unlock_irqrestore(&node_lock, flags);

    if (!node)
        uart_puts("[fs] ERROR: node pool full\n");
    return node;
}

// Free a node that is in no directory, unless someone has it open. Then
// closing it does this. The caller holds node_lock.
static void free_if_unused(fs_node_t *node) {
    if (node->parent || node->opens) return;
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

// ---- Find child by name in a directory ----

static fs_node_t *find_child(fs_node_t *dir, const char *name) {
    if (!dir || dir->type != FS_DIR) return 0;
    fs_node_t *child = dir->children;
    while (child) {
        if (fs_strcmp(child->name, name) == 0)
            return child;
        child = child->next_sibling;
    }
    return 0;
}

// ---- Path resolution ----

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
        return cur->parent ? cur : 0;   // 0 if cur was removed
    }

    // Walk to the parent directory
    while (remaining < last_slash) {
        int len = next_component(&remaining, comp, FS_NAME_MAX);
        if (len == 0) break;

        if (fs_strcmp(comp, ".") == 0) continue;
        if (fs_strcmp(comp, "..") == 0) {
            if (!cur->parent) return 0;     // It was removed
            cur = cur->parent;
            continue;
        }

        fs_node_t *child = find_child(cur, comp);
        if (!child || child->type != FS_DIR) return 0;
        cur = child;
    }
    if (!cur->parent) return 0;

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
    cwd = root;
}

fs_node_t *fs_get_root(void) { return root; }
fs_node_t *fs_get_cwd(void)  { return cwd; }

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
            if (!cur->parent) return 0;     // It was removed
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

    fs_node_t *dir = alloc_node(basename, FS_DIR);
    if (!dir) return 0;
    add_child(parent, dir);
    return dir;
}

// Take an empty directory out of the tree
static void remove_dir(fs_node_t *dir) {
    // Move cwd to parent before removing
    if (dir == cwd) cwd = dir->parent;
    remove_child(dir->parent, dir);
}

static int rmdir_locked(const char *path) {
    fs_node_t *node = resolve_locked(path);
    if (!node) {
        uart_puts("rmdir: not found\n");
        return -1;
    }
    if (node->type != FS_DIR) {
        uart_puts("rmdir: not a directory\n");
        return -1;
    }
    if (node == root) {
        uart_puts("rmdir: cannot remove root\n");
        return -1;
    }
    if (node->children) {
        uart_puts("rmdir: directory not empty\n");
        return -1;
    }
    remove_dir(node);
    return 0;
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

    fs_node_t *file = alloc_node(basename, FS_FILE);
    if (!file) return 0;
    add_child(parent, file);
    return file;
}

static fs_node_t *write_locked(const char *path, const void *data, unsigned long size) {
    fs_node_t *file = resolve_locked(path);
    if (file && file->type != FS_FILE) {
        uart_puts("write: not a file\n");
        return 0;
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
        copy_bytes(copy, data, size);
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
    return file;
}

static long read_locked(const char *path, unsigned long offset, void *buf, unsigned long size) {
    fs_node_t *file = resolve_locked(path);
    if (!file) return FS_ERR_NOT_FOUND;
    if (file->type != FS_FILE) return FS_ERR_IS_DIR;

    if (offset >= file->size) return 0;
    if (size > file->size - offset) size = file->size - offset;
    copy_bytes(buf, file->data + offset, size);
    return size;
}

// The other functions cut a name that is too long, but a program should get an
// error, not another file than it asked for
static int names_fit(const char *path) {
    int len = 0;
    for (; *path; path++) {
        len = *path == '/' ? 0 : len + 1;
        if (len >= FS_NAME_MAX) return 0;
    }
    return 1;
}

static int open_locked(fs_file_t *file, const char *path, unsigned int flags) {
    if (!path[0] || !names_fit(path)) return -1;
    fs_node_t *node = resolve_locked(path);
    if (!node && (flags & OPEN_CREATE)) {
        char basename[FS_NAME_MAX];
        fs_node_t *parent = resolve_parent(path, basename);
        if (!parent || parent->type != FS_DIR || !basename[0]) return -1;
        node = alloc_node(basename, FS_FILE);
        if (node) add_child(parent, node);
    }
    if (!node || node->type != FS_FILE) return -1;

    if (flags & OPEN_TRUNCATE) {
        kfree(node->data);
        node->data = 0;
        node->size = 0;
        node->capacity = 0;
    }

    // Before fs_mutex is unlocked, because a killed process can end there: then
    // its table must already say that it has this file open
    unsigned long irq = spin_lock_irqsave(&node_lock);
    node->opens++;
    file->node = node;
    file->offset = 0;
    file->flags = flags;
    spin_unlock_irqrestore(&node_lock, irq);
    return 0;
}

static long read_open_locked(fs_file_t *file, void *buf, unsigned long size) {
    fs_node_t *node = file->node;
    if (file->offset >= node->size) return 0;
    if (size > node->size - file->offset) size = node->size - file->offset;
    copy_bytes(buf, node->data + file->offset, size);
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
    copy_bytes(data, node->data, node->size);
    kfree(node->data);
    node->data = data;
    node->capacity = capacity;
    return 1;
}

static long write_open_locked(fs_file_t *file, const void *data, unsigned long size) {
    fs_node_t *node = file->node;
    unsigned long offset = (file->flags & OPEN_APPEND) ? node->size : file->offset;
    if (size == 0) return 0;
    if (offset >= FS_MAX_FILE) return -1;
    if (size > FS_MAX_FILE - offset) size = FS_MAX_FILE - offset;
    if (!reserve(node, offset + size)) return -1;

    // If someone else made the file shorter, we are past its end. The gap must
    // not show what was in this memory before.
    while (node->size < offset) node->data[node->size++] = 0;
    copy_bytes(node->data + offset, data, size);
    file->offset = offset + size;
    if (file->offset > node->size) node->size = file->offset;
    return size;
}

static long list_locked(const char *path, unsigned long user_entries, unsigned long max) {
    if (!path[0] || !names_fit(path)) return -1;
    fs_node_t *dir = resolve_locked(path);
    if (!dir || dir->type != FS_DIR) return -1;

    unsigned long count = 0;
    for (fs_node_t *node = dir->children; node; node = node->next_sibling, count++) {
        if (count >= max) continue;     // Only count the rest
        // All zeroes first, so the program doesn't get to see old kernel memory
        dir_entry_t entry = { { 0 }, node->size, node->type == FS_DIR };
        fs_strcpy(entry.name, node->name);
        if (vm_copy_to_user(user_entries + count * sizeof(entry), &entry, sizeof(entry)) != 0)
            return -1;
    }
    return count;
}

static int remove_locked(const char *path) {
    if (!path[0] || !names_fit(path)) return -1;
    fs_node_t *node = resolve_locked(path);
    if (!node || node == root || node->children) return -1;
    if (!node->parent) return -1;       // Removed already, but we are still in it
    if (node->type == FS_DIR)
        remove_dir(node);
    else
        remove_child(node->parent, node);
    return 0;
}

static int make_dir_locked(const char *path) {
    if (!path[0] || !names_fit(path)) return -1;
    if (resolve_locked(path)) return -1;        // Also for "." and "..", which always exist

    char basename[FS_NAME_MAX];
    fs_node_t *parent = resolve_parent(path, basename);
    if (!parent || parent->type != FS_DIR || !basename[0]) return -1;
    fs_node_t *dir = alloc_node(basename, FS_DIR);
    if (!dir) return -1;
    add_child(parent, dir);
    return 0;
}

static int change_dir_locked(const char *path) {
    if (!path[0] || !names_fit(path)) return -1;
    fs_node_t *dir = resolve_locked(path);
    if (!dir || dir->type != FS_DIR) return -1;

    fs_files_t *files = get_current_task()->files;
    unsigned long flags = spin_lock_irqsave(&node_lock);
    dir->opens++;               // First, because it can be the one we are in
    release_node(files->cwd);
    files->cwd = dir;
    spin_unlock_irqrestore(&node_lock, flags);
    return 0;
}

static int current_path_locked(char *path) {
    // From the last directory to the first, so fill it from the end
    char text[FS_PATH_MAX];
    int start = FS_PATH_MAX - 1;
    text[start] = '\0';
    for (fs_node_t *dir = current_dir(); dir != root; dir = dir->parent) {
        if (!dir->parent) return -1;            // It was removed
        int len = 0;
        while (dir->name[len]) len++;
        if (len + 1 > start) return -1;
        start -= len;
        copy_bytes(&text[start], dir->name, len);
        text[--start] = '/';
    }
    if (text[start] == '\0') text[--start] = '/';       // The root itself
    fs_strcpy(path, &text[start]);
    return FS_PATH_MAX - 1 - start;
}

static long load_locked(const char *path, void **data) {
    *data = 0;
    if (!names_fit(path)) return FS_ERR_NOT_FOUND;
    fs_node_t *file = resolve_locked(path);
    if (!file) return FS_ERR_NOT_FOUND;
    if (file->type != FS_FILE) return FS_ERR_IS_DIR;

    if (file->size == 0) return 0;
    *data = kmalloc(file->size);
    if (!*data) return FS_ERR_NO_MEMORY;
    copy_bytes(*data, file->data, file->size);
    return file->size;
}

static int chdir_locked(const char *path) {
    fs_node_t *dir = resolve_locked(path);
    if (!dir) {
        uart_puts("cd: not found: ");
        uart_puts(path);
        uart_puts("\n");
        return -1;
    }
    if (dir->type != FS_DIR) {
        uart_puts("cd: not a directory: ");
        uart_puts(path);
        uart_puts("\n");
        return -1;
    }
    cwd = dir;
    return 0;
}

static int rm_locked(const char *path) {
    fs_node_t *node = resolve_locked(path);
    if (!node) {
        uart_puts("rm: not found\n");
        return -1;
    }
    if (node->type == FS_DIR) {
        uart_puts("rm: is a directory (use rmdir)\n");
        return -1;
    }
    if (node == root) {
        uart_puts("rm: cannot remove root\n");
        return -1;
    }
    remove_child(node->parent, node);
    return 0;
}

static void ls_locked(const char *path) {
    fs_node_t *dir;
    if (!path || path[0] == '\0')
        dir = cwd;
    else
        dir = resolve_locked(path);

    if (!dir) {
        uart_puts("ls: not found\n");
        return;
    }

    if (dir->type == FS_FILE) {
        // ls on a file: just show the file
        uart_puts(dir->name);
        uart_puts("  (");
        uart_put_dec(dir->size);
        uart_puts(" bytes)\n");
        return;
    }

    // List children
    fs_node_t *child = dir->children;
    if (!child) {
        uart_puts("(empty)\n");
        return;
    }

    while (child) {
        if (child->type == FS_DIR) {
            uart_puts("  ");
            uart_puts(child->name);
            uart_puts("/\n");
        } else {
            uart_puts("  ");
            uart_puts(child->name);
            uart_puts("  (");
            uart_put_dec(child->size);
            uart_puts(" bytes)\n");
        }
        child = child->next_sibling;
    }
}

static void get_path_locked(fs_node_t *node, char *buf, int bufsize) {
    if (!node || bufsize < 2) { buf[0] = '\0'; return; }

    // Build path by walking up to root
    // Stack of components (max depth ~16)
    const char *parts[16];
    int depth = 0;

    fs_node_t *cur = node;
    while (cur && cur != root && depth < 16) {
        parts[depth++] = cur->name;
        cur = cur->parent;
    }

    int pos = 0;
    buf[pos++] = '/';

    for (int i = depth - 1; i >= 0; i--) {
        const char *p = parts[i];
        while (*p && pos < bufsize - 2) {
            buf[pos++] = *p++;
        }
        if (i > 0 && pos < bufsize - 2) {
            buf[pos++] = '/';
        }
    }
    buf[pos] = '\0';
}

// ---- Public API ----

fs_node_t *fs_resolve(const char *path) {
    mutex_lock(&fs_mutex);
    fs_node_t *result = resolve_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

int fs_chdir(const char *path) {
    mutex_lock(&fs_mutex);
    int result = chdir_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

fs_node_t *fs_mkdir(const char *path) {
    mutex_lock(&fs_mutex);
    fs_node_t *result = mkdir_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

int fs_rmdir(const char *path) {
    mutex_lock(&fs_mutex);
    int result = rmdir_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

fs_node_t *fs_touch(const char *path) {
    mutex_lock(&fs_mutex);
    fs_node_t *result = touch_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

fs_node_t *fs_write(const char *path, const void *data, unsigned long size) {
    mutex_lock(&fs_mutex);
    fs_node_t *result = write_locked(path, data, size);
    mutex_unlock(&fs_mutex);
    return result;
}

long fs_read(const char *path, unsigned long offset, void *buf, unsigned long size) {
    mutex_lock(&fs_mutex);
    long result = read_locked(path, offset, buf, size);
    mutex_unlock(&fs_mutex);
    return result;
}

long fs_load(const char *path, void **data) {
    mutex_lock(&fs_mutex);
    long result = load_locked(path, data);
    mutex_unlock(&fs_mutex);
    return result;
}

int fs_rm(const char *path) {
    mutex_lock(&fs_mutex);
    int result = rm_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

fs_files_t *fs_files_create(void) {
    fs_files_t *files = kmalloc(sizeof(*files));
    if (!files) return 0;
    for (int i = 0; i < FS_MAX_OPEN; i++)
        files->file[i].node = 0;

    // With the mutex, because the shell's directory can be removed at any time
    mutex_lock(&fs_mutex);
    unsigned long flags = spin_lock_irqsave(&node_lock);
    files->cwd = current_dir();
    files->cwd->opens++;
    spin_unlock_irqrestore(&node_lock, flags);
    mutex_unlock(&fs_mutex);
    return files;
}

void fs_files_destroy(fs_files_t *files) {
    for (int i = 0; i < FS_MAX_OPEN; i++)
        if (files->file[i].node) fs_close(&files->file[i]);
    unsigned long flags = spin_lock_irqsave(&node_lock);
    release_node(files->cwd);
    spin_unlock_irqrestore(&node_lock, flags);
    kfree(files);
}

int fs_open(fs_file_t *file, const char *path, unsigned int flags) {
    mutex_lock(&fs_mutex);
    int result = open_locked(file, path, flags);
    mutex_unlock(&fs_mutex);
    return result;
}

void fs_close(fs_file_t *file) {
    unsigned long flags = spin_lock_irqsave(&node_lock);
    release_node(file->node);
    file->node = 0;
    spin_unlock_irqrestore(&node_lock, flags);
}

long fs_read_open(fs_file_t *file, void *buf, unsigned long size) {
    mutex_lock(&fs_mutex);
    long result = read_open_locked(file, buf, size);
    mutex_unlock(&fs_mutex);
    return result;
}

long fs_write_open(fs_file_t *file, const void *data, unsigned long size) {
    mutex_lock(&fs_mutex);
    long result = write_open_locked(file, data, size);
    mutex_unlock(&fs_mutex);
    return result;
}

long fs_list(const char *path, unsigned long user_entries, unsigned long max) {
    mutex_lock(&fs_mutex);
    long result = list_locked(path, user_entries, max);
    mutex_unlock(&fs_mutex);
    return result;
}

int fs_remove(const char *path) {
    mutex_lock(&fs_mutex);
    int result = remove_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

int fs_make_dir(const char *path) {
    mutex_lock(&fs_mutex);
    int result = make_dir_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

int fs_change_dir(const char *path) {
    mutex_lock(&fs_mutex);
    int result = change_dir_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

int fs_current_path(char *path) {
    mutex_lock(&fs_mutex);
    int result = current_path_locked(path);
    mutex_unlock(&fs_mutex);
    return result;
}

void fs_ls(const char *path) {
    mutex_lock(&fs_mutex);
    ls_locked(path);
    mutex_unlock(&fs_mutex);
}

void fs_get_path(fs_node_t *node, char *buf, int bufsize) {
    mutex_lock(&fs_mutex);
    get_path_locked(node, buf, bufsize);
    mutex_unlock(&fs_mutex);
}
