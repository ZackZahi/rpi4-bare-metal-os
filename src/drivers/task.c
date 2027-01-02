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
//   - A task can also sleep until an event happens (event_wait). It is in the list of sleeping
//     tasks then, too, and whoever signals the event looks for it there.
//   - An urgent task, such as the USB driver's, doesn't wait in line: when its sleep is
//     over and no core is idle, the core that wakes it runs it at once. The task that
//     was running there goes on right after it.
//   - A core with nothing to run switches to its own idle task, which is
//     never in the queue.
//   - Switching task also switches to its page tables (vm.c). A process's
//     memory is freed once no core uses those tables any more. That happens with
//     interrupts off, so if it has much memory, the cleaner does it. This is a
//     task that isn't in task_pool, so ps doesn't show it and nobody can kill it.
//   - The kernel doesn't use the floating point registers, so they aren't in the
//     trapframe. Switching from or to a process saves or loads them (fp.S).
//   - One process at a time has the keyboard: the foreground process. The kernel's
//     own task (task 0) lends it to the shell, which lends it to a program that it
//     starts, and so on. When one of them ends, the keyboard goes back to its
//     lender. Task 0 sleeps until it has it back.
//   - Programs that are connected by pipes share the keyboard. They are a job, and
//     the lender gets it back when the last one has ended.
//   - Ctrl+C stops the foreground job, and those that lent it the keyboard.
//     A process can choose to survive that, or to get Ctrl+C as a key instead.
//     A program that is started just after Ctrl+C was pressed is stopped too.
//   - A process has a list of the programs it started (children), where bury()
//     writes how they ended. So wait() works even if their slots are reused.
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
#include "sync.h"
#include "screen.h"

_Static_assert((int)STATE_READY == TASK_READY && (int)STATE_RUNNING == TASK_RUNNING &&
               (int)STATE_WAITING == TASK_BLOCKED, "programs see the state as a number");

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

// Frees the memory of big processes that have ended
static struct {
    task_t task;
    vm_space_t *todo;       // List
    task_queue_t idle;      // The cleaner itself is in here if it has nothing to do
    task_queue_t waiters;   // Tasks in cleaner_wait()
} cleaner;

// A space with more pages than this is for the cleaner. Freeing fewer takes less time
// than telling it.
#define CLEANER_PAGES 256

static const char sleep_reason[] = "sleep";     // task->waiting_for in task_sleep()

// Who has the keyboard
static struct {
    unsigned int owner; // The job that has it. 0 is the kernel's own task.
    unsigned int first; // The process that task 0 lent it to: the shell
    process_end_t end;  // How that one ended
    task_t *waiter;     // Task in process_wait_foreground(), or 0
} keyboard;

event_t io_event;

static unsigned long children_ended;    // Counts them, to know which one was first

// What a dead process leaves behind. Freed after releasing scheduler_lock.
typedef struct {
    vm_space_t *space;
    fs_files_t *files;
} remains_t;

// In vectors.S: save this task and run the next one. Call with scheduler_lock
// held and IRQs off. Comes back, maybe on another core, with the lock released.
void sched_switch(void);

// In fp.S
void fp_save(fp_state_t *state);
void fp_load(const fp_state_t *state);
void fp_clear(fp_state_t *state);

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

static void cleaner_loop(void) {
    while (1) {
        unsigned long flags = sched_lock("cleaner");
        vm_space_t *space = cleaner.todo;
        if (space) {
            cleaner.todo = space->next;
            spin_unlock_irqrestore(&scheduler_lock, flags);
            vm_destroy(space);      // With interrupts on, and others get their turn
            continue;
        }
        task_t *task;
        while ((task = sched_dequeue(&cleaner.waiters)))
            sched_wake(task);
        sched_block(&cleaner.idle, "work");
        irq_restore(flags);
    }
}

