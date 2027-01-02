// pipe.c - Pipes between programs (see pipe.h)
//
// Like in sync.c, scheduler_lock protects everything here. But a message queue
// hands over one message to one task, and here any number of bytes can move. So all
// waiting tasks are woken when something changes, and look again. That also means
// that no wake-up is lost if one of them is killed.

#include "pipe.h"
#include "task.h"
#include "smp.h"
#include "memory.h"

#define PIPE_SIZE 3900      // So that a pipe and kmalloc's header fit in one page

struct pipe {
    unsigned int first;     // Where the oldest byte is
    unsigned int count;
    int read_open;          // Does anyone have this end open?
    int write_open;
    task_queue_t readers;   // Waiting because it is empty
    task_queue_t writers;   // Waiting because it is full
    unsigned char data[PIPE_SIZE];
};

_Static_assert(PIPE_PIECE <= PIPE_SIZE, "a piece has to fit");

static void wake_all(task_queue_t *queue) {
    task_t *task;
    while ((task = sched_dequeue(queue)))
        sched_wake(task);
    event_signal_locked(&io_event);
}

pipe_t *pipe_create(void) {
    pipe_t *pipe = kmalloc(sizeof(*pipe));
    if (!pipe) return 0;
    pipe->first = 0;
    pipe->count = 0;
    pipe->read_open = 1;
    pipe->write_open = 1;
    pipe->readers.head = 0;
    pipe->writers.head = 0;
    return pipe;
}

long pipe_read(pipe_t *pipe, void *data, unsigned long size) {
    unsigned char *bytes = data;
    while (1) {
        unsigned long flags = sched_lock("pipe_read");
        if (pipe->count > 0 || !pipe->write_open) {
            if (size > pipe->count) size = pipe->count;
            for (unsigned long i = 0; i < size; i++)
                bytes[i] = pipe->data[(pipe->first + i) % PIPE_SIZE];
            pipe->first = (pipe->first + size) % PIPE_SIZE;
            pipe->count -= size;
            wake_all(&pipe->writers);
            spin_unlock_irqrestore(&scheduler_lock, flags);
            return size;
        }
        sched_block(&pipe->readers, "pipe");
        irq_restore(flags);
    }
}

int pipe_write(pipe_t *pipe, const void *data, unsigned long size) {
    const unsigned char *bytes = data;
    while (1) {
        unsigned long flags = sched_lock("pipe_write");
        if (!pipe->read_open) {
            spin_unlock_irqrestore(&scheduler_lock, flags);
            return ERR_PIPE;
        }
        if (size <= PIPE_SIZE - pipe->count) {
            for (unsigned long i = 0; i < size; i++)
                pipe->data[(pipe->first + pipe->count + i) % PIPE_SIZE] = bytes[i];
            pipe->count += size;
            wake_all(&pipe->readers);
            spin_unlock_irqrestore(&scheduler_lock, flags);
            return 0;
        }
        sched_block(&pipe->writers, "pipe");
        irq_restore(flags);
    }
}

int pipe_ready(pipe_t *pipe, int writing_end) {
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);
    int ready;
    if (writing_end)
        ready = !pipe->read_open ? READY_WRITE | READY_ERROR :
                PIPE_SIZE - pipe->count >= PIPE_PIECE ? READY_WRITE : 0;
    else
        ready = pipe->count > 0 || !pipe->write_open ? READY_READ : 0;
    spin_unlock_irqrestore(&scheduler_lock, flags);
    return ready;
}

void pipe_close(pipe_t *pipe, int writing_end) {
    unsigned long flags = spin_lock_irqsave(&scheduler_lock);
    if (writing_end) pipe->write_open = 0;
    else             pipe->read_open = 0;
    // Those at the other end wait for something that won't come any more
    wake_all(writing_end ? &pipe->readers : &pipe->writers);
    int unused = !pipe->read_open && !pipe->write_open;
    spin_unlock_irqrestore(&scheduler_lock, flags);
    if (unused) kfree(pipe);
}
