// syscall.c - The kernel's side of user mode: system calls and faults
//
// A system call runs on the process's own kernel stack (task->stack), with
// interrupts on. So it can sleep, be preempted or be killed, like any task.
//
// Nothing that comes from a program can be trusted. In particular, it can pass
// an address of kernel memory, which the kernel is able to read even though the
// program isn't. So never use a program's pointer directly: copy the data with
// vm_copy_from_user() and vm_copy_to_user(), which only accept the process's own
// memory.

#include "syscall.h"
#include "task.h"
#include "uart.h"
#include "vm.h"
#include "fs.h"
#include "console.h"
#include "memory.h"
#include "sync.h"
#include "timer.h"
#include "smp.h"
#include "pipe.h"
#include "screen.h"
#include "net.h"
#include "socket.h"

_Static_assert(SYSTEM_CORES == NUM_CORES, "programs need to see every core");

void user_mode_init_core(void) {
    // These have no guaranteed value at power-on. Zero means that user mode may
    // not use the timer registers or the performance counters. Trying stops the process.
    asm volatile("msr cntkctl_el1, xzr\n"
                 "msr pmuserenr_el0, xzr");

    // FPEN (bits 20 and 21): user mode may use floating point and SIMD, and the
    // scheduler may save those registers (fp.S)
    asm volatile("msr cpacr_el1, %0" :: "r"(3UL << 20));

    // UMA (bit 9) would let user mode turn off interrupts, and so keep the core
    unsigned long sctlr;
    asm volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    sctlr &= ~(1UL << 9);
    // DZE (bit 14): it may use the instruction that zeroes a whole cache line
    sctlr |= 1UL << 14;
    asm volatile("msr sctlr_el1, %0\n"
                 "isb" :: "r"(sctlr));
}

// "[hello 3] ", to start a line about the current process
static void put_process(void) {
    task_t *self = get_current_task();
    uart_puts("[");
    uart_puts(self->name);
    uart_puts(" ");
    uart_put_dec(self->id);
    uart_puts("] ");
}

// ---- System calls ----

static void sys_exit(int code) {
    // Nothing to say if the program that started this one will hear it, or if the
    // user sees it: the prompt is back
    if (process_has_parent() || (code == 0 && task_is_foreground()))
        process_exit(END_EXIT, code);

    uart_lock();
    put_process();
    uart_puts("exited with code ");
    if (code < 0) uart_putc('-');
    uart_put_dec(code < 0 ? -(long)code : code);
    uart_puts("\n");
    uart_unlock();
    process_exit(END_EXIT, code);
}

// Copy text, with the 0 at the end. Returns its size, ERR_TOO_BIG if it
// doesn't fit in max bytes, or ERR_ADDRESS if it isn't all in the program's memory.
static long copy_text(char *dst, unsigned long user_text, unsigned long max) {
    // Byte by byte, because the memory after the text may not be the program's
    for (unsigned long i = 0; i < max; i++) {
        if (vm_copy_from_user(&dst[i], user_text + i, 1) != 0) return ERR_ADDRESS;
        if (dst[i] == '\0') return i + 1;
    }
    return ERR_TOO_BIG;
}

// Copy a path. path needs room for FS_PATH_MAX characters. Returns 0, or an error.
static long copy_path(char *path, unsigned long user_path) {
    long size = copy_text(path, user_path, FS_PATH_MAX);
    return size >= 0 ? 0 : size == ERR_TOO_BIG ? ERR_NAME : size;
}

// The file that a program means by fd. 0 if it has none with that number. For the first
// three, that means the serial port.
static fs_file_t *get_file(unsigned long fd) {
    return fd < FS_MAX_FDS ? get_current_task()->files->file[fd] : 0;
}

static long sys_kind(unsigned long fd) {
    fs_file_t *file = get_file(fd);
    if (!file) return fd < FD_FILES ? KIND_SERIAL : ERR_NOT_OPEN;
    if (file->socket) return KIND_SOCKET;
    if (!file->node) return file->pipe ? KIND_PIPE : file->device;
    return file->node->type == FS_DIR ? KIND_FOLDER : KIND_FILE;
}

