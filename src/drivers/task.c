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
// A process is a task that runs in user mode. Its kernel stack (task->stack) is
// only used while the kernel handles an interrupt, system call or fault for it.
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
//   - The shell can give the keyboard to one process, the foreground process,
//     and sleeps until that ends.
//   - scheduler_lock protects everything here. task->cpu says which core is
//     still on a task's stack: a slot is only reused once that is -1.

#include "task.h"
#include "uart.h"
#include "timer.h"
#include "smp.h"
#include "gic.h"
#include "vm.h"
#include "memory.h"
#include "fs.h"
#include "elf.h"
#include "console.h"

// Trapframe size: 36 unsigned longs (x0-x30, ELR, SPSR, SP_EL0, TPIDR_EL0, padding)
#define TRAPFRAME_SIZE 36

static task_t task_pool[MAX_TASKS];
static task_t idle_tasks[NUM_CORES];
static task_queue_t ready_queue;
static task_queue_t sleep_list;         // Sorted, first to wake up first
static unsigned int next_task_id = 0;

// Idle cores already told to look for work, so the next task that wakes up
// goes to a different one
static int core_kicked[NUM_CORES];

// The process that has the keyboard
static struct {
    int id;             // Its task ID, or -1 if there is none
    int ended;
    int interrupted;    // Ctrl+C was pressed
    task_t *waiter;     // Task in process_wait_foreground(), or 0
} foreground = { -1, 0, 0, 0 };

// What a dead process leaves behind. Freed after releasing scheduler_lock.
typedef struct {
    vm_space_t *space;
    fs_files_t *files;
} remains_t;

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

// How a process starts: the registers for its first instruction
typedef struct {
    unsigned long entry;
    unsigned long stack;
    unsigned long argc;
    unsigned long argv;         // Address in its private memory
} user_start_t;

// ---- Build fake trapframe for a new task ----
// user: for a process. 0 for a task that runs in kernel mode, at entry_point.
static void init_task_trapframe(task_t *task, void (*entry_point)(void), const user_start_t *user) {
    unsigned long *top = &task->stack[1024];
    top = (unsigned long *)((unsigned long)top & ~0xFUL);

    unsigned long *tf = top - TRAPFRAME_SIZE;

    for (int i = 0; i < TRAPFRAME_SIZE; i++)
        tf[i] = 0;

    if (user) {
        tf[0] = user->argc;                        // x0 and x1: main()'s arguments
        tf[1] = user->argv;
        tf[31] = user->entry;                      // ELR_EL1
        tf[32] = 0x0;                              // SPSR_EL1 = EL0, IRQs enabled
        tf[33] = user->stack;                      // SP_EL0
    } else {
        tf[31] = (unsigned long)entry_point;       // ELR_EL1
        tf[30] = (unsigned long)task_exit_trampoline;  // x30 (LR)
        tf[32] = 0x5;                              // SPSR_EL1 = EL1h, IRQs enabled
    }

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
    init_task_trapframe(&idle_tasks[0], idle_loop, 0);
}

// Adopt a secondary core's current context as its idle task
void scheduler_init_core(unsigned int core_id) {
    init_idle_task(core_id);
    idle_tasks[core_id].state = TASK_RUNNING;
    idle_tasks[core_id].cpu = core_id;
    set_current_task(&idle_tasks[core_id]);
}

// entry_point: for a task in kernel mode. A process has the other arguments
// instead. Returns the task's ID, or -1 if there is no room.
static int create_task(const char *name, void (*entry_point)(void),
                       const user_start_t *user, remains_t memory, int is_foreground) {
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

    int id = next_task_id++;
    task->id = id;
    task->state = TASK_READY;
    task->mutexes_held = 0;
    task->kill_pending = 0;
    task->space = memory.space;
    task->files = memory.files;
    strcpy_local(task->name, name);

    // Before it can run, or its first read could come too early
    if (is_foreground) {
        foreground.id = id;
        foreground.ended = 0;
        foreground.interrupted = 0;
    }

    init_task_trapframe(task, entry_point, user);
    sched_wake(task);

    spin_unlock_irqrestore(&scheduler_lock, flags);
    return id;
}

void task_create(void (*entry_point)(void), const char *name) {
    create_task(name, entry_point, 0, (remains_t){ 0, 0 }, 0);
}

// Free what a process had. Not while holding scheduler_lock.
static void free_remains(remains_t *r) {
    if (r->space) vm_destroy(r->space);
    if (r->files) fs_files_destroy(r->files);
}

#define ARGS_MAX    PAGE_SIZE       // Bytes of the stack that arguments can use

