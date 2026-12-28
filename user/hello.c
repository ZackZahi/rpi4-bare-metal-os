// hello.c - Counts down, and shows that it runs in user mode

#include "user.h"

static int count = 3;       // Starts with a value, so it is in the image
static int greetings;       // Starts at zero, so it isn't

int main(void) {
    printf("[hello %d] running in user mode, with my stack at %p\n",
           getpid(), __builtin_frame_address(0));
    while (count > 0) {
        printf("[hello %d] %d...\n", getpid(), count);
        count--;
        greetings++;
        sleep_ms(300);
        yield();
    }
    return greetings == 3 ? 0 : 1;
}
