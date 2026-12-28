// smp.c - Multi-core (SMP) support for Raspberry Pi 4
//
// Wakes secondary cores via the spin table (0xE0/0xE8/0xF0), which QEMU's
// raspi4b and the real Pi 4 firmware both use.
// Each core gets its own timer IRQ and runs the shared scheduler.

#include "smp.h"
#include "uart.h"
#include "timer.h"
#include "gic.h"
#include "mmu.h"
#include "task.h"
#include "syscall.h"

// ---- Spinlock implementation (ARMv8 exclusives) ----

void spin_lock(spinlock_t *lk) {
    unsigned int tmp, val;
    asm volatile(
        "   sevl\n"
        "1: wfe\n"
        "2: ldaxr   %w0, [%2]\n"
        "   cbnz    %w0, 1b\n"
        "   stxr    %w1, %w3, [%2]\n"
        "   cbnz    %w1, 2b\n"
        : "=&r"(val), "=&r"(tmp)
        : "r"(&lk->lock), "r"(1)
        : "memory"
    );
}

void spin_unlock(spinlock_t *lk) {
    asm volatile(
        "   stlr    %w0, [%1]\n"
        "   sev\n"
        :
        : "r"(0), "r"(&lk->lock)
        : "memory"
    );
}

// ---- Global scheduler lock ----

spinlock_t scheduler_lock = SPINLOCK_INIT;

// ---- Per-core state ----

static core_info_t cores[NUM_CORES];

core_info_t *smp_get_core_info(unsigned int core_id) {
    if (core_id >= NUM_CORES) return &cores[0];
    return &cores[core_id];
}

// ---- Per-core stacks (16KB each) ----

#define CORE_STACK_SIZE (16 * 1024)
static unsigned char core_stacks[3][CORE_STACK_SIZE] __attribute__((aligned(16)));

// Exported to smp_entry.S — stack top pointers indexed by core_id
unsigned long smp_stacks[NUM_CORES];

// Exported to smp_entry.S — shared MMU config from core 0
unsigned long smp_shared_ttbr0;
unsigned long smp_shared_tcr;
unsigned long smp_shared_mair;

// ---- Secondary core C entry point (called from smp_entry.S) ----

void secondary_core_main(unsigned int core_id) {
    // From here on, this context is the core's idle task
    scheduler_init_core(core_id);
    user_mode_init_core();

    // The timer interrupt (PPI 30) has a separate enable bit on each core
    gic_init_core();
    gic_enable_interrupt(GIC_TIMER);
    gic_enable_interrupt(GIC_SGI_RESCHEDULE);
    gic_enable_timer_irq_core(core_id);
    timer_init(100);

    cores[core_id].online = 1;

    // Each tick runs the scheduler, which switches to a task if one is ready
    asm volatile("msr daifclr, #2");
    while (1)
        asm volatile("wfi");
}

// ---- External assembly entry point ----
extern void secondary_entry(void);

// ---- Wake secondary cores ----

// Write the entry point to a core's spin table slot, push it out to RAM
// (the parked core polls with its caches off), then signal it
static void wake_core(unsigned long slot, unsigned long entry) {
    *(volatile unsigned long *)slot = entry;
    cache_clean_range((const volatile void *)slot, sizeof(entry));
    asm volatile("sev");
}

void smp_init(void) {
    // Init core 0 info
    cores[0].online = 1;
    cores[0].ticks = 0;
    cores[0].tasks_run = 0;

    for (int i = 1; i < NUM_CORES; i++) {
        cores[i].online = 0;
        cores[i].ticks = 0;
        cores[i].tasks_run = 0;
    }

    // Set up stack top pointers (stacks grow down)
    smp_stacks[0] = 0;  // Core 0 already has its stack
    smp_stacks[1] = (unsigned long)&core_stacks[0][CORE_STACK_SIZE];
    smp_stacks[2] = (unsigned long)&core_stacks[1][CORE_STACK_SIZE];
    smp_stacks[3] = (unsigned long)&core_stacks[2][CORE_STACK_SIZE];

    // Share MMU config from core 0
    asm volatile("mrs %0, ttbr0_el1" : "=r"(smp_shared_ttbr0));
    asm volatile("mrs %0, tcr_el1"   : "=r"(smp_shared_tcr));
    asm volatile("mrs %0, mair_el1"  : "=r"(smp_shared_mair));

    // Secondary cores read these with their MMU and caches off, so the
    // values must be in RAM, not just in core 0's cache
    cache_clean_range(&smp_shared_ttbr0, sizeof(smp_shared_ttbr0));
    cache_clean_range(&smp_shared_tcr, sizeof(smp_shared_tcr));
    cache_clean_range(&smp_shared_mair, sizeof(smp_shared_mair));

    unsigned long entry = (unsigned long)secondary_entry;

    uart_puts("  Waking core 1...");
    wake_core(0xE0, entry);

    uart_puts(" core 2...");
    wake_core(0xE8, entry);

    uart_puts(" core 3...");
    wake_core(0xF0, entry);

    // Wait for cores to come online (poll for ~200ms)
    unsigned long start, freq;
    asm volatile("mrs %0, cntpct_el0" : "=r"(start));
    asm volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    unsigned long deadline = start + freq / 5;
    while (1) {
        unsigned long now;
        asm volatile("mrs %0, cntpct_el0" : "=r"(now));
        if (now >= deadline) break;
        // Check if all came up early
        if (cores[1].online && cores[2].online && cores[3].online) break;
    }

    uart_puts("\n  ");
    int online = 0;
    for (int i = 0; i < NUM_CORES; i++) {
        if (cores[i].online) online++;
    }
    uart_put_dec(online);
    uart_puts("/");
    uart_put_dec(NUM_CORES);
    uart_puts(" cores online\n");
}
