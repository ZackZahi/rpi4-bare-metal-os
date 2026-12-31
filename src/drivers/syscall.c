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

_Static_assert(SYSTEM_CORES == NUM_CORES, "programs need to see every core");

void user_mode_init_core(void) {
    // These have no guaranteed value at power-on. Zero means that user mode may
    // not use the timer registers, FP/SIMD (the scheduler doesn't save those
    // registers) or the performance counters. Trying stops the process.
    asm volatile("msr cntkctl_el1, xzr\n"
                 "msr cpacr_el1, xzr\n"
                 "msr pmuserenr_el0, xzr");

    // UMA (bit 9) would let user mode turn off interrupts, and so keep the core
    unsigned long sctlr;
    asm volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    sctlr &= ~(1UL << 9);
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

// Copy text, with the 0 at the end. Returns its size, or -1 if it doesn't fit in
// max bytes or isn't all in the program's memory.
static long copy_text(char *dst, unsigned long user_text, unsigned long max) {
    // Byte by byte, because the memory after the text may not be the program's
    for (unsigned long i = 0; i < max; i++) {
        if (vm_copy_from_user(&dst[i], user_text + i, 1) != 0) return -1;
        if (dst[i] == '\0') return i + 1;
    }
    return -1;
}

// The file that a program means by fd. 0 if it has none with that number, or if that
// is the serial port.
static fs_file_t *get_file(unsigned long fd) {
    return fd < FS_MAX_FDS ? get_current_task()->files->file[fd] : 0;
}

static long sys_kind(unsigned long fd) {
    fs_file_t *file = get_file(fd);
    if (!file) return fd < FD_FILES ? KIND_SERIAL : -1;
    return file->pipe ? KIND_PIPE : KIND_FILE;
}

static long sys_open(unsigned long user_path, unsigned long flags) {
    if (flags & ~(OPEN_READ | OPEN_WRITE | OPEN_CREATE | OPEN_TRUNCATE | OPEN_APPEND))
        return -1;
    if (!(flags & (OPEN_READ | OPEN_WRITE))) return -1;
    if (!(flags & OPEN_WRITE) && (flags & ~OPEN_READ)) return -1;

    char path[FS_PATH_MAX];
    if (copy_text(path, user_path, sizeof(path)) < 0) return -1;

    return fs_open(path, flags);
}

static long sys_pipe(unsigned long user_fds) {
    // Try the address first, so there is nothing to undo later
    int fds[2] = { 0, 0 };
    if (vm_copy_to_user(user_fds, fds, sizeof(fds)) != 0) return -1;
    if (fs_open_pipe(fds) != 0) return -1;
    return vm_copy_to_user(user_fds, fds, sizeof(fds));
}

static long sys_close(unsigned long fd) {
    fs_file_t *file = get_file(fd);
    if (!file || fd < FD_FILES) return -1;
    // First, or it would be closed twice if we are killed in between
    unsigned long flags = irq_save();
    get_current_task()->files->file[fd] = 0;
    fs_close(file);
    irq_restore(flags);
    fs_sync();
    return 0;
}

static long sys_read(unsigned long fd, unsigned long buf, unsigned long size) {
    fs_file_t *file = get_file(fd);
    if (!file && fd == FD_KEYBOARD)
        return task_is_foreground() ? console_read(buf, size) : -1;
    if (!file || !(file->flags & OPEN_READ)) return -1;
    if (size == 0) return 0;
    if (!file->pipe) return fs_read_open(file, buf, size);

    char piece[PIPE_PIECE];
    long n = pipe_read(file->pipe, piece, size < sizeof(piece) ? size : sizeof(piece));
    return vm_copy_to_user(buf, piece, n) == 0 ? n : -1;
}

static void print_piece(const char *piece, unsigned long n) {
    uart_lock();
    for (unsigned long i = 0; i < n; i++) {
        if (piece[i] == '\n') uart_putc('\r');
        uart_putc(piece[i]);
    }
    uart_unlock();
}

static long sys_write(unsigned long fd, unsigned long buf, unsigned long size) {
    fs_file_t *file = get_file(fd);
    if (file ? !(file->flags & OPEN_WRITE) : fd != FD_OUTPUT && fd != FD_ERRORS) return -1;

    // Small pieces for the serial port, because interrupts are off while
    // uart_lock() is held. A piece is printed whole, so a short line can't get
    // mixed with others.
    char piece[PIPE_PIECE];
    unsigned long max = file ? sizeof(piece) : 128;
    unsigned long done = 0;
    while (done < size) {
        unsigned long n = size - done;
        if (n > max) n = max;
        if (vm_copy_from_user(piece, buf + done, n) != 0)
            return done ? (long)done : -1;

        if (file && file->pipe) {
            if (pipe_write(file->pipe, piece, n) != 0) return done ? (long)done : -1;
        } else if (file) {
            long written = fs_write_open(file, piece, n);
            if (written < 0) return done ? (long)done : -1;
            n = written;
        } else {
            print_piece(piece, n);
        }
        done += n;
    }
    return done;
}

// Copy the arguments for a new program into buffer, which has PROCESS_ARGS_MAX
// bytes: first the pointers, then the text. Returns argc, or -1.
static int copy_args(char *buffer, unsigned long user_argv) {
    unsigned long *pointers = (unsigned long *)buffer;
    unsigned long max = PROCESS_ARGS_MAX / sizeof(*pointers);
    unsigned long argc = 0;
    while (1) {
        if (argc == max || vm_copy_from_user(&pointers[argc], user_argv + argc * sizeof(*pointers),
                                             sizeof(*pointers)) != 0)
            return -1;
        if (pointers[argc] == 0) break;
        argc++;
    }

    unsigned long used = (argc + 1) * sizeof(*pointers);
    for (unsigned long i = 0; i < argc; i++) {
        long size = copy_text(buffer + used, pointers[i], PROCESS_ARGS_MAX - used);
        if (size < 0) return -1;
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
    if (flags & ~(SPAWN_KEYBOARD | SPAWN_SURVIVE | SPAWN_FILES | SPAWN_JOIN)) return -1;
    if ((flags & (SPAWN_SURVIVE | SPAWN_JOIN)) && !(flags & SPAWN_KEYBOARD)) return -1;
    int fds[FD_FILES] = { FD_KEYBOARD, FD_OUTPUT, FD_ERRORS };
    if (flags & SPAWN_FILES) {
        if (vm_copy_from_user(fds, user_fds, sizeof(fds)) != 0) return -1;
        for (int i = 0; i < FD_FILES; i++)
            if (fds[i] < 0 || sys_kind(fds[i]) < 0) return -1;
    }
    char path[FS_PATH_MAX];
    if (copy_text(path, user_path, sizeof(path)) < 0) return -1;

    long id = -1;
    mutex_lock(&spawn_mutex);
    char *args = kmalloc(PROCESS_ARGS_MAX);
    int argc = args ? copy_args(args, user_argv) : -1;
    if (argc > 0) {
        const char *error;      // The program only hears that it failed
        id = process_create(path, argc, (const char *const *)args, flags, fds, &error);
    }
    kfree(args);
    mutex_unlock(&spawn_mutex);
    return id;
}

static long sys_wait(unsigned long id, unsigned long user_end, unsigned long flags) {
    if (flags & ~WAIT_NOTHING) return -1;
    // Try the address first: after waiting, the result can't be asked for again
    process_end_t end = { 0, 0 };
    if (vm_copy_to_user(user_end, &end, sizeof(end)) != 0) return -1;

    int result = process_wait(id, &end, !(flags & WAIT_NOTHING));
    if (result > 0) vm_copy_to_user(user_end, &end, sizeof(end));
    return result;
}

static long sys_list(unsigned long user_path, unsigned long user_entries, unsigned long max) {
    char path[FS_PATH_MAX];
    if (copy_text(path, user_path, sizeof(path)) < 0) return -1;
    return fs_list(path, user_entries, max);
}

static long sys_remove(unsigned long user_path) {
    char path[FS_PATH_MAX];
    if (copy_text(path, user_path, sizeof(path)) < 0) return -1;
    return fs_remove(path);
}

static long sys_make_dir(unsigned long user_path) {
    char path[FS_PATH_MAX];
    if (copy_text(path, user_path, sizeof(path)) < 0) return -1;
    return fs_make_dir(path);
}

static long sys_change_dir(unsigned long user_path) {
    char path[FS_PATH_MAX];
    if (copy_text(path, user_path, sizeof(path)) < 0) return -1;
    return fs_change_dir(path);
}

static long sys_get_dir(unsigned long buf, unsigned long size) {
    char path[FS_PATH_MAX];
    long length = fs_current_path(path);
    if (length < 0 || (unsigned long)length >= size) return -1;
    return vm_copy_to_user(buf, path, length + 1) == 0 ? length : -1;
}

static long sys_list_tasks(unsigned long user_tasks, unsigned long max) {
    task_info_t tasks[MAX_TASKS];
    unsigned long count = task_list(tasks);
    unsigned long n = count < max ? count : max;
    // With max = 0 the program only wants the number, and gives no address
    if (n > 0 && vm_copy_to_user(user_tasks, tasks, n * sizeof(tasks[0])) != 0) return -1;
    return count;
}

static long sys_kill(unsigned long id) {
    // An ID has 32 bits. Without this, the rest would be ignored.
    if (id > 0xFFFFFFFF) return -1;
    return task_kill(id);
}

static long sys_catch_ctrl_c(unsigned long on) {
    if (on > 1) return -1;
    process_catch_ctrl_c(on);
    return 0;
}

static long sys_read_key(unsigned long flags) {
    if ((flags & ~KEY_NOWAIT) || !task_is_foreground()) return -1;
    if (!(flags & KEY_NOWAIT)) return uart_getc();
    int key = uart_getc_nonblock();
    return key < 0 ? KEY_NONE : key;
}

static long sys_heap(unsigned long size) {
    vm_space_t *space = get_current_task()->space;
    if (size > PROCESS_END - PROCESS_BASE) return -1;
    // If a big program has just ended, its memory may be on its way
    while (vm_resize_heap(space, (size + PAGE_SIZE - 1) / PAGE_SIZE) != 0)
        if (!cleaner_wait()) return -1;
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
    if (fs_card_space(&info) != 0) return -1;
    return vm_copy_to_user(user_info, &info, sizeof(info));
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
        case SYS_GETDIR: return sys_get_dir(a, b);
        case SYS_TASKS:  return sys_list_tasks(a, b);
        case SYS_KILL:   return sys_kill(a);
        case SYS_CATCH:  return sys_catch_ctrl_c(a);
        case SYS_INFO:   return sys_info(a);
        case SYS_PIPE:   return sys_pipe(a);
        case SYS_KIND:   return sys_kind(a);
        case SYS_DISK:   return sys_disk(a);
        case SYS_HEAP:   return sys_heap(a);
        default:         return -1;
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
        regs[0] = do_syscall(regs[8], regs[0], regs[1], regs[2], regs[3]);
    } else {
        // User mode holds no kernel locks, so stopping it here is always safe
        report_fault(esr, far, elr);
        process_exit(END_FAULT, 0);
    }

    // vectors.S restores the registers with interrupts off
    asm volatile("msr daifset, #2" ::: "memory");
}