// Is this path one of the devices? They are in no folder. Returns KIND_..., or -1.
static int device_path(const char *path) {
    static const char *const paths[] = { PATH_NULL, PATH_SERIAL };
    static const int kinds[] = { KIND_NULL, KIND_SERIAL };
    for (int i = 0; i < 2; i++) {
        int n = 0;
        while (path[n] && path[n] == paths[i][n]) n++;
        if (path[n] == paths[i][n]) return kinds[i];
    }
    return -1;
}

static long sys_open(unsigned long user_path, unsigned long flags) {
    if (flags & ~(OPEN_READ | OPEN_WRITE | OPEN_CREATE | OPEN_TRUNCATE | OPEN_APPEND | OPEN_NEW |
                  OPEN_FOLDER))
        return ERR_ARGUMENT;
    if (!(flags & (OPEN_READ | OPEN_WRITE))) return ERR_ARGUMENT;
    if ((flags & OPEN_FOLDER) && flags != (OPEN_READ | OPEN_FOLDER)) return ERR_ARGUMENT;
    if (!(flags & OPEN_WRITE) && (flags & ~(OPEN_READ | OPEN_FOLDER))) return ERR_ARGUMENT;
    if ((flags & OPEN_NEW) && !(flags & OPEN_CREATE)) return ERR_ARGUMENT;

    char path[FS_PATH_MAX];
    long error = copy_path(path, user_path);
    if (error) return error;

    int device = device_path(path);
    if (device < 0) return fs_open(path, flags);
    if (flags & OPEN_FOLDER) return ERR_NOT_FOLDER;
    return flags & OPEN_NEW ? ERR_EXISTS : fs_open_device(device, flags);
}

static long sys_pipe(unsigned long user_fds) {
    // Try the address first, so there is nothing to undo later
    int fds[2] = { 0, 0 };
    if (vm_copy_to_user(user_fds, fds, sizeof(fds)) != 0) return ERR_ADDRESS;
    int error = fs_open_pipe(fds);
    if (error) return error;
    return vm_copy_to_user(user_fds, fds, sizeof(fds));
}

static long sys_close(unsigned long fd) {
    fs_file_t *file = get_file(fd);
    if (fd < FD_FILES) return ERR_NOT_ALLOWED;
    if (!file) return ERR_NOT_OPEN;
    // First, or it would be closed twice if we are killed in between
    unsigned long flags = irq_save();
    get_current_task()->files->file[fd] = 0;
    fs_close(file);
    irq_restore(flags);
    fs_sync();
    return 0;
}

// Programs that don't know that it is a socket expect to wait. Calls one of the two functions until it has
// done something. Memory for what we send can come back without an event, so look again sometimes.
static long wait_for_socket(socket_t *socket, int writing, unsigned long buf, unsigned long size) {
    while (1) {
        unsigned int seen = io_event.count;
        receive_info_t info = { 0, 0, 0 };
        long result = writing ? socket_send(socket, buf, size, 0)
                              : socket_receive(socket, buf, size, &info);
        if (result != ERR_WAIT) return result;
        event_wait(&io_event, seen, 100);
    }
}

static long sys_read(unsigned long fd, unsigned long buf, unsigned long size) {
    fs_file_t *file = get_file(fd);
    if (file ? !(file->flags & OPEN_READ) : fd != FD_KEYBOARD) return ERR_NOT_OPEN;
    long kind = sys_kind(fd);
    if (kind == KIND_SERIAL) return task_is_foreground() ? console_read(buf, size) : ERR_KEYBOARD;
    if (kind == KIND_FOLDER) return ERR_IS_FOLDER;
    if (size == 0 || kind == KIND_NULL) return 0;
    if (kind == KIND_SOCKET) return wait_for_socket(file->socket, 0, buf, size);
    if (!file->pipe) return fs_read_open(file, buf, size);

    char piece[PIPE_PIECE];
    long n = pipe_read(file->pipe, piece, size < sizeof(piece) ? size : sizeof(piece));
    return vm_copy_to_user(buf, piece, n) == 0 ? n : ERR_ADDRESS;
}

