// task.h - Task scheduler header

#ifndef TASK_H
#define TASK_H

#define MAX_TASKS 8

typedef enum {
    TASK_READY,
    TASK_RUNNING,
    TASK_BLOCKED,
    TASK_DEAD
} task_state_t;

typedef struct task {
    unsigned long sp;
    unsigned long stack[1024];  // 8KB stack
    volatile task_state_t state;
    volatile int cpu;           // Core whose registers/stack it is using, or -1
    unsigned int id;
    char name[32];
    unsigned long sleep_until;
    struct task *next;
} task_t;

// Scheduler API
void scheduler_init(void);                      // Core 0, before IRQs are on
void scheduler_init_core(unsigned int core_id);  // Each secondary core
void task_create(void (*entry_point)(void), const char *name);
void schedule(void);
void task_yield(void);
void task_sleep(unsigned int ms);
void task_exit(void);
int task_kill(unsigned int task_id);  // Kill task by ID. Returns 0=success, -1=not found

// IRQ-based scheduling (called from irq_handler_c with scheduler_lock held)
unsigned long schedule_irq(unsigned long current_sp);

// Task info
task_t *get_current_task(void);  // Task running on the calling core
task_t *get_task_pool(void);

#endif // TASK_H