// Put the arguments at the start of a new process's stack: first the array of
// pointers that argv points to, which ends with a 0, then the text.
static const char *push_args(vm_space_t *space, int argc, const char *const argv[],
                             user_start_t *start) {
    unsigned long text_size = 0;
    for (int i = 0; i < argc; i++) {
        const char *p = argv[i];
        while (*p) p++;
        text_size += p - argv[i] + 1;
        if (text_size > ARGS_MAX) return "arguments are too long";
    }
    unsigned long array_size = (argc + 1) * sizeof(char *);
    if (array_size > ARGS_MAX - text_size) return "too many arguments";

    unsigned long text = PROCESS_END - text_size;
    unsigned long array = (text - array_size) & ~15UL;  // The stack must be 16-byte aligned
    start->argc = argc;
    start->argv = array;
    start->stack = array;

    // The 0 at the end is there already, because new memory is zeroed
    for (int i = 0; i < argc; i++) {
        unsigned long size = 1;
        while (argv[i][size - 1]) size++;
        vm_copy(space, (void *)text, 0, argv[i], size);
        vm_copy(space, (void *)array, 0, &text, sizeof(text));
        text += size;
        array += sizeof(text);
    }
    return 0;
}

// Fill a new address space: the program, and its stack with the arguments.
// Returns 0, or what went wrong.
static const char *load_program(vm_space_t *space, const char *path, int argc,
                                const char *const argv[], user_start_t *start) {
    // Our own copy, because another task could change the file while we read it
    void *file;
    long size = fs_load(path, &file);
    if (size == FS_ERR_NOT_FOUND) return "no such file";
    if (size == FS_ERR_IS_DIR)    return "is a directory";
    if (size < 0)                 return "not enough memory";

    const char *error = elf_load(space, file, size, &start->entry);
    kfree(file);
    if (error) return error;
    if (vm_alloc(space, USER_STACK_BASE, USER_STACK_PAGES, VM_DATA) != 0)
        return "not enough memory";
    return push_args(space, argc, argv, start);
}

int process_create(const char *path, int argc, const char *const argv[], int is_foreground) {
    // The task is named after the file, without the directories
    const char *file_name = path;
    for (const char *p = path; *p; p++)
        if (*p == '/') file_name = p + 1;
    char name[sizeof(((task_t *)0)->name)];
    unsigned int n = 0;
    for (; file_name[n] && n < sizeof(name) - 1; n++)
        name[n] = file_name[n];
    name[n] = '\0';

    const char *error;
    remains_t memory = { vm_create(), fs_files_create() };
    if (!memory.space) {
        error = "too many processes";
    } else if (!memory.files) {
        error = "not enough memory";
    } else {
        user_start_t start;
        error = load_program(memory.space, path, argc, argv, &start);
        if (!error) {
            if (is_foreground) console_reset();
            int id = create_task(name, 0, &start, memory, is_foreground);
            if (id >= 0) return id;
            error = "too many tasks";
        }
    }
    free_remains(&memory);

    uart_lock();
    uart_puts("Can't run ");
    uart_puts(path);
    uart_puts(": ");
    uart_puts(error);
    uart_puts("\n");
    uart_unlock();
    return -1;
}

// ---- Switching ----

// A task is dead and no core uses it any more. Take what has to be freed, and
// wake the shell if it is waiting for this process.
static void bury(task_t *task, remains_t *remains) {
    remains->space = task->space;
    remains->files = task->files;
    task->space = 0;
    task->files = 0;

    if (foreground.id == (int)task->id) {
        foreground.ended = 1;
        // It isn't in the list if it has woken up just now by itself
        if (foreground.waiter && foreground.waiter->queue == &sleep_list) {
            queue_remove(foreground.waiter);
            sched_wake(foreground.waiter);
        }
    }
}

// Leave prev, whose registers are saved at sp, and pick what this core runs
// next. Call with scheduler_lock held, on this core's IRQ stack: once the
// lock is released, another core can safely resume prev.
// If prev has ended, *remains is what the caller must free after releasing the
// lock.
static unsigned long switch_from(task_t *prev, unsigned long sp, remains_t *remains) {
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

    // First, because if it wakes the shell, this core can run that next. Its
    // page tables are still loaded, but nothing is freed until we are done here.
    if (prev->state == TASK_DEAD)
        bury(prev, remains);

    task_t *next = sched_dequeue(&ready_queue);
    if (!next)
        next = idle;

    next->state = TASK_RUNNING;
    next->cpu = core;
    set_current_task(next);
    vm_switch(next->space);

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
    remains_t remains = { 0, 0 };

    spin_lock(&scheduler_lock);
    wake_sleepers();
    core_kicked[core] = 0;

    // Let a running task finish its quantum, unless it was just killed
    if (quantum_over || prev == &idle_tasks[core] || prev->state == TASK_DEAD)
        sp = switch_from(prev, sp, &remains);

    arm_timer();
    spin_unlock(&scheduler_lock);
    free_remains(&remains);
    return sp;
}