static void print_piece(const char *piece, unsigned long n) {
    int raw = get_current_task()->raw_output;
    uart_lock();
    for (unsigned long i = 0; i < n; i++) {
        if (piece[i] == '\n' && !raw) uart_putc('\r');
        uart_putc(piece[i]);
    }
    uart_unlock();
}

static long sys_write(unsigned long fd, unsigned long buf, unsigned long size) {
    fs_file_t *file = get_file(fd);
    if (file ? !(file->flags & OPEN_WRITE) : fd != FD_OUTPUT && fd != FD_ERRORS)
        return ERR_NOT_OPEN;
    long kind = sys_kind(fd);

    // Small pieces for the serial port, because interrupts are off while
    // uart_lock() is held. A piece is printed whole, so a short line can't get
    // mixed with others.
    char piece[PIPE_PIECE];
    unsigned long max = kind == KIND_SERIAL ? 128 : sizeof(piece);
    unsigned long done = 0;
    while (done < size) {
        unsigned long n = size - done;
        if (n > max) n = max;
        long result = vm_copy_from_user(piece, buf + done, n);
        if (result == 0) {
            if (kind == KIND_SERIAL)    print_piece(piece, n);
            else if (kind == KIND_PIPE) result = pipe_write(file->pipe, piece, n);
            else if (kind == KIND_FILE) result = fs_write_open(file, piece, n);
            else if (kind == KIND_SOCKET) result = wait_for_socket(file->socket, 1, buf + done, size - done);
        }
        // If a part was written, that is the result. The next call will give the error.
        if (result < 0) return done ? (long)done : result;
        done += result > 0 ? (unsigned long)result : n;
    }
    return done;
}

// Copy the arguments for a new program into buffer, which has PROCESS_ARGS_MAX
// bytes: first the pointers, then the text. Returns argc, or an error.
static int copy_args(char *buffer, unsigned long user_argv) {
    unsigned long *pointers = (unsigned long *)buffer;
    unsigned long max = PROCESS_ARGS_MAX / sizeof(*pointers);
    unsigned long argc = 0;
    while (1) {
        if (argc == max) return ERR_TOO_BIG;
        if (vm_copy_from_user(&pointers[argc], user_argv + argc * sizeof(*pointers),
                              sizeof(*pointers)) != 0)
            return ERR_ADDRESS;
        if (pointers[argc] == 0) break;
        argc++;
    }

    unsigned long used = (argc + 1) * sizeof(*pointers);
    for (unsigned long i = 0; i < argc; i++) {
        long size = copy_text(buffer + used, pointers[i], PROCESS_ARGS_MAX - used);
        if (size < 0) return size;
        pointers[i] = (unsigned long)(buffer + used);   // Was the program's address
        used += size;
    }
    return argc;
}

// A process can be killed at any moment, and then nobody would free the memory
// that a half-started program has. But one that has a mutex locked only dies when
// it unlocks it. So this one is for that, not to keep others out.
static mutex_t spawn_mutex = MUTEX_INIT;

static long sys_spawn(unsigned long user_path, unsigned long user_argv, unsigned long flags,
                      unsigned long user_fds) {
    if (flags & ~(SPAWN_KEYBOARD | SPAWN_SURVIVE | SPAWN_FILES | SPAWN_JOIN)) return ERR_ARGUMENT;
    if ((flags & (SPAWN_SURVIVE | SPAWN_JOIN)) && !(flags & SPAWN_KEYBOARD)) return ERR_ARGUMENT;
    int fds[FD_FILES] = { FD_KEYBOARD, FD_OUTPUT, FD_ERRORS };
    if (flags & SPAWN_FILES) {
        if (vm_copy_from_user(fds, user_fds, sizeof(fds)) != 0) return ERR_ADDRESS;
        for (int i = 0; i < FD_FILES; i++)
            if (fds[i] < 0 || sys_kind(fds[i]) < 0) return ERR_NOT_OPEN;
    }
    char path[FS_PATH_MAX];
    long error = copy_path(path, user_path);
    if (error) return error;

    mutex_lock(&spawn_mutex);
    char *args = kmalloc(PROCESS_ARGS_MAX);
    long id = args ? copy_args(args, user_argv) : ERR_NO_MEMORY;
    if (id == 0) {
        id = ERR_ARGUMENT;      // There must be a name
    } else if (id > 0) {
        const char *text;       // The program only gets the number
        id = process_create(path, id, (const char *const *)args, flags, fds, &text);
    }
    kfree(args);
    mutex_unlock(&spawn_mutex);
    return id;
}

