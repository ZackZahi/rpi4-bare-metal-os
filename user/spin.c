// spin.c - Never stops and never calls the kernel. The timer interrupt still
// takes the core away from it, and `kill` still works.

#include "user.h"

int main(void) {
    printf("[spin %d] looping forever, stop me with Ctrl+C (or 'kill %d' if you used &)\n",
           getpid(), getpid());
    while (1)
        asm volatile("");
}
