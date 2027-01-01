// sync.c - Mutexes and message queues
//
// Everything here is protected by scheduler_lock. Whoever ends a wait hands
// over the mutex or the message directly, before waking the waiting task. So
// a woken task never has to try again, and nobody can jump the line.

#include "sync.h"
#include "smp.h"
#include "uart.h"
#include "vm.h"

// ---- Mutex ----

static void mutex_bug(const char *what) {
    uart_lock();
    uart_puts("[mutex] BUG: task '");
    uart_puts(get_current_task()->name);
    uart_puts(what);
    uart_unlock();
}

static void give_mutex(mutex_t *m, task_t *task) {
    m->owner = task;
    task->mutexes_held++;
}

void mutex_init(mutex_t *m) {
    m->owner = 0;
    m->waiters.head = 0;
}

void mutex_lock(mutex_t *m) {
    if (m->owner == get_current_task())
        mutex_bug("' locked the same mutex twice and is now stuck\n");

    unsigned long flags = sched_lock("mutex_lock");
    if (!m->owner) {
        give_mutex(m, get_current_task());
        spin_unlock(&scheduler_lock);
    } else {
        // When this returns, mutex_unlock() has made us the owner
        sched_block(&m->waiters, "mutex");
    }
    irq_restore(flags);
}

int mutex_trylock(mutex_t *m) {
    unsigned long flags = sched_lock("mutex_trylock");
    int ok = !m->owner;
    if (ok)
        give_mutex(m, get_current_task());
    spin_unlock_irqrestore(&scheduler_lock, flags);
    return ok;
}

void mutex_unlock(mutex_t *m) {
    task_t *self = get_current_task();
    if (m->owner != self) {
        mutex_bug("' unlocked a mutex it had not locked\n");
        return;
    }

    unsigned long flags = sched_lock("mutex_unlock");
    self->mutexes_held--;
    m->owner = 0;

    task_t *next = sched_dequeue(&m->waiters);
    if (next) {
        give_mutex(m, next);
        sched_wake(next);
    }

    // task_kill() was waiting for us to let go
    if (self->kill_pending && self->mutexes_held == 0)
        sched_die();

    spin_unlock_irqrestore(&scheduler_lock, flags);
}

// ---- Message queue ----

// Copy a message between a queue slot and a task's buffer. The task may be a
// process other than the current one, with the buffer in its private memory.
static void copy_from_task(msgq_t *q, void *slot, task_t *task, const void *msg) {
    vm_copy(0, slot, task->space, msg, q->msg_size);
}

static void copy_to_task(msgq_t *q, task_t *task, void *msg, const void *slot) {
    vm_copy(task->space, msg, 0, slot, q->msg_size);
}

// Address of the n-th oldest slot
static void *slot(msgq_t *q, unsigned int n) {
    return q->buffer + ((q->first + n) % q->capacity) * q->msg_size;
}

void msgq_init(msgq_t *q, void *buffer, unsigned int msg_size, unsigned int capacity) {
    q->buffer = buffer;
    q->msg_size = msg_size;
    q->capacity = capacity;
    q->first = 0;
    q->count = 0;
    q->senders.head = 0;
    q->receivers.head = 0;
}

// Send without waiting. Returns 0 if the queue is full.
int msgq_send_locked(msgq_t *q, const void *msg) {
    // If someone is waiting, the queue is empty: give it to them directly
    task_t *receiver = sched_dequeue(&q->receivers);
    if (receiver) {
        vm_copy(receiver->space, receiver->msg,
                get_current_task()->space, msg, q->msg_size);
        sched_wake(receiver);
        return 1;
    }
    if (q->count == q->capacity)
        return 0;
    copy_from_task(q, slot(q, q->count), get_current_task(), msg);
    q->count++;
    return 1;
}

// Receive without waiting. Returns 0 if the queue is empty.
static int receive_locked(msgq_t *q, void *msg) {
    if (q->count == 0)
        return 0;
    copy_to_task(q, get_current_task(), msg, slot(q, 0));
    q->first = (q->first + 1) % q->capacity;
    q->count--;

    // That made room for the message of the first waiting sender
    task_t *sender = sched_dequeue(&q->senders);
    if (sender) {
        copy_from_task(q, slot(q, q->count), sender, sender->msg);
        q->count++;
        sched_wake(sender);
    }
    return 1;
}

void msgq_send(msgq_t *q, const void *msg) {
    vm_touch(msg, q->msg_size);
    unsigned long flags = sched_lock("msgq_send");
    if (msgq_send_locked(q, msg)) {
        spin_unlock(&scheduler_lock);
    } else {
        // When this returns, a receiver has taken our message
        get_current_task()->msg = (void *)msg;
        sched_block(&q->senders, "queue full");
    }
    irq_restore(flags);
}

void msgq_receive(msgq_t *q, void *msg) {
    vm_touch(msg, q->msg_size);
    unsigned long flags = sched_lock("msgq_receive");
    if (receive_locked(q, msg)) {
        spin_unlock(&scheduler_lock);
    } else {
        // When this returns, a sender has filled in msg
        get_current_task()->msg = msg;
        sched_block(&q->receivers, "message");
    }
    irq_restore(flags);
}

int msgq_try_send(msgq_t *q, const void *msg) {
    vm_touch(msg, q->msg_size);
    unsigned long flags = sched_lock("msgq_try_send");
    int ok = msgq_send_locked(q, msg);
    spin_unlock_irqrestore(&scheduler_lock, flags);
    return ok;
}

int msgq_try_receive(msgq_t *q, void *msg) {
    vm_touch(msg, q->msg_size);
    unsigned long flags = sched_lock("msgq_try_receive");
    int ok = receive_locked(q, msg);
    spin_unlock_irqrestore(&scheduler_lock, flags);
    return ok;
}

// sched_lock() is for tasks: it complains if IRQs are off, and may switch to
// another task. An interrupt handler takes the lock directly. The task this
// wakes runs once the handler is done, or right away on an idle core.
int msgq_send_from_irq(msgq_t *q, const void *msg) {
    spin_lock(&scheduler_lock);
    int ok = msgq_send_locked(q, msg);
    spin_unlock(&scheduler_lock);
    return ok;
}

int msgq_is_full(msgq_t *q) {
    spin_lock(&scheduler_lock);
    int full = (q->count == q->capacity);
    spin_unlock(&scheduler_lock);
    return full;
}

void msgq_clear(msgq_t *q) {
    spin_lock(&scheduler_lock);
    q->count = 0;
    spin_unlock(&scheduler_lock);
}