static long sys_set_environment(unsigned long user_text, unsigned long size) {
    if (size > ENVIRONMENT_MAX) return ERR_TOO_BIG;
    fs_files_t *files = get_current_task()->files;
    mutex_lock(&spawn_mutex);
    long result = ERR_NO_MEMORY;
    char *text = kmalloc(size + 1);     // It can't give 0 bytes
    if (text) result = vm_copy_from_user(text, user_text, size) == 0 ? 0 : ERR_ADDRESS;
    if (result == 0) {
        char *old = files->environment;
        files->environment = text;
        files->environment_size = size;
        text = old;
    }
    kfree(text);
    mutex_unlock(&spawn_mutex);
    return result;
}

static long sys_get_environment(unsigned long buf, unsigned long size) {
    fs_files_t *files = get_current_task()->files;
    if (!files->environment) return ERR_NOT_FOUND;
    if (size > files->environment_size) size = files->environment_size;
    if (size && vm_copy_to_user(buf, files->environment, size) != 0) return ERR_ADDRESS;
    return files->environment_size;
}

static long sys_wait(unsigned long id, unsigned long user_end, unsigned long flags) {
    if (flags & ~WAIT_NOTHING) return ERR_ARGUMENT;
    // Try the address first: after waiting, the result can't be asked for again
    process_end_t end = { 0, 0 };
    if (vm_copy_to_user(user_end, &end, sizeof(end)) != 0) return ERR_ADDRESS;

    int result = process_wait(id, &end, !(flags & WAIT_NOTHING));
    if (result > 0) vm_copy_to_user(user_end, &end, sizeof(end));
    return result;
}

static long sys_list(unsigned long user_path, unsigned long user_entries, unsigned long max) {
    char path[FS_PATH_MAX];
    long error = copy_path(path, user_path);
    if (error) return error;
    return fs_list(path, user_entries, max);
}

static long sys_remove(unsigned long user_path) {
    char path[FS_PATH_MAX];
    long error = copy_path(path, user_path);
    if (error) return error;
    return fs_remove(path);
}

static long sys_make_dir(unsigned long user_path) {
    char path[FS_PATH_MAX];
    long error = copy_path(path, user_path);
    if (error) return error;
    return fs_make_dir(path);
}

static long sys_change_dir(unsigned long user_path) {
    char path[FS_PATH_MAX];
    long error = copy_path(path, user_path);
    if (error) return error;
    return fs_change_dir(path);
}

static long sys_get_dir(unsigned long buf, unsigned long size, unsigned long fd) {
    char path[FS_PATH_MAX];
    if (fd != 0 && sys_kind(fd) != KIND_FOLDER) return ERR_NOT_FOLDER;
    long length = fs_current_path(path, fd != 0 ? get_file(fd) : 0);
    if (length < 0) return length;
    if ((unsigned long)length >= size) return ERR_TOO_BIG;
    return vm_copy_to_user(buf, path, length + 1) == 0 ? length : ERR_ADDRESS;
}

static long sys_list_tasks(unsigned long user_tasks, unsigned long max) {
    task_info_t tasks[MAX_TASKS];
    unsigned long count = task_list(tasks);
    unsigned long n = count < max ? count : max;
    // With max = 0 the program only wants the number, and gives no address
    if (n > 0 && vm_copy_to_user(user_tasks, tasks, n * sizeof(tasks[0])) != 0)
        return ERR_ADDRESS;
    return count;
}