// From sched_switch() in vectors.S
unsigned long sched_switch_c(unsigned long sp) {
    remains_t remains = { 0, 0 };
    sp = switch_from(get_current_task(), sp, &remains);
    arm_timer();
    spin_unlock(&scheduler_lock);
    free_remains(&remains);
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

// Find a live task. The caller holds scheduler_lock.
static task_t *find_task(unsigned int task_id) {
    // Start at 1: slot 0 is the shell
    for (int i = 1; i < MAX_TASKS; i++)
        if (task_pool[i].id == task_id && task_pool[i].state != TASK_DEAD)
            return &task_pool[i];
    return 0;
}

// Returns 0, or 1 if the task has to unlock a mutex first. The caller holds
// scheduler_lock, and must free *remains after releasing it.
static int kill_locked(task_t *task, remains_t *remains) {
    // Dying with a mutex locked would leave everyone else waiting for it, and
    // what it protects half changed. mutex_unlock() finishes the job.
    if (task->mutexes_held > 0) {
        task->kill_pending = 1;
        return 1;
    }

    queue_remove(task);
    task->state = TASK_DEAD;
    if (task->cpu >= 0)
        // Its core is still using its memory, and will free it
        gic_send_sgi(task->cpu, GIC_SGI_RESCHEDULE);
    else
        bury(task, remains);
    return 0;
}

// Kill a task by ID (see task.h for the return values).
// Cannot kill the shell (task 0) or the calling task via this API.
int task_kill(unsigned int task_id) {
    remains_t remains = { 0, 0 };
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);

    // Don't kill self (use task_exit for that)
    task_t *task = find_task(task_id);
    int result = (task && task != get_current_task()) ? kill_locked(task, &remains) : -1;
    spin_unlock_irqrestore(&scheduler_lock, flags);
    if (result != 0) return result;
    free_remains(&remains);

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

// The caller holds scheduler_lock, taken with sched_lock(). It has been released
// when this returns.
static void sleep_until(unsigned long wake_time, const char *waiting_for) {
    task_t *self = get_current_task();

    self->sleep_until = wake_time;
    self->state = TASK_BLOCKED;
    self->waiting_for = waiting_for;

    task_t **link = &sleep_list.head;
    while (*link && (*link)->sleep_until <= wake_time)
        link = &(*link)->next;
    queue_insert(&sleep_list, link, self);

    sched_switch();
}

void task_sleep(unsigned int ms) {
    unsigned long wake_time = timer_get_ticks() + timer_ms_to_ticks(ms);
    unsigned long flags = sched_lock("task_sleep");
    sleep_until(wake_time, "sleep");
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

// ---- Foreground process ----

int task_is_foreground(void) {
    // Nobody else changes the answer while the process itself is running
    return foreground.id == (int)get_current_task()->id;
}

// A core that had a fault in the kernel never lets go of its task. The caller
// holds scheduler_lock.
static int foreground_core_crashed(void) {
    // Not find_task(): Ctrl+C may have marked it as dead already
    for (int i = 1; i < MAX_TASKS; i++)
        if ((int)task_pool[i].id == foreground.id && task_pool[i].cpu >= 0)
            return !smp_get_core_info(task_pool[i].cpu)->online;
    return 0;
}

void process_wait_foreground(void) {
    while (1) {
        unsigned long flags = sched_lock("process_wait_foreground");
        if (foreground.ended || foreground_core_crashed()) {
            int interrupted = foreground.interrupted;
            foreground.id = -1;
            foreground.waiter = 0;
            spin_unlock_irqrestore(&scheduler_lock, flags);
            if (interrupted) uart_puts("^C\n");
            return;
        }
        // bury() ends this sleep early. The time limit is for the two things
        // that don't wake us: a crash, and a full keyboard buffer.
        foreground.waiter = get_current_task();
        sleep_until(timer_get_ticks() + timer_ms_to_ticks(500), "program");
        irq_restore(flags);
        uart_drop_stuck_input();
    }
}

int foreground_running(void) {
    spin_lock(&scheduler_lock);
    int running = foreground.id >= 0 && !foreground.ended;
    spin_unlock(&scheduler_lock);
    return running;
}

// The process may be what this interrupt interrupted. Then schedule_irq(), at
// the end of the interrupt, leaves it.
void foreground_kill(void) {
    remains_t remains = { 0, 0 };
    spin_lock(&scheduler_lock);
    task_t *task = foreground.id >= 0 ? find_task(foreground.id) : 0;
    if (task) {
        foreground.interrupted = 1;
        kill_locked(task, &remains);
    }
    spin_unlock(&scheduler_lock);
    free_remains(&remains);
}
