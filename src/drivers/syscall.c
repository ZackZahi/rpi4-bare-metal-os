// syscall.c - The kernel's side of user mode: system calls and faults
//
// A system call runs on the process's own kernel stack (task->stack), with
// interrupts on. So it can sleep, be preempted or be killed, like any task.
//
// Nothing that comes from a program can be trusted. In particular, it can pass
// an address of kernel memory, which the kernel is able to read even though the
// program isn't. So never use a program's pointer directly: copy the data with
// vm_copy_from_user(), which only accepts the process's own memory.

#include "syscall.h"
#include "task.h"
#include "uart.h"
#include "vm.h"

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
    uart_lock();
    put_process();
    uart_puts("exited with code ");
    if (code < 0) uart_putc('-');
    uart_put_dec(code < 0 ? -(long)code : code);
    uart_puts("\n");
    uart_unlock();
    task_exit();
}

static long sys_write(unsigned long fd, unsigned long buf, unsigned long size) {
    // 1 is normal output and 2 is errors, as on Unix. Both are the serial port.
    if (fd != 1 && fd != 2) return -1;

    // In small pieces, because interrupts are off while uart_lock() is held.
    // A piece is printed whole, so a short line can't get mixed with others.
    char piece[128];
    unsigned long done = 0;
    while (done < size) {
        unsigned long n = size - done;
        if (n > sizeof(piece)) n = sizeof(piece);
        if (vm_copy_from_user(piece, buf + done, n) != 0)
            return done ? (long)done : -1;

        uart_lock();
        for (unsigned long i = 0; i < n; i++) {
            if (piece[i] == '\n') uart_putc('\r');
            uart_putc(piece[i]);
        }
        uart_unlock();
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
