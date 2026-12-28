// task.h - Task scheduler header

#ifndef TASK_H
#define TASK_H

#define MAX_TASKS 8

typedef enum {
    TASK_READY,
    TASK_RUNNING,
    TASK_BLOCKED,       // Sleeping, or waiting for a mutex or a message
    TASK_DEAD
} task_state_t;

struct task;
struct vm_space;
struct fs_files;

// List of tasks. A task is in at most one: the ready queue, the sleep list, or the waiters of a mutex or message queue.
typedef struct {
    struct task *head;
} task_queue_t;

typedef struct task {
    unsigned long sp;
    unsigned long stack[1024];  // 8KB stack. For a process, only kernel code uses it.
    volatile task_state_t state;
    volatile int cpu;           // Core whose registers/stack it is using, or -1
    unsigned int id;
    char name[32];
    unsigned long sleep_until;  // Wake-up time, in timer_get_ticks() units
    struct task *next;          // Next task in the same queue
    task_queue_t *queue;        // Queue it is in, or 0
    const char *waiting_for;    // Shown by ps while blocked
    void *msg;                  // Message being sent or received while blocked
    unsigned int mutexes_held;
    int kill_pending;           // Killed, but still holding a mutex
    struct vm_space *space;     // Private memory if it is a process, or 0
    struct fs_files *files;     // Files it has open if it is a process, or 0
} task_t;

// Scheduler API
void scheduler_init(void);                      // Core 0, before IRQs are on
void scheduler_init_core(unsigned int core_id);  // Each secondary core
void task_create(void (*entry_point)(void), const char *name);

// Start a process: a task that runs a program in user mode. path: an ELF file in
// the filesystem. It is copied to private memory (see vm.h), which is freed when
// the process ends, so the file can change or go away in the meantime.
// argc, argv: the arguments for its main(), in kernel memory. The first one is
//   the program's name.
// foreground: the process gets the keyboard, and Ctrl+C stops it. There can only
//   be one, and the caller must then call process_wait_foreground().
// Returns the task's ID, or -1 on failure, after printing why.
int process_create(const char *path, int argc, const char *const argv[], int foreground);

// Sleep until the foreground process has ended, for whatever reason
void process_wait_foreground(void);

int task_is_foreground(void);           // Is the current task that process?

// For the UART's interrupt handler, when Ctrl+C arrives
int foreground_running(void);
void foreground_kill(void);

void task_yield(void);                // Let another ready task run
void task_sleep(unsigned int ms);
void task_exit(void);

// Kill task by ID. Returns 0 = killed, -1 = not found, or 1 = it holds a mutex
// and will die as soon as it unlocks it.
int task_kill(unsigned int task_id);

// Called from irq_handler_c. quantum_over: the current task's turn has ended.
unsigned long schedule_irq(unsigned long current_sp, int quantum_over);

// ---- Building blocks for sync.c ----
// The caller holds scheduler_lock, taken with sched_lock().

// Take scheduler_lock. what: the function name to blame if the caller isn't
// allowed to block. Doesn't return if the calling task has been killed.
unsigned long sched_lock(const char *what);

// Put the current task in a queue and run something else. Returns once
// another task has called sched_wake() on it, with scheduler_lock released
// and IRQs still off.
void sched_block(task_queue_t *queue, const char *waiting_for);

// Take the first task out of a queue, or return 0
task_t *sched_dequeue(task_queue_t *queue);

// Make a task that is in no queue ready to run, on an idle core if there is one
void sched_wake(task_t *task);

// End the current task. Doesn't return.
void sched_die(void);

// Task info
task_t *get_current_task(void);  // Task running on the calling core
task_t *get_task_pool(void);

#endif // TASK_H