int cleaner_wait(void) {
    unsigned long flags = sched_lock("cleaner_wait");
    int busy = cleaner.task.queue != &cleaner.idle;
    if (busy) sched_block(&cleaner.waiters, "memory");
    else      spin_unlock(&scheduler_lock);
    irq_restore(flags);
    return busy;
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

    // Adopt current context as task 0. It starts the shell, and waits for it.
    task_t *kernel = &task_pool[0];
    kernel->id = next_task_id++;
    kernel->state = TASK_RUNNING;
    kernel->cpu = 0;
    strcpy_local(kernel->name, "kernel");
    kernel->sp = 0;

    set_current_task(kernel);

    // Core 0's own context is task 0, so its idle task starts from scratch
    init_idle_task(0);
    init_task_trapframe(&idle_tasks[0], idle_loop, 0);

    task_start_service(&cleaner.task, cleaner_loop, "cleaner");
}

// Adopt a secondary core's current context as its idle task
void scheduler_init_core(unsigned int core_id) {
    init_idle_task(core_id);
    idle_tasks[core_id].state = TASK_RUNNING;
    idle_tasks[core_id].cpu = core_id;
    set_current_task(&idle_tasks[core_id]);
}

// Find a live task. The caller holds scheduler_lock.
static task_t *find_task(unsigned int task_id) {
    // Start at 1: slot 0 is the kernel's own task
    for (int i = 1; i < MAX_TASKS; i++)
        if (task_pool[i].id == task_id && task_pool[i].state != TASK_DEAD)
            return &task_pool[i];
    return 0;
}

// Also finds a dead one that is still on its core
static task_t *find_unburied(unsigned int task_id) {
    for (int i = 1; i < MAX_TASKS; i++)
        if (task_pool[i].id == task_id &&
            (task_pool[i].state != TASK_DEAD || task_pool[i].cpu >= 0))
            return &task_pool[i];
    return 0;
}

#define NO_JOB 0xFFFFFFFF       // For a process on a core that has crashed

// Find another task in the same job, as long as it isn't buried
static task_t *find_other_in_job(const task_t *task) {
    for (int i = 1; i < MAX_TASKS; i++) {
        task_t *other = &task_pool[i];
        if (other != task && other->job == task->job && task->job != NO_JOB &&
            (other->state != TASK_DEAD || other->cpu >= 0))
            return other;
    }
    return 0;
}

// Find a program that has the keyboard from this task
static task_t *find_borrower(const task_t *lender) {
    for (int i = 1; i < MAX_TASKS; i++)
        if (lender->id != 0 && task_pool[i].lender == lender->id && task_pool[i].job != NO_JOB &&
            (task_pool[i].state != TASK_DEAD || task_pool[i].cpu >= 0))
            return &task_pool[i];
    return 0;
}

// Return an error, and say why in the words of the kernel's own messages
static int fail(int code, const char *text, const char **error) {
    *error = text;
    return code;
}

// Has Ctrl+C stopped a program that this process connected with the one that it starts now?
static int job_was_stopped(const task_t *self) {
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (self->children[i].id != 0 && self->children[i].ended &&
            self->children[i].end.reason == END_CTRL_C)
            return 1;
    // Or it is about to end
    for (int i = 1; i < MAX_TASKS; i++)
        if (task_pool[i].lender == self->id && task_pool[i].end.reason == END_CTRL_C &&
            (task_pool[i].state != TASK_DEAD || task_pool[i].cpu >= 0))
            return 1;
    return 0;
}

static int kill_locked(task_t *task, int reason, remains_t *remains);
static void free_remains(remains_t *r);

