// task.c - Preemptive round-robin scheduler (trapframe-based)
//
// How it works:
//   - Timer IRQ fires, vectors.S saves full register state onto the
//     interrupted task's stack (trapframe), then calls irq_handler_c(sp).
//   - irq_handler_c calls schedule_irq(sp) which saves the SP into the
//     current task's TCB, picks the next task, and returns that task's SP.
//   - vectors.S restores registers from the returned SP and does eret.
//
// For NEW tasks, we build a fake trapframe on their stack so that when
// vectors.S restores from it and does eret, execution starts at the
// task's entry point.
//
// Multi-core:
//   - All cores share one ready queue. On its own timer tick, each core puts
//     its task back in the queue and takes the next one that is ready.
//   - A core with nothing to run switches to its own idle task, which is
//     never in the queue.
//   - scheduler_lock protects everything here. task->cpu says which core is
//     still on a task's stack: a slot is only reused once that is -1.

#include "task.h"
#include "uart.h"
#include "timer.h"
#include "smp.h"

// Trapframe size: 34 unsigned longs (x0-x30, ELR, SPSR, padding)
#define TRAPFRAME_SIZE 34

static task_t task_pool[MAX_TASKS];
static task_t idle_tasks[NUM_CORES];
static task_t *ready_queue_head = 0;
static unsigned int next_task_id = 0;

// ---- Current task ----
// Kept in TPIDR_EL1, a register each core has its own copy of. Reading it is
// one instruction, so a task can't be moved to another core halfway through.

static void set_current_task(task_t *task) {
    asm volatile("msr tpidr_el1, %0" :: "r"(task));
}

task_t *get_current_task(void) {
    task_t *task;
    asm volatile("mrs %0, tpidr_el1" : "=r"(task));
    return task;
}

// ---- Queue helpers ----

static void enqueue_task(task_t *task) {
    task->next = 0;
    if (!ready_queue_head) {
        ready_queue_head = task;
        return;
    }
    task_t *t = ready_queue_head;
    while (t->next)
        t = t->next;
    t->next = task;
}

static task_t *dequeue_ready_task(void) {
    task_t *task = ready_queue_head;
    task_t *prev = 0;

    while (task) {
        if (task->state == TASK_BLOCKED &&
            timer_get_tick_count() >= task->sleep_until) {
            task->state = TASK_READY;
        }

        if (task->state == TASK_READY) {
            if (prev)
                prev->next = task->next;
            else
                ready_queue_head = task->next;
            task->next = 0;
            return task;
        }

        prev = task;
        task = task->next;
    }
    return 0;
}

// Remove a specific task from the ready queue (used by task_kill)
static void remove_from_queue(task_t *target) {
    task_t *task = ready_queue_head;
    task_t *prev = 0;

    while (task) {
        if (task == target) {
            if (prev)
                prev->next = task->next;
            else
                ready_queue_head = task->next;
            task->next = 0;
            return;
        }
        prev = task;
        task = task->next;
    }
}

// ---- Task exit trampoline ----
static void task_exit_trampoline(void) {
    task_exit();
}

// ---- Build fake trapframe for a new task ----
static void init_task_trapframe(task_t *task, void (*entry_point)(void)) {
    unsigned long *top = &task->stack[1024];
    top = (unsigned long *)((unsigned long)top & ~0xFUL);

    unsigned long *tf = top - TRAPFRAME_SIZE;

    for (int i = 0; i < TRAPFRAME_SIZE; i++)
        tf[i] = 0;

    tf[30] = (unsigned long)task_exit_trampoline;  // x30 (LR)
    tf[31] = (unsigned long)entry_point;           // ELR_EL1
    tf[32] = 0x5;                                  // SPSR_EL1 = EL1h, IRQs enabled

    task->sp = (unsigned long)tf;
}

// ---- Simple string copy ----
static void strcpy_local(char *dst, const char *src) {
    while (*src)
        *dst++ = *src++;
    *dst = '\0';
}

// ---- Public API ----

task_t *get_task_pool(void) {
    return task_pool;
}

// Runs when a core has nothing else to do
static void idle_loop(void) {
    while (1)
        asm volatile("wfi");
}

static void init_idle_task(unsigned int core_id) {
    task_t *idle = &idle_tasks[core_id];
    idle->id = 0;
    idle->state = TASK_READY;
    idle->cpu = -1;
    idle->sleep_until = 0;
    idle->next = 0;
    strcpy_local(idle->name, "idle");
}

