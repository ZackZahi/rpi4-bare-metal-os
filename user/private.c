// private.c - Run two at once: both use the same address, and don't clash

#include "user.h"

static volatile int value;

int main(void) {
    int pid = getpid();
    value = pid * 111;
    sleep_ms(500);          // Both have written by now
    printf("[private %d] wrote %d at %p, reads back %d\n",
           pid, pid * 111, (void *)&value, value);
    return value == pid * 111 ? 0 : 1;
}