// entry_point: for a task in kernel mode. A process has the other arguments
// instead. Returns the task's ID, or ERR_... and why in *error.
static int create_task(const char *name, void (*entry_point)(void),
                       const user_start_t *user, remains_t memory, int spawn_flags,
                       const char **error) {
    task_t *self = get_current_task();
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);

    // Ctrl+C while a process was starting another one is meant for both
    if (self->kill_pending) {
        spin_unlock_irqrestore(&scheduler_lock, flags);
        return fail(ERR_NOT_ALLOWED, "stopped", error);
    }

    child_t *child = 0;
    if (self->space) {
        for (int i = 0; i < MAX_CHILDREN && !child; i++)
            if (self->children[i].id == 0) child = &self->children[i];
        if (!child) {
            spin_unlock_irqrestore(&scheduler_lock, flags);
            return fail(ERR_TOO_MANY_TASKS, "too many programs that weren't waited for", error);
        }
    }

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
        return fail(ERR_TOO_MANY_TASKS, "too many tasks", error);
    }

    unsigned int id = next_task_id++;
    task->id = id;
    task->state = TASK_READY;
    task->mutexes_held = 0;
    task->kill_pending = 0;
    task->space = memory.space;
    task->files = memory.files;
    strcpy_local(task->name, name);

    task->parent = child ? self->id : 0;
    for (int i = 0; i < MAX_CHILDREN; i++)
        task->children[i].id = 0;
    task->child_queue.head = 0;
    task->end = (process_end_t){ END_KILLED, 0 };
    task->job = id;
    task->lender = 0;
    task->survives_ctrl_c = 0;
    task->catches_ctrl_c = 0;
    task->on_ctrl_c = 0;
    task->interrupted = 0;
    task->raw_output = 0;
    task->text_rows = task->text_columns = 0;
    task->ran = 0;
    fp_clear(&task->fp);        // It shouldn't see what the last program in this slot left
    if (child) {
        child->id = id;
        child->ended = 0;
        child->has_keyboard = 0;
    }

    // Before it can run, or its first read could come too early
    int stop = 0;
    task_t *borrower = (spawn_flags & SPAWN_JOIN) ? find_borrower(self) : 0;
    if (borrower || ((spawn_flags & SPAWN_KEYBOARD) && keyboard.owner == self->job)) {
        // The user can press Ctrl+C before the program has the keyboard. If we catch it,
        // it is a key that we haven't read, or it stopped only the first ones of a job.
        stop = child && (((spawn_flags & SPAWN_JOIN) && job_was_stopped(self)) ||
                         (!borrower && uart_take_ctrl_c()));
        if (borrower) task->job = borrower->job;
        else          keyboard.owner = id;
        task->lender = self->id;
        self->survives_ctrl_c = (spawn_flags & SPAWN_SURVIVE) != 0;
        if (self->id == 0) keyboard.first = id;
        if (child) child->has_keyboard = 1;
    }

    init_task_trapframe(task, entry_point, user);
    remains_t remains = { 0, 0 };
    if (stop) kill_locked(task, END_CTRL_C, &remains);  // wait() will tell
    else      sched_wake(task);

    spin_unlock_irqrestore(&scheduler_lock, flags);
    free_remains(&remains);
    return id;
}

void task_create(void (*entry_point)(void), const char *name) {
    const char *error;
    if (create_task(name, entry_point, 0, (remains_t){ 0, 0 }, 0, &error) < 0) {
        uart_lock();
        uart_puts("[sched] ERROR: ");
        uart_puts(error);
        uart_puts("\n");
        uart_unlock();
    }
}

void task_start_service(task_t *task, void (*entry_point)(void), const char *name) {
    strcpy_local(task->name, name);
    task->cpu = -1;
    init_task_trapframe(task, entry_point, 0);
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);
    sched_wake(task);
    spin_unlock_irqrestore(&scheduler_lock, flags);
}

// Free what a process had. Not while holding scheduler_lock.
static void free_remains(remains_t *r) {
    if (r->space && r->space->pages > CLEANER_PAGES) {
        unsigned long flags = spin_lock_irqsave(&scheduler_lock);
        r->space->next = cleaner.todo;
        cleaner.todo = r->space;
        if (sched_dequeue(&cleaner.idle))
            sched_wake(&cleaner.task);
        spin_unlock_irqrestore(&scheduler_lock, flags);
    } else if (r->space) {
        vm_destroy(r->space);
    }
    if (r->files) fs_files_destroy(r->files);
}