static long sys_kill(unsigned long id) {
    // An ID has 32 bits. Without this, the rest would be ignored.
    if (id > 0xFFFFFFFF) return ERR_NO_TASK;
    return task_kill(id);
}

static long sys_catch_ctrl_c(unsigned long on) {
    if (on > 1) return ERR_ARGUMENT;
    process_catch_ctrl_c(on);
    return 0;
}

static long sys_on_ctrl_c(unsigned long function) {
    // A wrong address does no harm: the process gets a fault when it goes there
    process_on_ctrl_c(function);
    return 0;
}

static long sys_read_key(unsigned long flags) {
    if (flags > KEY_ONLY_CTRL_C) return ERR_ARGUMENT;
    if (!task_is_foreground()) return ERR_KEYBOARD;
    if (flags == KEY_ONLY_CTRL_C) {
        unsigned long irq = sched_lock("read_key");
        int pressed = uart_take_ctrl_c();
        spin_unlock_irqrestore(&scheduler_lock, irq);
        return pressed ? KEY_CTRL_C : KEY_NONE;
    }
    if (flags != KEY_NOWAIT) return uart_getc();
    int key = uart_getc_nonblock();
    return key < 0 ? KEY_NONE : key;
}

static long sys_heap(unsigned long size) {
    vm_space_t *space = get_current_task()->space;
    if (size > PROCESS_END - PROCESS_BASE) return ERR_NO_MEMORY;
    // If a big program has just ended, its memory may be on its way
    while (vm_resize_heap(space, (size + PAGE_SIZE - 1) / PAGE_SIZE) != 0)
        if (!cleaner_wait()) return ERR_NO_MEMORY;
    return space->heap;
}

static long sys_info(unsigned long user_info) {
    cleaner_wait();         // Or the memory of a program that has ended could still count
    // Every field gets a value, or the program would see old kernel memory
    system_info_t info;
    info.uptime = timer_get_us();
    info.timer_hz = timer_get_frequency();
    info.page_size = PAGE_SIZE;
    info.pages = memory_get_total_pages();
    info.pages_free = memory_get_free_pages();
    info.max_tasks = MAX_TASKS;
    for (int i = 0; i < NUM_CORES; i++) {
        core_info_t *core = smp_get_core_info(i);
        info.core[i].online = core->online;
        info.core[i].ticks = core->ticks;
        info.core[i].switches = core->tasks_run;
    }
    return vm_copy_to_user(user_info, &info, sizeof(info));
}

static long sys_disk(unsigned long user_info) {
    disk_info_t info;
    int error = fs_card_space(&info);
    if (error) return error;
    return vm_copy_to_user(user_info, &info, sizeof(info));
}

static long sys_network_info(unsigned long user_info) {
    network_info_t info;
    int error = net_get_info(&info);
    if (error) return error;
    return vm_copy_to_user(user_info, &info, sizeof(info));
}

static long sys_screen(unsigned long user_info) {
    screen_info_t info;
    int error = screen_get_info(&info);
    if (error) return error;
    return vm_copy_to_user(user_info, &info, sizeof(info));
}

static long sys_draw(unsigned long user_area) {
    if (user_area == 0) {
        screen_release(get_current_task()->id);
        return 0;
    }
    if (!task_is_foreground()) return ERR_KEYBOARD;
    screen_area_t area;
    if (vm_copy_from_user(&area, user_area, sizeof(area)) != 0) return ERR_ADDRESS;
    return screen_draw(&area);
}

// ---- More about files ----

static long sys_seek(unsigned long fd, long offset, unsigned long from) {
    long kind = sys_kind(fd);
    if (kind < 0) return kind;
    if (kind == KIND_NULL) return 0;
    if (kind != KIND_FILE && kind != KIND_FOLDER) return ERR_NO_POSITION;
    if (from > SEEK_FROM_END) return ERR_ARGUMENT;
    return fs_seek(get_file(fd), offset, from);
}

