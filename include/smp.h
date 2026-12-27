// smp.h - Multi-core (SMP) support
//
// Wakes secondary cores on RPi4 (Cortex-A72 x 4).
// Each core runs its own timer IRQ and pulls tasks from the shared scheduler.

#ifndef SMP_H
#define SMP_H

#define NUM_CORES 4

// ---- Spinlock ----

typedef struct {
    volatile unsigned int lock;
} spinlock_t;

#define SPINLOCK_INIT { 0 }

void spin_lock(spinlock_t *lk);
void spin_unlock(spinlock_t *lk);

// Mask IRQs on this core and return the previous mask, for irq_restore()
static inline unsigned long irq_save(void) {
    unsigned long flags;
    asm volatile("mrs %0, daif" : "=r"(flags));
    asm volatile("msr daifset, #2" ::: "memory");
    return flags;
}

static inline void irq_restore(unsigned long flags) {
    asm volatile("msr daif, %0" :: "r"(flags) : "memory");
}

// Lock with IRQs masked. Any lock a task can hold must be taken this way:
// otherwise the task could be switched out, or killed, while holding it.
static inline unsigned long spin_lock_irqsave(spinlock_t *lk) {
    unsigned long flags = irq_save();
    spin_lock(lk);
    return flags;
}

static inline void spin_unlock_irqrestore(spinlock_t *lk, unsigned long flags) {
    spin_unlock(lk);
    irq_restore(flags);
}

// ---- SMP init ----

// Initialize and wake secondary cores
void smp_init(void);

// Get current core ID (0-3)
static inline unsigned int smp_core_id(void) {
    unsigned long mpidr;
    asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    return (unsigned int)(mpidr & 0x3);
}

// ---- Per-core state ----

typedef struct {
    volatile unsigned int online;
    volatile unsigned long ticks;
    volatile unsigned long tasks_run;   // Times this core switched to a new task
} core_info_t;

core_info_t *smp_get_core_info(unsigned int core_id);

// Protects the task pool, the ready queue and every task's state
extern spinlock_t scheduler_lock;

#endif // SMP_H
