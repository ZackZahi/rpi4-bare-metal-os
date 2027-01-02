// task.h - Task scheduler header

#ifndef TASK_H
#define TASK_H

#include "syscall.h"

#define MAX_TASKS 16
#define MAX_CHILDREN 16     // Programs that a process has started and not waited for yet

typedef enum {
    TASK_READY,
    TASK_RUNNING,
    TASK_BLOCKED,       // Sleeping, or waiting for a mutex or a message
    TASK_DEAD
} task_state_t;

struct task;
struct vm_space;
struct fs_files;
struct msgq;

// Something that can happen again and again, and that tasks can wait for
typedef struct {
    volatile unsigned int count;    // How many times it has happened
} event_t;

// List of tasks. A task is in at most one: the ready queue, the sleep list, or the waiters of a mutex or message queue.
typedef struct {
    struct task *head;
} task_queue_t;

// What a process remembers about a program it started, until it calls wait()
typedef struct {
    unsigned int id;            // 0 = this entry is free
    unsigned long ended;        // 0 = still running. A lower number ended earlier.
    int has_keyboard;           // It, or a program in its job or that it lent it to,
                                // has our keyboard
    process_end_t end;
} child_t;

// The floating point registers of a program (see src/fp.S)
typedef struct {
    unsigned long v[32][2];     // 128 bits each
    unsigned long fpsr;         // Status
    unsigned long fpcr;         // Settings, such as how to round
} __attribute__((aligned(16))) fp_state_t;

_Static_assert(sizeof(fp_state_t) == 33 * 16, "fp.S uses this layout");

typedef struct task {
    unsigned long sp;
    unsigned long stack[1024];  // 8KB stack. For a process, only kernel code uses it.
    volatile task_state_t state;
    volatile int cpu;           // Core whose registers/stack it is using, or -1
    unsigned int id;
    char name[32];
    unsigned long sleep_until;  // Wake-up time, in timer_get_ticks() units
    event_t *event;             // Its sleep also ends when this happens, or 0
    struct task *next;          // Next task in the same queue
    task_queue_t *queue;        // Queue it is in, or 0
    const char *waiting_for;    // Shown by ps while blocked
    void *msg;                  // Message being sent or received while blocked
    unsigned int mutexes_held;
    int urgent;                 // See task_start_service()
    int kill_pending;           // Killed, but still holding a mutex
    struct vm_space *space;     // Private memory if it is a process, or 0
    struct fs_files *files;     // Its open files and current folder if it is a process, or 0

    // Only for processes. Others are named by ID, because a slot can be reused.
    unsigned int parent;        // Process that started it, or 0 if the kernel did
    child_t children[MAX_CHILDREN];
    task_queue_t child_queue;   // It is in here itself while it waits for a child
    process_end_t end;          // How it ended
    unsigned int job;           // Programs that share the keyboard have the same number:
                                // the ID of the first one. A process alone has its own.
    unsigned int lender;        // Who gets the keyboard back from its job. 0 is the kernel.
    int survives_ctrl_c;        // While it has lent out the keyboard
    int catches_ctrl_c;         // While it has the keyboard itself
    unsigned long on_ctrl_c;    // For the on_ctrl_c system call: an address in the program, or 0
    int interrupted;            // It runs that function now. These are the registers from before:
    unsigned long before[34];   // x0-x30, PC, processor state, SP
    int raw_output;             // For the raw_output system call
    unsigned short text_rows, text_columns;     // For the text_size system call, 0 = not used
    unsigned long ran;          // How long it was on a core, in timer_get_ticks() units,
    unsigned long started;      // without the time since it got the one that it is on now
    fp_state_t fp;              // While it isn't on a core
} task_t;

// Scheduler API
void scheduler_init(void);                      // Core 0, before IRQs are on
void scheduler_init_core(unsigned int core_id);  // Each secondary core
void task_create(void (*entry_point)(void), const char *name);

// Start a kernel task that isn't in the pool: it takes no slot, ps doesn't show it and nobody
// can kill it. task: zeroed memory for it. It must never end.
// If task->urgent is 1, it doesn't wait for a core when its sleep is over: it interrupts
// another task. That is for drivers that must not be late, and never work for long.
void task_start_service(task_t *task, void (*entry_point)(void), const char *name);

