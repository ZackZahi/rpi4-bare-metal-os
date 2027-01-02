// kernel.c - Raspberry Pi 4 Bare Metal OS
// Boot, interrupts and fatal errors. The shell is a program: user/sh.c

#include "uart.h"
#include "timer.h"
#include "gic.h"
#include "task.h"
#include "memory.h"
#include "mmu.h"
#include "fs.h"
#include "smp.h"
#include "syscall.h"
#include "tar.h"
#include "monitor.h"
#include "screen.h"
#include "usb.h"
#include "usb_host.h"
#include "net.h"

static volatile int scheduler_enabled = 0;

// ========== IRQ Handler ==========

// One 4KB stack per core, used by irq_entry in vectors.S
unsigned char irq_stacks[NUM_CORES][4096] __attribute__((aligned(16)));

unsigned long irq_handler_c(unsigned long sp) {
    int tick = 0;

    // Handle everything that is pending on this core
    while (1) {
        unsigned int ack = gic_get_interrupt();
        if (GIC_INT_ID(ack) >= GIC_SPURIOUS) break;
        // GIC_SGI_RESCHEDULE needs no work here: it only gets us to
        // schedule_irq() below
        if (GIC_INT_ID(ack) == GIC_TIMER)
            tick |= timer_handle_irq();
        else if (GIC_INT_ID(ack) == GIC_UART)
            uart_handle_irq();
        else if (GIC_INT_ID(ack) == GIC_USB)
            usb_handle_irq();
        gic_end_interrupt(ack);
    }

    if (tick)
        smp_get_core_info(smp_core_id())->ticks++;

    if (scheduler_enabled)
        sp = schedule_irq(sp, tick);

    return sp;
}

// ========== Fatal Exceptions ==========

// One 4KB stack per core, used by fatal_entry in vectors.S
unsigned char fatal_stacks[NUM_CORES][4096] __attribute__((aligned(16)));

static const char *exception_name(unsigned long ec) {
    switch (ec) {
        case 0x00: return "undefined instruction";
        case 0x07: return "FP/SIMD access trapped";
        case 0x20:
        case 0x21: return "instruction abort";
        case 0x22: return "PC alignment fault";
        case 0x24:
        case 0x25: return "data abort";
        case 0x26: return "SP alignment fault";
        default:   return "other";
    }
}

// Called from vectors.S; the core halts when this returns
void fatal_exception_c(unsigned long vector, unsigned long sp, unsigned long lr) {
    static const char *kinds[] = { "Synchronous", "IRQ", "FIQ", "SError" };
    static volatile int in_fatal[NUM_CORES];
    unsigned int core = smp_core_id();
    unsigned long esr, elr, far, spsr;

    // If the report itself faults, stop instead of looping
    if (in_fatal[core]) {
        uart_lock_abandon();
        return;
    }
    in_fatal[core] = 1;
    smp_get_core_info(core)->online = 0;
    uart_lock();

    asm volatile("mrs %0, esr_el1"  : "=r"(esr));
    asm volatile("mrs %0, elr_el1"  : "=r"(elr));
    asm volatile("mrs %0, far_el1"  : "=r"(far));
    asm volatile("mrs %0, spsr_el1" : "=r"(spsr));

    uart_puts("\n\n*** FATAL EXCEPTION on core ");
    uart_put_dec(core);
    uart_puts(" ***\n  Type: ");
    uart_puts(kinds[vector & 3]);
    if ((vector & 3) == 0) {
        uart_puts(", ");
        uart_puts(exception_name((esr >> 26) & 0x3F));
    }
    uart_puts(" (vector ");
    uart_put_dec(vector);
    uart_puts(")\n  ESR:  ");
    uart_put_hex(esr);
    uart_puts("\n  ELR:  ");
    uart_put_hex(elr);
    uart_puts("\n  FAR:  ");
    uart_put_hex(far);
    uart_puts("\n  SPSR: ");
    uart_put_hex(spsr);
    uart_puts("\n  SP:   ");
    uart_put_hex(sp);
    uart_puts("\n  LR:   ");
    uart_put_hex(lr);
    uart_puts("\nCore halted.\n");
    screen_show_fatal();
    uart_lock_abandon();
}

// ========== Shell ==========

