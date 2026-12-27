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
// A task that has to wait (sleep, mutex, message queue) doesn't need an IRQ:
// it calls sched_switch() in vectors.S, which saves the same trapframe and
// goes straight to the next task.
//
// Multi-core:
//   - All cores share one ready queue. On its own timer tick, each core puts
//     its task back in the queue and takes the next one.
//   - Waiting tasks are not in the ready queue. When one is woken it goes
//     back in, and an idle core gets an interrupt to pick it up right away.
//   - Sleeping tasks are in a list sorted by wake-up time. Every core sets its
//     timer to the first of those if that comes before its own tick.
//   - A core with nothing to run switches to its own idle task, which is
//     never in the queue.
//   - Switching task also switches to its page tables (vm.c). A process's
//     memory is freed once no core uses those tables any more.
//   - scheduler_lock protects everything here. task->cpu says which core is
//     still on a task's stack: a slot is only reused once that is -1.

#include "task.h"
#include "uart.h"
#include "timer.h"
#include "smp.h"
#include "gic.h"
#include "vm.h"

// Trapframe size: 34 unsigned longs (x0-x30, ELR, SPSR, padding)
#define TRAPFRAME_SIZE 34

static task_t task_pool[MAX_TASKS];
static task_t idle_tasks[NUM_CORES];
static task_queue_t ready_queue;
static task_queue_t sleep_list;         // Sorted, first to wake up first
static unsigned int next_task_id = 0;

// Idle cores already told to look for work, so the next task that wakes up
// goes to a different one
static int core_kicked[NUM_CORES];

// In vectors.S: save this task and run the next one. Call with scheduler_lock
// held and IRQs off. Comes back, maybe on another core, with the lock released.
void sched_switch(void);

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

// Insert in front of the task at *link (or at the end, if that is 0)
static void queue_insert(task_queue_t *queue, task_t **link, task_t *task) {
    task->next = *link;
    task->queue = queue;
    *link = task;
}

static void queue_push(task_queue_t *queue, task_t *task) {
    task_t **link = &queue->head;
    while (*link)
        link = &(*link)->next;
    queue_insert(queue, link, task);
}

// Take a task out of whichever queue it is in, if any
static void queue_remove(task_t *task) {
    if (!task->queue) return;
    task_t **link = &task->queue->head;
    while (*link != task)
        link = &(*link)->next;
    *link = task->next;
    task->next = 0;
    task->queue = 0;
}

task_t *sched_dequeue(task_queue_t *queue) {
    task_t *task = queue->head;
    if (task)
        queue_remove(task);
    return task;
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
    strcpy_local(idle->name, "idle");
}

void scheduler_init(void) {
    for (int i = 0; i < MAX_TASKS; i++) {
        task_pool[i].state = TASK_DEAD;
        task_pool[i].cpu = -1;
        task_pool[i].id = 0;
        task_pool[i].queue = 0;
        task_pool[i].name[0] = '\0';
    }
    ready_queue.head = 0;
    sleep_list.head = 0;
    next_task_id = 0;

    // Adopt current context as task 0 ("shell")
    task_t *shell = &task_pool[0];
    shell->id = next_task_id++;
    shell->state = TASK_RUNNING;
    shell->cpu = 0;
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

// space: the task's private memory, or 0. Returns 0, or -1 if there is no room.
static int create_task(void (*entry_point)(void), const char *name, vm_space_t *space) {
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);

    // A task killed while running stays on its stack until its core stops it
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
        return -1;
    }

    task->id = next_task_id++;
    task->state = TASK_READY;
    task->mutexes_held = 0;
    task->kill_pending = 0;
    task->space = space;
    strcpy_local(task->name, name);

    init_task_trapframe(task, entry_point);
    sched_wake(task);

    spin_unlock_irqrestore(&scheduler_lock, flags);
    return 0;
}

void task_create(void (*entry_point)(void), const char *name) {
    create_task(entry_point, name, 0);
}

int process_create(void (*entry_point)(void), const char *name, unsigned int pages) {
    vm_space_t *space = vm_create();
    if (space) {
        if (vm_alloc(space, PROCESS_BASE, pages) == 0 &&
            create_task(entry_point, name, space) == 0)
            return 0;
        vm_destroy(space);
    }
    uart_lock();
    uart_puts("[sched] ERROR: could not start process '");
    uart_puts(name);
    uart_puts("'\n");
    uart_unlock();
    return -1;
}