// Start a process: a task that runs a program in user mode. path: an ELF file in
// the filesystem. It is copied to private memory (see vm.h), which is freed when
// the process ends, so the file can change or go away in the meantime.
// argc, argv: the arguments for its main(), in kernel memory. The first one is
//   the program's name.
// flags: SPAWN_... from syscall.h. If the kernel's own task uses SPAWN_KEYBOARD, it
//   must then call process_wait_foreground().
// fds: which files it gets, as for fs_files_create().
// Returns the task's ID, or ERR_... (syscall.h), and then *error says why.
//
// A caller that can be killed must hold a mutex, or what is allocated here would
// be lost: with a mutex locked, a task only dies once it unlocks it.
int process_create(const char *path, int argc, const char *const argv[], int flags,
                   const int *fds, const char **error);

// Bytes for the arguments, with 8 for each pointer. They can also take half of the program's stack
// at most, and that is 16 KB if the program doesn't ask for more.
#define PROCESS_ARGS_MAX 32768

// For the wait system call. id: a child of the current process, or WAIT_ANY.
// Returns the child's ID, 0 if block is 0 and it hasn't ended, or ERR_NO_TASK if
// there is no such child. A child can only be waited for once.
int process_wait(unsigned int id, process_end_t *end, int block);

// End the current process. Doesn't return.
void process_exit(int reason, int code);

int process_has_parent(void);   // Will another process hear how this one ends?

// For the kernel's own task, after it started a process with SPAWN_KEYBOARD: sleep
// until it has the keyboard back. Returns how that process ended.
process_end_t process_wait_foreground(void);

// The memory of a big process is freed after it has ended, by a task of its own (the
// cleaner). If that is busy, wait until it is done and return 1. Otherwise return 0.
int cleaner_wait(void);

int task_is_foreground(void);           // Does the current process have the keyboard, maybe
                                        // together with others in its job?

// For the catch_ctrl_c system call: does the current process get Ctrl+C as a key?
void process_catch_ctrl_c(int on);

// For the on_ctrl_c and resume system calls (syscall.h). regs: the trapframe (vectors.S) of the
// current process, in which process_resume() puts what was interrupted. Returns 0, or -1 if
// nothing was.
void process_on_ctrl_c(unsigned long function);
int process_resume(unsigned long *regs);

unsigned long process_time_us(void);    // How long the current process has used a core

// For the UART's interrupt handler, when Ctrl+C or Ctrl+\ arrives (key). Stops the
// programs that have the keyboard and empties the queue of typed keys. But if the key is
// for whoever has the keyboard, it goes in that queue. That is the kernel, or a process
// that catches Ctrl+C.
// always: also stop a process that catches Ctrl+C
void foreground_ctrl_c(unsigned char key, int always, struct msgq *typed);

void task_yield(void);                // Let another ready task run
void task_sleep(unsigned int ms);
void task_exit(void);

// Sleep until event->count isn't `seen` any more, or until the time is over. Returns 1 if the event
// has happened. To miss nothing, read the count first, then look if there is something to
// do, and if not, call this.
int event_wait(event_t *event, unsigned int seen, unsigned int ms);

// The event has happened: wake everyone who waits for it. Interrupt handlers can call this too. It
// takes scheduler_lock, and the other one is for callers that have that.
void event_signal(event_t *event);
void event_signal_locked(event_t *event);

// Something has changed that a program could be waiting for: a pipe, a socket or a key. There is only
// one of these for all, so whoever waits has to look if it was for them.
extern event_t io_event;

// Kill task by ID. Returns 0 = killed, 1 = it holds a mutex and will die as
// soon as it unlocks it, ERR_NO_TASK, or ERR_NOT_ALLOWED: the kernel's own or the caller.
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

// For the list_tasks system call: describe all tasks at one moment. tasks needs
// room for MAX_TASKS entries. Returns how many there are.
int task_list(task_info_t *tasks);

#endif // TASK_H