// Run the shell, which is a program like any other. Returns when the user has left
// it with "exit", or when it can't run.
static void run_shell(void) {
    static const char *const argv[] = { "sh" };
    int quick_ends = 0;     // Times in a row that it stopped right after it started
    while (quick_ends < 3) {
        unsigned long start = timer_get_ticks();
        const char *error;
        if (process_create("/bin/sh", 1, argv, SPAWN_KEYBOARD, 0, &error) < 0) {
            uart_puts("Can't start the shell, /bin/sh: ");
            uart_puts(error);
            uart_puts("\n");
            return;
        }
        process_end_t end = process_wait_foreground();
        if (end.reason == END_EXIT && end.code == 0) return;

        uart_puts("\nThe shell has stopped.\n");
        // A broken shell would do this forever. If the user stopped it, with kill or
        // Ctrl+\, it isn't broken.
        int by_itself = end.reason == END_EXIT || end.reason == END_FAULT;
        if (by_itself && timer_get_ticks() - start < timer_get_frequency()) quick_ends++;
        else quick_ends = 0;
    }
    uart_puts("It stopped 3 times right after it started, so I'm giving up.\n");
}

// ========== SD Card ==========

// Most files get to the card when the program that wrote them ends. This is for
// programs that go on for long, or were killed.
static void card_task(void) {
    while (1) {
        task_sleep(1000);
        fs_sync();
    }
}

static void mount_card(void) {
    uart_puts("Looking for an SD card...\n  ");
    const char *error = fs_mount_card();
    if (error) {
        uart_puts("Can't use it: ");
        uart_puts(error);
        uart_puts("\n");
        return;
    }
    disk_info_t info;
    fs_card_space(&info);
    uart_puts("In " FS_CARD_PATH ": ");
    uart_put_dec(info.free / (1024 * 1024));
    uart_puts(" MB free of ");
    uart_put_dec(info.size / (1024 * 1024));
    uart_puts(" MB\n");
    task_create(card_task, "card");
}

// ========== Clock ==========

// What time is it? `make run` puts that in memory for us. On a real Pi nothing knows, so start
// at the time when the newest program was built. That is at least not far too early.
// newest: seconds since 1970
static void set_first_date(unsigned long newest) {
    unsigned long date = *(const volatile unsigned long *)START_DATE_ADDR;
    unsigned long seconds = date >> 32 == START_DATE_MAGIC ? date & 0xFFFFFFFF : newest;
    clock_set(seconds * 1000000 + timer_get_us());
}

// ========== Kernel Entry Point ==========

void kernel_main(void) {
    uart_init();
    screen_init();      // Early, so that it shows everything

    uart_puts("\033[2J\033[H");
    uart_puts("\n");
    uart_puts("========================================\n");
    uart_puts("  Raspberry Pi 4 OS\n");
    uart_puts("========================================\n\n");

    uart_puts("Initializing memory...\n");
    memory_init();

    uart_puts("Initializing MMU...\n");
    mmu_init();

    uart_puts("Initializing filesystem...\n");
    fs_init();

    uart_puts("Setting up GIC...\n");
    gic_init();

    uart_puts("Timer: ");
    uart_put_dec(timer_get_frequency());
    uart_puts(" Hz\n");

    timer_init(100);
    gic_enable_interrupt(GIC_TIMER);
    gic_enable_interrupt(GIC_SGI_RESCHEDULE);
    gic_enable_timer_irq();

    uart_puts("Scheduler init...\n");
    scheduler_init();
    user_mode_init_core();
    scheduler_enabled = 1;

    uart_puts("Waking secondary cores...\n");
    smp_init();

    // Serial input. Any core can handle it, so keys still work if one is busy
    // printing or has crashed.
    uart_rx_init();
    gic_enable_interrupt(GIC_UART);
    gic_target_all_cores(GIC_UART);

    uart_puts("Enabling IRQs...\n");
    asm volatile("msr daifclr, #2");
    screen_start_task();

    // The filesystem's mutex needs the scheduler, so this can't be earlier
    uart_puts("Unpacking programs.tar...\n");
    unsigned long newest;
    int files = tar_unpack((const void *)PROGRAMS_TAR_ADDR, PROGRAMS_TAR_MAX, &newest);
    fs_mkdir("/tmp");           // Where programs expect to put temporary files
    set_first_date(newest);
    if (files > 0) {
        uart_puts("  ");
        uart_put_dec(files);
        uart_puts(" files\n");
    } else {
        uart_puts("  Not found at ");
        uart_put_hex(PROGRAMS_TAR_ADDR);
        uart_puts(", so there are no programs to run\n");
    }

    mount_card();
    usb_init();
    net_init();

    uart_puts("\nReady!\n");
    while (1) {
        run_shell();
        monitor_run();
    }
}