static void device_info(int kind, file_info_t *info) {
    memset(info, 0, sizeof(*info));
    info->kind = kind;
    info->id = kind;            // No file has such a low one and disk 2
    info->disk = 2;
}

static long sys_path_info(unsigned long user_path, unsigned long user_info) {
    char path[FS_PATH_MAX];
    long error = copy_path(path, user_path);
    if (error) return error;
    file_info_t info;
    int device = device_path(path);
    if (device >= 0) device_info(device, &info);
    else if ((error = fs_info(path, &info)) != 0) return error;
    return vm_copy_to_user(user_info, &info, sizeof(info));
}

static long sys_fd_info(unsigned long fd, unsigned long user_info) {
    long kind = sys_kind(fd);
    if (kind < 0) return kind;
    fs_file_t *file = get_file(fd);
    file_info_t info;
    if (kind == KIND_FILE || kind == KIND_FOLDER) {
        fs_open_info(file, &info);
    } else {
        device_info(kind, &info);
        info.flags = file ? file->flags : fd == FD_KEYBOARD ? OPEN_READ : OPEN_WRITE;
    }
    return vm_copy_to_user(user_info, &info, sizeof(info));
}

static long sys_rename(unsigned long user_old, unsigned long user_new) {
    char old_path[FS_PATH_MAX], new_path[FS_PATH_MAX];
    long error = copy_path(old_path, user_old);
    if (!error) error = copy_path(new_path, user_new);
    if (error) return error;
    return fs_rename(old_path, new_path);
}

static long sys_resize_file(unsigned long fd, unsigned long size) {
    if (sys_kind(fd) < 0) return ERR_NOT_OPEN;
    if (sys_kind(fd) != KIND_FILE) return ERR_ARGUMENT;
    fs_file_t *file = get_file(fd);
    return file->flags & OPEN_WRITE ? fs_resize_open(file, size) : ERR_NOT_OPEN;
}

static long sys_set_file_time(unsigned long user_path, unsigned long us) {
    char path[FS_PATH_MAX];
    long error = copy_path(path, user_path);
    if (error) return error;
    return fs_set_time(path, us);
}

static long sys_copy_fd(unsigned long fd, unsigned long to, unsigned long exact) {
    if (sys_kind(fd) < 0) return ERR_NOT_OPEN;
    if (to >= FS_MAX_FDS || exact > 1) return ERR_ARGUMENT;
    return fs_copy_fd(fd, to, exact);
}

static long sys_read_folder(unsigned long fd, unsigned long user_entries, unsigned long max) {
    long kind = sys_kind(fd);
    if (kind != KIND_FOLDER) return kind < 0 ? kind : ERR_NOT_FOLDER;
    return fs_read_folder(get_file(fd), user_entries, max);
}

static long sys_ready(unsigned long fd) {
    long kind = sys_kind(fd);
    if (kind < 0) return kind;
    if (kind == KIND_PIPE) {
        fs_file_t *file = get_file(fd);
        return pipe_ready(file->pipe, (file->flags & OPEN_WRITE) != 0);
    }
    if (kind == KIND_SOCKET) return socket_ready(get_file(fd)->socket);
    if (kind == KIND_SERIAL)
        return READY_WRITE | (task_is_foreground() && console_ready() ? READY_READ : 0);
    return READY_READ | READY_WRITE;
}

// ---- Sockets ----

