// fault.c - Writes to an address where it has no memory

#include "user.h"

int main(void) {
    volatile int *nothing_here = (volatile int *)0x8000400000;
    *nothing_here = 1;
    printf("[fault] BUG: the write went through\n");
    return 1;
}