void scheduler_init(void) {
    for (int i = 0; i < MAX_TASKS; i++) {
        task_pool[i].state = TASK_DEAD;
        task_pool[i].cpu = -1;
        task_pool[i].id = 0;
        task_pool[i].next = 0;
        task_pool[i].name[0] = '\0';
    }
    ready_queue_head = 0;
    next_task_id = 0;

    // Adopt current context as task 0 ("shell")
    task_t *shell = &task_pool[0];
    shell->id = next_task_id++;
    shell->state = TASK_RUNNING;
    shell->cpu = 0;
    shell->sleep_until = 0;
    shell->next = 0;
    strcpy_local(shell->name, "shell");
    shell->sp = 0;

    set_current_task(shell);

    // Core 0's own context is the shell, so its idle task starts from scratch
    init_idle_task(0);
    init_task_trapframe(&idle_tasks[0], idle_loop);
}

// Adopt a secondary core's current context as its idle task
void scheduler_init_core(unsigned int core_id) {
    init_idle_task(core_id);
    idle_tasks[core_id].state = TASK_RUNNING;
    idle_tasks[core_id].cpu = core_id;
    set_current_task(&idle_tasks[core_id]);
}

void task_create(void (*entry_point)(void), const char *name) {
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);

    // A dead task's core stays on its stack until that core's next tick
    task_t *task = 0;
    for (int i = 0; i < MAX_TASKS; i++) {
        if (task_pool[i].state == TASK_DEAD && task_pool[i].cpu < 0) {
            task = &task_pool[i];
            break;
        }
    }
    if (!task) {
        spin_unlock_irqrestore(&scheduler_lock, flags);
        uart_puts("[sched] ERROR: no free task slots\n");
        return;
    }

    task->id = next_task_id++;
    task->state = TASK_READY;
    task->sleep_until = 0;
    task->next = 0;
    strcpy_local(task->name, name);

    init_task_trapframe(task, entry_point);
    enqueue_task(task);

    spin_unlock_irqrestore(&scheduler_lock, flags);
}

// Kill a task by ID. Returns 0 on success, -1 if not found.
// Cannot kill the shell (task 0) or the calling task via this API.
int task_kill(unsigned int task_id) {
    task_t *task = 0;
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);

    // Start at 1: slot 0 is the shell
    for (int i = 1; i < MAX_TASKS; i++) {
        if (task_pool[i].id == task_id && task_pool[i].state != TASK_DEAD) {
            task = &task_pool[i];
            break;
        }
    }
    // Don't kill self (use task_exit for that)
    if (!task || task == get_current_task()) {
        spin_unlock_irqrestore(&scheduler_lock, flags);
        return -1;
    }

    remove_from_queue(task);
    task->state = TASK_DEAD;
    spin_unlock_irqrestore(&scheduler_lock, flags);

    // If it is running on another core, it stops at that core's next tick.
    // Wait for that, but not forever: the core may have crashed.
    unsigned long start = timer_get_ticks();
    unsigned long limit = timer_get_frequency() / 2;
    while (task->state == TASK_DEAD && task->cpu >= 0 &&
           timer_get_ticks() - start < limit)
        asm volatile("yield");
    return 0;
}

unsigned long schedule_irq(unsigned long old_sp) {
    unsigned int core = smp_core_id();
    task_t *idle = &idle_tasks[core];
    task_t *prev = get_current_task();

    // We are on this core's IRQ stack, so once the lock is released another
    // core can safely resume prev
    prev->sp = old_sp;
    prev->cpu = -1;

    if (prev->state == TASK_RUNNING)
        prev->state = TASK_READY;

    // Blocked tasks are queued too, so their sleep timers get checked
    if (prev != idle && prev->state != TASK_DEAD)
        enqueue_task(prev);

    task_t *next = dequeue_ready_task();
    if (!next)
        next = idle;

    next->state = TASK_RUNNING;
    next->cpu = core;
    set_current_task(next);

    if (next != prev && next != idle)
        smp_get_core_info(core)->tasks_run++;

    return next->sp;
}

void task_yield(void) {
    asm volatile("nop");
}

void task_sleep(unsigned int ms) {
    task_t *self = get_current_task();
    unsigned long ticks = (ms + 99) / 100;

    unsigned long flags = spin_lock_irqsave(&scheduler_lock);
    // Another core may have just killed us; don't undo that
    if (self->state == TASK_RUNNING) {
        self->sleep_until = timer_get_tick_count() + ticks;
        self->state = TASK_BLOCKED;
    }
    spin_unlock_irqrestore(&scheduler_lock, flags);

    // The next tick queues us and switches away. We get back here, maybe on
    // another core, once the scheduler has set us to RUNNING again.
    while (self->state != TASK_RUNNING)
        asm volatile("wfi");
}

void task_exit(void) {
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);
    get_current_task()->state = TASK_DEAD;
    spin_unlock_irqrestore(&scheduler_lock, flags);

    // The next tick switches away for good
    while (1)
        asm volatile("wfi");
}