// ---- Switching ----

// Leave prev, whose registers are saved at sp, and pick what this core runs
// next. Call with scheduler_lock held, on this core's IRQ stack: once the
// lock is released, another core can safely resume prev.
// If prev was a process that has ended, *ended is set to its address space, for
// the caller to destroy after releasing the lock.
static unsigned long switch_from(task_t *prev, unsigned long sp, vm_space_t **ended) {
    unsigned int core = smp_core_id();
    task_t *idle = &idle_tasks[core];

    prev->sp = sp;
    prev->cpu = -1;

    // Still RUNNING means it could go on, so it gets back in line. BLOCKED
    // tasks are already in the queue they wait in, and DEAD ones in none.
    if (prev->state == TASK_RUNNING) {
        prev->state = TASK_READY;
        if (prev != idle)
            queue_push(&ready_queue, prev);
    }

    task_t *next = sched_dequeue(&ready_queue);
    if (!next)
        next = idle;

    next->state = TASK_RUNNING;
    next->cpu = core;
    set_current_task(next);
    vm_switch(next->space);

    if (prev->state == TASK_DEAD) {
        *ended = prev->space;
        prev->space = 0;
    }

    if (next != prev && next != idle)
        smp_get_core_info(core)->tasks_run++;

    return next->sp;
}

// Wake every task whose sleep is over
static void wake_sleepers(void) {
    while (sleep_list.head && sleep_list.head->sleep_until <= timer_get_ticks())
        sched_wake(sched_dequeue(&sleep_list));
}

// Interrupt this core again when the next sleeping task is due. Whoever puts
// a task in the sleep list ends up here, so some core is always set for it.
static void arm_timer(void) {
    timer_arm(sleep_list.head ? sleep_list.head->sleep_until : 0);
}

// From an interrupt: a tick, a sleeping task that is due, or another core
// asking us to look for work
unsigned long schedule_irq(unsigned long sp, int quantum_over) {
    unsigned int core = smp_core_id();
    task_t *prev = get_current_task();
    vm_space_t *ended = 0;

    spin_lock(&scheduler_lock);
    wake_sleepers();
    core_kicked[core] = 0;

    // Let a running task finish its quantum, unless it was just killed
    if (quantum_over || prev == &idle_tasks[core] || prev->state == TASK_DEAD)
        sp = switch_from(prev, sp, &ended);

    arm_timer();
    spin_unlock(&scheduler_lock);
    if (ended)
        vm_destroy(ended);
    return sp;
}

// From sched_switch() in vectors.S
unsigned long sched_switch_c(unsigned long sp) {
    vm_space_t *ended = 0;
    sp = switch_from(get_current_task(), sp, &ended);
    arm_timer();
    spin_unlock(&scheduler_lock);
    if (ended)
        vm_destroy(ended);
    return sp;
}

// ---- Blocking and waking (see task.h) ----

unsigned long sched_lock(const char *what) {
    unsigned long flags = irq_save();
    // IRQs already off means the caller holds a spinlock, such as
    // uart_lock(). Switching tasks now could hang every other core.
    if (flags & (1 << 7)) {
        uart_lock();
        uart_puts("[sched] BUG: ");
        uart_puts(what);
        uart_puts(" called while holding a spinlock\n");
        uart_unlock();
    }
    spin_lock(&scheduler_lock);
    // Another core may have just killed us
    if (get_current_task()->state == TASK_DEAD)
        sched_switch();
    return flags;
}

void sched_block(task_queue_t *queue, const char *waiting_for) {
    task_t *self = get_current_task();
    self->state = TASK_BLOCKED;
    self->waiting_for = waiting_for;
    queue_push(queue, self);
    sched_switch();
}

