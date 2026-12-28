// snoop.c - Tries to read the kernel's memory, in two ways

#include "user.h"

int main(void) {
    const char *kernel = (const char *)0x80000;     // Where the kernel is loaded

    // The kernel can read this address, so it has to notice that we may not
    long result = write(1, kernel, 16);
    printf("[snoop %d] asked the kernel to print its own memory: %s\n",
           getpid(), result < 0 ? "refused" : "BUG, it did");

    printf("[snoop %d] now reading it directly...\n", getpid());
    char c = *(const volatile char *)kernel;
    printf("[snoop %d] BUG: read %d\n", getpid(), c);
    return 1;
}