// Put the arguments at the start of a new process's stack: first the array of
// pointers that argv points to, which ends with a 0, then the text.
// Returns 0, or an error.
static int push_args(vm_space_t *space, int argc, const char *const argv[],
                     user_start_t *start, const char **error) {
    unsigned long text_size = 0;
    for (int i = 0; i < argc; i++) {
        const char *p = argv[i];
        while (*p) p++;
        text_size += p - argv[i] + 1;
        if (text_size > PROCESS_ARGS_MAX) return fail(ERR_TOO_BIG, "arguments are too long", error);
    }
    unsigned long array_size = (argc + 1) * sizeof(char *);
    if (array_size > PROCESS_ARGS_MAX - text_size) return fail(ERR_TOO_BIG, "too many arguments", error);

    if (text_size + array_size > (PROCESS_END - space->stack) / 2)
        return fail(ERR_TOO_BIG, "arguments are too long for this program", error);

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
// Returns 0, or an error.
static int load_program(vm_space_t *space, const char *path, int argc,
                        const char *const argv[], user_start_t *start, const char **error) {
    // Our own copy, because another task could change the file while we read it
    void *file;
    long size = fs_load(path, &file);
    if (size < 0)
        return fail(size, size == ERR_NOT_FOUND || size == ERR_NOT_FOLDER ? "no such file" :
                          size == ERR_IS_FOLDER ? "is a directory" :
                          size == ERR_TOO_BIG   ? "the file is too big" :
                          size == ERR_NAME      ? "the name is too long" :
                          size == ERR_CARD      ? "can't read the card" : "not enough memory", error);

    int result = elf_load(space, file, size, &start->entry, error);
    kfree(file);
    if (result != 0) return result;
    return push_args(space, argc, argv, start, error);
}

int process_create(const char *path, int argc, const char *const argv[], int flags,
                   const int *fds, const char **error) {
    // The task is named after the file, without the directories
    const char *file_name = path;
    for (const char *p = path; *p; p++)
        if (*p == '/') file_name = p + 1;
    char name[sizeof(((task_t *)0)->name)];
    unsigned int n = 0;
    for (; file_name[n] && n < sizeof(name) - 1; n++)
        name[n] = file_name[n];
    name[n] = '\0';

    int result;
    do {
        remains_t memory = { vm_create(), fs_files_create(fds) };
        user_start_t start;
        if (!memory.space)
            result = fail(ERR_TOO_MANY_TASKS, "too many processes", error);
        else if (!memory.files)
            result = fail(ERR_NO_MEMORY, "not enough memory", error);
        else
            result = load_program(memory.space, path, argc, argv, &start, error);
        if (result == 0)
            result = create_task(name, 0, &start, memory, flags, error);
        if (result >= 0) return result;
        free_remains(&memory);
        // If a big program has just ended, what it had may be on its way
    } while ((result == ERR_NO_MEMORY || result == ERR_TOO_MANY_TASKS) && cleaner_wait());
    return result;
}

// ---- Switching ----

// Tell the process that started this one how it ended
static void tell_parent(task_t *task) {
    task_t *parent = task->parent ? find_task(task->parent) : 0;
    if (!parent) return;
    for (int i = 0; i < MAX_CHILDREN; i++) {
        child_t *child = &parent->children[i];
        if (child->id != task->id) continue;
        child->end = task->end;
        child->ended = ++children_ended;
    }
    // If it waits for another child, it will go back to sleep
    if (sched_dequeue(&parent->child_queue))
        sched_wake(parent);
}

// A process has ended. If it was the last one of the job that has the keyboard, that
// goes back to whoever lent it.
static void return_keyboard(task_t *task) {
    if (keyboard.first == task->id) keyboard.end = task->end;

    // If it had lent the keyboard to others, they will give it to the rest of its
    // job. If there is nobody else, its own lender takes its place.
    task_t *other = find_other_in_job(task);
    for (int i = 1; i < MAX_TASKS; i++)
        if (task_pool[i].lender == task->id)
            task_pool[i].lender = other ? other->id : task->lender;

    if (keyboard.owner != task->job || other) return;
    task_t *lender = task->lender ? find_unburied(task->lender) : 0;
    keyboard.owner = lender ? lender->job : 0;

    if (lender && lender->state != TASK_DEAD) {
        for (int i = 0; i < MAX_CHILDREN; i++)
            lender->children[i].has_keyboard = 0;
        if (sched_dequeue(&lender->child_queue))
            sched_wake(lender);
    }
    // Task 0 isn't in the list if it has woken up just now by itself
    if (keyboard.owner == 0 && keyboard.waiter && keyboard.waiter->queue == &sleep_list) {
        queue_remove(keyboard.waiter);
        sched_wake(keyboard.waiter);
    }
}

// A task is dead and no core uses it any more. Take what has to be freed, and
// let those who are waiting for it know.
static void bury(task_t *task, remains_t *remains) {
    remains->space = task->space;
    remains->files = task->files;
    task->space = 0;
    task->files = 0;

    if (!remains->space) return;    // Not a process
    tell_parent(task);
    return_keyboard(task);
    screen_release(task->id);
}

// Leave prev, whose registers are saved at sp, and pick what this core runs
// next. Call with scheduler_lock held, on this core's IRQ stack: once the
// lock is released, another core can safely resume prev.
// If prev has ended, *remains is what the caller must free after releasing the
// lock.
// interrupted: prev's turn isn't over, but an urgent task has to run
static unsigned long switch_from(task_t *prev, unsigned long sp, int interrupted,
                                 remains_t *remains) {
    unsigned int core = smp_core_id();
    task_t *idle = &idle_tasks[core];

    prev->sp = sp;
    prev->cpu = -1;
    task_t *urgent = ready_queue.head && ready_queue.head->urgent ? ready_queue.head : 0;

    // Still RUNNING means it could go on, so it gets back in line. BLOCKED
    // tasks are already in the queue they wait in, and DEAD ones in none.
    if (prev->state == TASK_RUNNING) {
        prev->state = TASK_READY;
        // A task that was interrupted for an urgent one still has its turn
        if (prev != idle && interrupted && urgent)
            queue_insert(&ready_queue, &urgent->next, prev);
        else if (prev != idle)
            queue_push(&ready_queue, prev);
    }

    // First, because if it wakes another task, this core can run that next. Its
    // page tables are still loaded, but nothing is freed until we are done here.
    if (prev->state == TASK_DEAD)
        bury(prev, remains);

    task_t *next = sched_dequeue(&ready_queue);
    if (!next)
        next = idle;

    unsigned long now = timer_get_ticks();
    prev->ran += now - prev->started;
    next->started = now;

    next->state = TASK_RUNNING;
    next->cpu = core;
    set_current_task(next);
    vm_switch(next->space);

    // Kernel tasks don't touch these registers. A process that has ended has no space
    // any more, and its numbers aren't needed.
    if (next != prev) {
        if (prev->space) fp_save(&prev->fp);
        if (next->space) fp_load(&next->fp);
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

// Is there an urgent task that no idle core is about to run?
static int urgent_needs_us(void) {
    if (!ready_queue.head || !ready_queue.head->urgent) return 0;
    for (int i = 0; i < NUM_CORES; i++)
        if (idle_tasks[i].cpu >= 0 && core_kicked[i]) return 0;
    return 1;
}

// From an interrupt: a tick, a sleeping task that is due, or another core
// asking us to look for work
// A process that gets Ctrl+C as a key may be busy with something else than reading keys. If it has
// asked for that, make it call a function. Only if the interrupt came while it ran its own code: in
// a system call, it is the kernel's state that is in the trapframe at sp.
static void tell_about_ctrl_c(unsigned long sp) {
    task_t *task = get_current_task();
    unsigned long *regs = (unsigned long *)sp;
    if (!task->on_ctrl_c || !task->space || !task->catches_ctrl_c || task->state == TASK_DEAD ||
        keyboard.owner != task->job || (regs[32] & 0xF) != 0 || !uart_ctrl_c_waiting())
        return;
    // If the function jumped out (longjmp), it never came back to process_resume()
    if (task->interrupted && regs[33] < task->before[33]) return;

    for (int i = 0; i < 34; i++)
        task->before[i] = regs[i];
    task->interrupted = 1;
    regs[31] = task->on_ctrl_c;
    regs[32] = 0;               // EL0, IRQs enabled, as when it started
    regs[33] = (regs[33] & ~0xFUL) - 16;    // Lower than before, for the check above
}

unsigned long schedule_irq(unsigned long sp, int quantum_over) {
    unsigned int core = smp_core_id();
    task_t *prev = get_current_task();
    remains_t remains = { 0, 0 };

    spin_lock(&scheduler_lock);
    wake_sleepers();
    core_kicked[core] = 0;

    // Let a running task finish its quantum, unless it was just killed
    int leave = quantum_over || prev == &idle_tasks[core] || prev->state == TASK_DEAD;
    if (leave || urgent_needs_us())
        sp = switch_from(prev, sp, !leave, &remains);
    tell_about_ctrl_c(sp);

    arm_timer();
    spin_unlock(&scheduler_lock);
    free_remains(&remains);
    return sp;
}

// From sched_switch() in vectors.S
unsigned long sched_switch_c(unsigned long sp) {
    remains_t remains = { 0, 0 };
    sp = switch_from(get_current_task(), sp, 0, &remains);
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
    if (task->urgent) queue_insert(&ready_queue, &ready_queue.head, task);
    else              queue_push(&ready_queue, task);

    // Find an idle core for it. That can be this one: it is in an interrupt, or just
    // left a task that ended. If all are busy, the task waits for the next core to
    // finish its quantum or block.
    unsigned int self = smp_core_id();
    for (unsigned int i = 0; i < NUM_CORES; i++) {
        unsigned int core = (self + i) % NUM_CORES;
        if (idle_tasks[core].cpu < 0 || core_kicked[core] ||
            !smp_get_core_info(core)->online)
            continue;
        core_kicked[core] = 1;
        gic_send_sgi(core, GIC_SGI_RESCHEDULE);
        return;
    }
}

void sched_die(void) {
    get_current_task()->state = TASK_DEAD;
    sched_switch();
}

// ---- Task calls ----

// Copy text, and fill the rest with zeroes: a program shouldn't get to see what
// was in this memory before
static void copy_text(char *dst, const char *src, unsigned long size) {
    for (unsigned long i = 0; i < size; i++) {
        dst[i] = i < size - 1 ? *src : '\0';
        if (*src) src++;
    }
}

int task_list(task_info_t *tasks) {
    int count = 0;
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);
    unsigned long now = timer_get_ticks();
    for (int i = 0; i < MAX_TASKS; i++) {
        task_t *task = &task_pool[i];
        if (task->state == TASK_DEAD) continue;
        task_info_t *info = &tasks[count++];
        info->id = task->id;
        info->parent = task->parent;
        info->state = task->state;
        info->core = task->cpu;
        copy_text(info->name, task->name, sizeof(info->name));
        copy_text(info->waiting_for, task->state == TASK_BLOCKED ? task->waiting_for : "",
                  sizeof(info->waiting_for));
        // Task 0 is in the sleep list too while it waits for the shell
        int sleeps = task->queue == &sleep_list && task->waiting_for == sleep_reason;
        info->sleep_left = sleeps && task->sleep_until > now ?
                           (task->sleep_until - now) / timer_ms_to_ticks(1) : 0;
    }
    spin_unlock_irqrestore(&scheduler_lock, flags);
    return count;
}

// reason: END_... for its parent. Returns 0, or 1 if the task has to unlock a
// mutex first. The caller holds scheduler_lock, and must free *remains after
// releasing it.
static int kill_locked(task_t *task, int reason, remains_t *remains) {
    task->end = (process_end_t){ reason, 0 };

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
// Cannot kill the kernel's own task (0) or the calling task via this API.
int task_kill(unsigned int task_id) {
    remains_t remains = { 0, 0 };
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);

    // Don't kill self (use task_exit for that)
    task_t *task = find_task(task_id);
    int result = (task && task != get_current_task()) ? kill_locked(task, END_KILLED, &remains) :
                 task || task_id == 0 ? ERR_NOT_ALLOWED : ERR_NO_TASK;
    spin_unlock(&scheduler_lock);
    // Before interrupts are on again. After that the caller can be killed itself,
    // and nobody would free this.
    free_remains(&remains);
    irq_restore(flags);
    if (result != 0) return result;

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

// event: what else ends the sleep, or 0. The caller holds scheduler_lock, taken with
// sched_lock(). It has been released when this returns.
static void sleep_until(unsigned long wake_time, event_t *event, const char *waiting_for) {
    task_t *self = get_current_task();

    self->sleep_until = wake_time;
    self->event = event;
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
    sleep_until(wake_time, 0, sleep_reason);
    irq_restore(flags);
}

int event_wait(event_t *event, unsigned int seen, unsigned int ms) {
    unsigned long wake_time = timer_get_ticks() + timer_ms_to_ticks(ms);
    unsigned long flags = sched_lock("event_wait");
    if (event->count == seen && ms > 0) sleep_until(wake_time, event, "event");
    else                                spin_unlock(&scheduler_lock);
    irq_restore(flags);
    return event->count != seen;
}

void event_signal_locked(event_t *event) {
    event->count++;
    for (task_t *task = sleep_list.head, *next; task; task = next) {
        next = task->next;
        if (task->event != event) continue;
        queue_remove(task);
        sched_wake(task);
    }
    // If all cores are busy, an urgent task runs here, as soon as interrupts are on
    if (urgent_needs_us()) gic_send_sgi(smp_core_id(), GIC_SGI_RESCHEDULE);
}

void event_signal(event_t *event) {
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);
    event_signal_locked(event);
    spin_unlock_irqrestore(&scheduler_lock, flags);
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

// ---- Processes that start others ----

void process_exit(int reason, int code) {
    // When the prompt is back, what the program wrote should be on the SD card
    fs_sync();
    // If we were killed just before this, that is what counts: then this
    // doesn't return
    sched_lock("process_exit");
    get_current_task()->end = (process_end_t){ reason, code };
    sched_die();
}

int process_has_parent(void) {
    task_t *self = get_current_task();
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);
    int result = self->parent && find_task(self->parent);
    spin_unlock_irqrestore(&scheduler_lock, flags);
    return result;
}

int process_wait(unsigned int id, process_end_t *end, int block) {
    task_t *self = get_current_task();
    while (1) {
        unsigned long flags = sched_lock("process_wait");
        int exists = 0;
        child_t *first = 0;         // Of those that have ended
        for (int i = 0; i < MAX_CHILDREN; i++) {
            child_t *child = &self->children[i];
            if (child->id == 0 || (id != WAIT_ANY && child->id != id)) continue;
            exists = 1;
            // A child can end before a program that it lent our keyboard to. If we
            // went on then, we couldn't read any keys yet.
            if (child->ended && !child->has_keyboard && (!first || child->ended < first->ended))
                first = child;
        }

        int result = exists ? 0 : ERR_NO_TASK;
        if (first) {
            result = first->id;
            *end = first->end;
            first->id = 0;
        }
        if (first || !exists || !block) {
            spin_unlock_irqrestore(&scheduler_lock, flags);
            return result;
        }
        sched_block(&self->child_queue, "program");
        irq_restore(flags);
    }
}

// ---- Keyboard ----

int task_is_foreground(void) {
    // It can come back to us at any moment, when a program that we lent it to
    // ends. Only others in our job can lend it to someone else.
    return *(volatile unsigned int *)&keyboard.owner == get_current_task()->job;
}

// A core that had a fault in the kernel never lets go of its task. Find a task in the
// foreground job that this has happened to. The caller holds scheduler_lock.
static task_t *find_crashed(void) {
    for (int i = 1; i < MAX_TASKS; i++) {
        task_t *task = &task_pool[i];
        if (task->job == keyboard.owner && task->cpu >= 0 &&
            !smp_get_core_info(task->cpu)->online)
            return task;
    }
    return 0;
}

process_end_t process_wait_foreground(void) {
    while (1) {
        unsigned long flags = sched_lock("process_wait_foreground");
        task_t *task;
        while (keyboard.owner != 0 && (task = find_crashed())) {
            // This process will never end, so the shell that waits for it would
            // never go on. Tell it that it has. Its memory can't be freed: that
            // core still uses it.
            task->end = (process_end_t){ END_FAULT, 0 };
            tell_parent(task);
            return_keyboard(task);
            screen_release(task->id);
            task->job = NO_JOB;
            task->lender = 0;
        }
        if (keyboard.owner == 0) {
            process_end_t end = keyboard.end;
            keyboard.waiter = 0;
            spin_unlock_irqrestore(&scheduler_lock, flags);
            return end;
        }
        // return_keyboard() ends this sleep early. The time limit is for the two
        // things that don't wake us: a crash, and a full keyboard buffer.
        keyboard.waiter = get_current_task();
        sleep_until(timer_get_ticks() + timer_ms_to_ticks(500), 0, "program");
        irq_restore(flags);
        uart_drop_stuck_input();
    }
}

unsigned long process_time_us(void) {
    // With interrupts off, so that it isn't moved to another core in between
    unsigned long flags = irq_save();
    task_t *self = get_current_task();
    unsigned long ticks = self->ran + (timer_get_ticks() - self->started);
    irq_restore(flags);
    return timer_ticks_to_us(ticks);
}

void process_catch_ctrl_c(int on) {
    get_current_task()->catches_ctrl_c = on;
}

void process_on_ctrl_c(unsigned long function) {
    get_current_task()->on_ctrl_c = function;
}

int process_resume(unsigned long *regs) {
    task_t *self = get_current_task();
    if (!self->interrupted) return -1;
    for (int i = 0; i < 34; i++)
        regs[i] = self->before[i];
    self->interrupted = 0;
    return 0;
}

// Stop the job that has the keyboard, and the ones that lent it, up to a process that
// asked to survive this. The shell does.
//
// One of them may be what this interrupt interrupted. Then schedule_irq(), at
// the end of the interrupt, leaves it.
void foreground_ctrl_c(unsigned char key, int always, msgq_t *typed) {
    remains_t remains[MAX_TASKS];
    int count = 0;

    // Decide and act without letting go of the lock. The keyboard could go back to
    // a shell in between, which would then be killed instead of its program.
    spin_lock(&scheduler_lock);
    unsigned int job = keyboard.owner;
    int catches = 0;
    for (int i = 1; i < MAX_TASKS; i++)
        if (task_pool[i].job == job && task_pool[i].state != TASK_DEAD)
            catches |= task_pool[i].catches_ctrl_c;
    if (job == 0 || (catches && !always)) {
        // Also with the lock. If the shell starts a program right now, that finds the key.
        msgq_send_locked(typed, &key);
        spin_unlock(&scheduler_lock);
        return;
    }
    typed->count = 0;       // That was for the program, not for who comes next
    while (1) {
        unsigned int lender = 0;
        for (int i = 1; i < MAX_TASKS; i++) {
            task_t *task = &task_pool[i];
            // It can be dead already, if it was just ending by itself
            if (task->job != job || (task->state == TASK_DEAD && task->cpu < 0)) continue;
            lender = task->lender;      // The same for the whole job
            if (task->state == TASK_DEAD) continue;
            remains[count] = (remains_t){ 0, 0 };
            kill_locked(task, END_CTRL_C, &remains[count++]);
        }
        // Killing the last one can have given the keyboard back to the lender, but
        // the lender itself is still there
        task_t *task = lender ? find_unburied(lender) : 0;
        if (!task || task->survives_ctrl_c) break;
        job = task->job;
    }
    spin_unlock(&scheduler_lock);

    for (int i = 0; i < count; i++)
        free_remains(&remains[i]);
}
