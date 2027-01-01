// mailbox.c - Questions to the Pi's firmware (see mailbox.h)
//
// We give the "mailbox" the address of a message, and the firmware writes the answer
// in there. This works before the MMU is on, too.

#include "mailbox.h"
#include "mmu.h"
#include "timer.h"

#define MAILBOX_BASE    0xFE00B880UL
#define READ            ((volatile unsigned int *)(MAILBOX_BASE + 0x00))
#define STATUS          ((volatile unsigned int *)(MAILBOX_BASE + 0x18))
#define WRITE           ((volatile unsigned int *)(MAILBOX_BASE + 0x20))

#define STATUS_FULL     (1u << 31)
#define STATUS_EMPTY    (1u << 30)
#define CHANNEL         8u
#define ANSWERED        0x80000000u

#define MAX_VALUES      8
#define MESSAGE_SIZE    48      // A multiple of 16 numbers: whole cache lines

int mailbox_send(unsigned int *tags, int count) {
    // The firmware doesn't see our cache, so nothing else may be in the same line
    static volatile unsigned int message[MESSAGE_SIZE] __attribute__((aligned(64)));
    if (count < 1 || count > MESSAGE_SIZE - 3) return -1;

    message[0] = sizeof(message);
    message[1] = 0;             // This is a request
    for (int i = 0; i < count; i++) message[2 + i] = tags[i];
    message[2 + count] = 0;     // End of the list
    cache_clean_range(message, sizeof(message));

    // It uses other addresses for the same memory: these are the ones without a cache
    unsigned int address = (unsigned int)(unsigned long)message | 0xC0000000u | CHANNEL;
    unsigned long start = timer_get_us();
    while (*STATUS & STATUS_FULL)
        if (timer_get_us() - start > 100000) return -1;
    *WRITE = address;
    while (timer_get_us() - start < 200000) {
        if ((*STATUS & STATUS_EMPTY) || *READ != address) continue;
        cache_clean_range(message, sizeof(message));    // Forget our old copy
        if (message[1] != ANSWERED) return -1;
        for (int i = 0; i < count; i++) tags[i] = message[2 + i];
        return 0;
    }
    return -1;
}

int mailbox_ask(unsigned int question, unsigned int *values, int count) {
    if (count < 1 || count > MAX_VALUES) return -1;
    unsigned int tag[3 + MAX_VALUES];
    tag[0] = question;
    tag[1] = count * 4;         // Room for the answer, in bytes
    tag[2] = 0;
    for (int i = 0; i < count; i++) tag[3 + i] = values[i];
    if (mailbox_send(tag, 3 + count) != 0 || !(tag[2] & ANSWERED)) return -1;
    for (int i = 0; i < count; i++) values[i] = tag[3 + i];
    return 0;
}
