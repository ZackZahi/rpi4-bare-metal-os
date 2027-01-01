// sync.h - Mutexes and message queues
//
// These put a waiting task to sleep, so its core can run something else.
// Use a spinlock (smp.h) instead only for a few instructions, or in interrupt
// handlers, which can't sleep (they can use the three msgq functions marked
// below). Never use these while holding a spinlock,
// including uart_lock().
//
// A mutex, a message queue and the queue's buffer must be in kernel memory, not
// in a process's private memory: other tasks use them too. The messages you
// send or receive can be in private memory.

#ifndef SYNC_H
#define SYNC_H

#include "task.h"

// ---- Mutex ----
// Only one task at a time can have it locked. Waiting tasks get it in the
// order they asked. Only the task that locked it can unlock it, and it can't
// lock it twice.

typedef struct {
    task_t *owner;          // Task that has it locked, or 0
    task_queue_t waiters;
} mutex_t;

#define MUTEX_INIT { 0, { 0 } }

void mutex_init(mutex_t *m);
void mutex_lock(mutex_t *m);
int mutex_trylock(mutex_t *m);      // Returns 1 if locked, 0 if it was taken
void mutex_unlock(mutex_t *m);

// ---- Message queue ----
// Holds up to `capacity` messages of `msg_size` bytes, first in first out.
// Messages are copied with IRQs off, so keep them small: to pass a lot of
// data, send a pointer to it.

typedef struct msgq {
    unsigned char *buffer;
    unsigned int msg_size;
    unsigned int capacity;
    unsigned int first;     // Slot of the oldest message
    unsigned int count;
    task_queue_t senders;   // Waiting because the queue is full
    task_queue_t receivers; // Waiting because it is empty
} msgq_t;

// buffer: msg_size * capacity bytes that stay valid as long as the queue.
// capacity must be at least 1.
void msgq_init(msgq_t *q, void *buffer, unsigned int msg_size, unsigned int capacity);

void msgq_send(msgq_t *q, const void *msg);     // Waits while the queue is full
void msgq_receive(msgq_t *q, void *msg);        // Waits while the queue is empty
int msgq_try_send(msgq_t *q, const void *msg);  // Returns 1 if sent, 0 if full
int msgq_try_receive(msgq_t *q, void *msg);     // Returns 1 if received, 0 if empty

// For interrupt handlers. They never wait, and must be called with IRQs off.
int msgq_send_from_irq(msgq_t *q, const void *msg);  // Returns 1 if sent, 0 if full
int msgq_send_locked(msgq_t *q, const void *msg);    // The same, if the caller has scheduler_lock
int msgq_is_full(msgq_t *q);
void msgq_clear(msgq_t *q);     // Throw away all messages. No task may be sending.

#endif // SYNC_H
