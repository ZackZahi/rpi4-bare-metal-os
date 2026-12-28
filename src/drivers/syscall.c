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
    // The user sees that a foreground program has ended: the prompt is back
    if (code == 0 && task_is_foreground())
        task_exit();

    uart_lock();
    put_process();
    uart_puts("exited with code ");
    if (code < 0) uart_putc('-');
    uart_put_dec(code < 0 ? -(long)code : code);
    uart_puts("\n");
    uart_unlock();
    task_exit();
}

// The file that a program means by fd, or 0 if it has none with that number
static fs_file_t *get_file(unsigned long fd) {
    if (fd < FD_FILES || fd - FD_FILES >= FS_MAX_OPEN) return 0;
    fs_file_t *file = &get_current_task()->files->file[fd - FD_FILES];
    return file->node ? file : 0;
}

static long sys_open(unsigned long user_path, unsigned long flags) {
    if (flags & ~(OPEN_READ | OPEN_WRITE | OPEN_CREATE | OPEN_TRUNCATE | OPEN_APPEND))
        return -1;
    if (!(flags & (OPEN_READ | OPEN_WRITE))) return -1;
    if (!(flags & OPEN_WRITE) && (flags & ~OPEN_READ)) return -1;

    // Byte by byte, because the memory after the text may not be the program's
    char path[FS_PATH_MAX];
    for (int i = 0; ; i++) {
        if (i == FS_PATH_MAX || vm_copy_from_user(&path[i], user_path + i, 1) != 0)
            return -1;
        if (path[i] == '\0') break;
    }

    fs_files_t *files = get_current_task()->files;
    for (int i = 0; i < FS_MAX_OPEN; i++)
        if (!files->file[i].node)
            return fs_open(&files->file[i], path, flags) == 0 ? FD_FILES + i : -1;
    return -1;
}

static long sys_close(unsigned long fd) {
    fs_file_t *file = get_file(fd);
    if (!file) return -1;
    fs_close(file);
    return 0;
}

static long sys_read(unsigned long fd, unsigned long buf, unsigned long size) {
    if (fd == FD_KEYBOARD)
        return task_is_foreground() ? console_read(buf, size) : -1;

    fs_file_t *file = get_file(fd);
    if (!file || !(file->flags & OPEN_READ)) return -1;

    char piece[512];
    unsigned long done = 0;
    while (done < size) {
        unsigned long n = size - done;
        if (n > sizeof(piece)) n = sizeof(piece);
        n = fs_read_open(file, piece, n);
        if (n == 0) break;
        if (vm_copy_to_user(buf + done, piece, n) != 0)
            return done ? (long)done : -1;
        file->offset += n;
        done += n;
    }
    return done;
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
    fs_file_t *file = 0;
    if (fd != FD_OUTPUT && fd != FD_ERRORS) {
        file = get_file(fd);
        if (!file || !(file->flags & OPEN_WRITE)) return -1;
    }

    // Small pieces for the serial port, because interrupts are off while
    // uart_lock() is held. A piece is printed whole, so a short line can't get
    // mixed with others.
    char piece[512];
    unsigned long max = file ? sizeof(piece) : 128;
    unsigned long done = 0;
    while (done < size) {
        unsigned long n = size - done;
        if (n > max) n = max;
        if (vm_copy_from_user(piece, buf + done, n) != 0)
            return done ? (long)done : -1;

        if (file) {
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

static long do_syscall(unsigned long number, unsigned long a, unsigned long b, unsigned long c) {
    switch (number) {
        case SYS_EXIT:   sys_exit(a); return 0;     // Never gets to the return
        case SYS_WRITE:  return sys_write(a, b, c);
        case SYS_SLEEP:  task_sleep(a); return 0;
        case SYS_GETPID: return get_current_task()->id;
        case SYS_YIELD:  task_yield(); return 0;
        case SYS_OPEN:   return sys_open(a, b);
        case SYS_CLOSE:  return sys_close(a);
        case SYS_READ:   return sys_read(a, b, c);
        case SYS_READKEY: return task_is_foreground() ? uart_getc() : -1;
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
        regs[0] = do_syscall(regs[8], regs[0], regs[1], regs[2]);
    } else {
        // User mode holds no kernel locks, so stopping it here is always safe
        report_fault(esr, far, elr);
        task_exit();
    }

    // vectors.S restores the registers with interrupts off
    asm volatile("msr daifset, #2" ::: "memory");
}