// All calls for one socket. a to c are the arguments after fd.
static long sys_for_socket(unsigned long number, unsigned long fd, unsigned long a, unsigned long b,
                           unsigned long c) {
    long kind = sys_kind(fd);
    if (kind != KIND_SOCKET) return kind < 0 ? kind : ERR_NOT_SOCKET;
    socket_t *socket = get_file(fd)->socket;
    // An address has 48 bits
    unsigned long address = number == SYS_SEND ? c : number == SYS_BIND || number == SYS_CONNECT ? a : 0;
    if (address >> 48) return ERR_ARGUMENT;
    receive_info_t receive_info;
    socket_info_t info;
    long result;
    switch (number) {
        case SYS_BIND:    return socket_bind(socket, address);
        case SYS_CONNECT: return socket_connect(socket, address);
        case SYS_LISTEN:  return socket_listen(socket, a);
        case SYS_ACCEPT:  return socket_accept(socket);
        case SYS_SEND:    return socket_send(socket, a, b, address);
        case SYS_RECEIVE:
            if (vm_copy_from_user(&receive_info, c, sizeof(receive_info)) != 0) return ERR_ADDRESS;
            if (receive_info.flags & ~RECEIVE_PEEK) return ERR_ARGUMENT;
            receive_info.from = receive_info.size = 0;
            result = socket_receive(socket, a, b, &receive_info);
            if (result >= 0 && vm_copy_to_user(c, &receive_info, sizeof(receive_info)) != 0)
                return ERR_ADDRESS;
            return result;
        case SYS_SOCKINFO:
            result = socket_get_info(socket, &info);
            return result ? result : vm_copy_to_user(a, &info, sizeof(info));
        default:          return socket_option(socket, a, b);
    }
}

static long sys_wait_change(unsigned long seen, unsigned long ms) {
    unsigned int count = io_event.count;
    const unsigned int positive = 0x7FFFFFFF;
    if (ms > 3600000) ms = 3600000;     // A program can call it again
    if ((count & positive) == seen) event_wait(&io_event, count, ms);
    return io_event.count & positive;
}

// ---- Time and memory ----

static long sys_clock(unsigned long which) {
    switch (which) {
        case CLOCK_DATE:    return clock_get();
        case CLOCK_UPTIME:  return timer_get_us();
        case CLOCK_PROGRAM: return process_time_us();
        default:            return ERR_ARGUMENT;
    }
}

static long sys_set_clock(unsigned long us) {
    if (us > 1UL << 62) return ERR_ARGUMENT;
    clock_set(us);
    return 0;
}

static long sys_map(unsigned long size) {
    if (size == 0) return ERR_ARGUMENT;
    if (size > PROCESS_END - MAPS_BASE) return ERR_NO_MEMORY;
    unsigned long addr;
    while ((addr = vm_map(get_current_task()->space, (size + PAGE_SIZE - 1) / PAGE_SIZE)) == 0)
        if (!cleaner_wait()) return ERR_NO_MEMORY;
    return addr;
}

static long sys_unmap(unsigned long addr, unsigned long size) {
    if (size > PROCESS_END - MAPS_BASE) return ERR_ADDRESS;
    return vm_unmap(get_current_task()->space, addr, (size + PAGE_SIZE - 1) / PAGE_SIZE);
}

static long sys_raw_output(unsigned long on) {
    if (on > 1) return ERR_ARGUMENT;
    get_current_task()->raw_output = on;
    return 0;
}

static long sys_text_size(unsigned long rows, unsigned long columns) {
    return task_is_foreground() ? screen_set_text_size(rows, columns) : ERR_KEYBOARD;
}