void sched_wake(task_t *task) {
    task->state = TASK_READY;
    queue_push(&ready_queue, task);

    // Find an idle core for it. If this core is idle, we are in an
    // interrupt on it and about to pick a task anyway. If all are busy, the task
    // waits for the next core to finish its quantum or block.
    unsigned int self = smp_core_id();
    for (unsigned int i = 0; i < NUM_CORES; i++) {
        unsigned int core = (self + i) % NUM_CORES;
        if (idle_tasks[core].cpu < 0 || core_kicked[core] ||
            !smp_get_core_info(core)->online)
            continue;
        core_kicked[core] = 1;
        if (core != self)
            gic_send_sgi(core, GIC_SGI_RESCHEDULE);
        return;
    }
}

void sched_die(void) {
    get_current_task()->state = TASK_DEAD;
    sched_switch();
}

// ---- Task calls ----

// Kill a task by ID (see task.h for the return values).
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

    // Dying with a mutex locked would leave everyone else waiting for it, and
    // what it protects half changed. mutex_unlock() finishes the job.
    if (task->mutexes_held > 0) {
        task->kill_pending = 1;
        spin_unlock_irqrestore(&scheduler_lock, flags);
        return 1;
    }

    queue_remove(task);
    task->state = TASK_DEAD;
    vm_space_t *ended = 0;
    if (task->cpu >= 0) {
        // Its core is still using its memory, and will free it
        gic_send_sgi(task->cpu, GIC_SGI_RESCHEDULE);
    } else {
        ended = task->space;
        task->space = 0;
    }
    spin_unlock_irqrestore(&scheduler_lock, flags);
    if (ended)
        vm_destroy(ended);

    // If it is running on another core, that core stops it when it gets the
    // interrupt. Wait for that, but not forever: the core may have crashed.
    unsigned long start = timer_get_ticks();
    unsigned long limit = timer_get_frequency() / 2;
    while (task->state == TASK_DEAD && task->cpu >= 0 &&
           timer_get_ticks() - start < limit)
        asm volatile("yield");
    return 0;
}

void task_yield(void) {
    unsigned long flags = sched_lock("task_yield");
    sched_switch();
    irq_restore(flags);
}

void task_sleep(unsigned int ms) {
    unsigned long wake_time = timer_get_ticks() + timer_ms_to_ticks(ms);
    unsigned long flags = sched_lock("task_sleep");
    task_t *self = get_current_task();

    self->sleep_until = wake_time;
    self->state = TASK_BLOCKED;
    self->waiting_for = "sleep";

    task_t **link = &sleep_list.head;
    while (*link && (*link)->sleep_until <= wake_time)
        link = &(*link)->next;
    queue_insert(&sleep_list, link, self);

    sched_switch();
    irq_restore(flags);
}

void task_exit(void) {
    if (get_current_task()->mutexes_held) {
        uart_lock();
        uart_puts("[sched] BUG: task '");
        uart_puts(get_current_task()->name);
        uart_puts("' exited with a mutex locked\n");
        uart_unlock();
    }
    sched_lock("task_exit");
    sched_die();
}

// If it had IRQs on and holds no mutex, task_kill() could have stopped it at this
// very point, so it is safe to do it now. spsr_el1 still has the state from
// before the exception.
void process_fault_exit(void) {
    task_t *self = get_current_task();
    unsigned long spsr;
    asm volatile("mrs %0, spsr_el1" : "=r"(spsr));
    if (!self || !self->space || (spsr & (1 << 7)) || self->mutexes_held)
        return;

    unsigned long esr, elr, far;
    asm volatile("mrs %0, esr_el1" : "=r"(esr));
    asm volatile("mrs %0, elr_el1" : "=r"(elr));
    asm volatile("mrs %0, far_el1" : "=r"(far));
    unsigned long ec = (esr >> 26) & 0x3F;

    uart_lock();
    uart_puts("[vm] process '");
    uart_puts(self->name);
    uart_puts("' (task ");
    uart_put_dec(self->id);
    if (ec == 0x21 || ec == 0x25) {     // Instruction or data abort
        uart_puts(") used address ");
        uart_put_hex(far);
        uart_puts(", which it may not");
    } else {
        uart_puts(") caused an exception, ESR ");
        uart_put_hex(esr);
    }
    uart_puts(". Stopped at PC ");
    uart_put_hex(elr);
    uart_puts("\n");
    uart_unlock();

    spin_lock(&scheduler_lock);
    sched_die();
}