static long do_syscall(unsigned long number, unsigned long a, unsigned long b, unsigned long c,
                       unsigned long d) {
    switch (number) {
        case SYS_EXIT:   sys_exit(a); return 0;     // Never gets to the return
        case SYS_WRITE:  return sys_write(a, b, c);
        case SYS_SLEEP:  task_sleep(a); return 0;
        case SYS_GETPID: return get_current_task()->id;
        case SYS_YIELD:  task_yield(); return 0;
        case SYS_OPEN:   return sys_open(a, b);
        case SYS_CLOSE:  return sys_close(a);
        case SYS_READ:   return sys_read(a, b, c);
        case SYS_READKEY: return sys_read_key(a);
        case SYS_SPAWN:  return sys_spawn(a, b, c, d);
        case SYS_WAIT:   return sys_wait(a, b, c);
        case SYS_LIST:   return sys_list(a, b, c);
        case SYS_REMOVE: return sys_remove(a);
        case SYS_MAKEDIR: return sys_make_dir(a);
        case SYS_CHDIR:  return sys_change_dir(a);
        case SYS_GETDIR: return sys_get_dir(a, b, c);
        case SYS_TASKS:  return sys_list_tasks(a, b);
        case SYS_KILL:   return sys_kill(a);
        case SYS_CATCH:  return sys_catch_ctrl_c(a);
        case SYS_INFO:   return sys_info(a);
        case SYS_PIPE:   return sys_pipe(a);
        case SYS_KIND:   return sys_kind(a);
        case SYS_DISK:   return sys_disk(a);
        case SYS_HEAP:   return sys_heap(a);
        case SYS_SCREEN: return sys_screen(a);
        case SYS_DRAW:   return sys_draw(a);
        case SYS_SEEK:   return sys_seek(a, b, c);
        case SYS_PATHINFO: return sys_path_info(a, b);
        case SYS_FDINFO: return sys_fd_info(a, b);
        case SYS_RENAME: return sys_rename(a, b);
        case SYS_RESIZE: return sys_resize_file(a, b);
        case SYS_SETTIME: return sys_set_file_time(a, b);
        case SYS_COPYFD: return sys_copy_fd(a, b, c);
        case SYS_READDIR: return sys_read_folder(a, b, c);
        case SYS_CLOCK:  return sys_clock(a);
        case SYS_SETCLOCK: return sys_set_clock(a);
        case SYS_MAP:    return sys_map(a);
        case SYS_UNMAP:  return sys_unmap(a, b);
        case SYS_READY:  return sys_ready(a);
        case SYS_RAWOUT: return sys_raw_output(a);
        case SYS_TEXTSIZE: return sys_text_size(a, b);
        case SYS_ONCTRLC: return sys_on_ctrl_c(a);
        case SYS_SETENV: return sys_set_environment(a, b);
        case SYS_GETENV: return sys_get_environment(a, b);
        case SYS_NETINFO: return sys_network_info(a);
        case SYS_SOCKET: return socket_open(a);
        case SYS_BIND:
        case SYS_CONNECT:
        case SYS_LISTEN:
        case SYS_ACCEPT:
        case SYS_SEND:
        case SYS_RECEIVE:
        case SYS_SOCKINFO:
        case SYS_SOCKOPT: return sys_for_socket(number, a, b, c, d);
        case SYS_CHANGE: return sys_wait_change(a, b);
        default:         return ERR_ARGUMENT;
    }
}

// ---- Faults ----

static void report_fault(unsigned long esr, unsigned long addr, unsigned long pc) {
    unsigned long ec = esr >> 26 & 0x3F;

    uart_lock();
    put_process();
    if (ec == 0x20 || ec == 0x24) {     // Instruction or data abort
        uart_puts("used address ");
        uart_put_hex(addr);
        uart_puts(", which it may not");
    } else {
        uart_puts("ran an instruction it may not, or a broken one (ESR ");
        uart_put_hex(esr);
        uart_puts(")");
    }
    uart_puts(". Stopped at PC ");
    uart_put_hex(pc);
    uart_puts("\n");
    uart_unlock();
}

// ---- Entry from vectors.S ----

void user_exception_c(unsigned long *regs) {
    // Another task's exception overwrites these once interrupts are on
    unsigned long esr, elr, far;
    asm volatile("mrs %0, esr_el1" : "=r"(esr));
    asm volatile("mrs %0, elr_el1" : "=r"(elr));
    asm volatile("mrs %0, far_el1" : "=r"(far));
    asm volatile("msr daifclr, #2" ::: "memory");

    if ((esr >> 26 & 0x3F) == 0x15) {   // svc instruction
        // This one replaces all registers
        if (regs[8] == SYS_RESUME)
            regs[0] = process_resume(regs) ? ERR_ARGUMENT : (long)regs[0];
        else
            regs[0] = do_syscall(regs[8], regs[0], regs[1], regs[2], regs[3]);
    } else {
        // User mode holds no kernel locks, so stopping it here is always safe
        report_fault(esr, far, elr);
        process_exit(END_FAULT, 0);
    }

    // vectors.S restores the registers with interrupts off
    asm volatile("msr daifset, #2" ::: "memory");
}
