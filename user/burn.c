// burn.c - Runs 3 copies of itself that only calculate, to show that they run at
// the same time, each on its own core

#include "user.h"

static void calculate(void) {
    system_info_t before, after;
    system_info(&before);
    for (volatile unsigned long i = 0; i < 300000000UL; i++) { }
    system_info(&after);
    printf("[burn %d] finished after %lu ms\n", getpid(), (after.uptime - before.uptime) / 1000);
}

int main(int argc, char *argv[]) {
    if (argc > 1) {
        calculate();
        return 0;
    }
    char *copy[] = { argv[0], "copy", 0 };
    for (int i = 0; i < 3; i++) {
        if (spawn_named(copy, 0) < 0) {
            print_error("burn: can't start a copy\n");
            return 1;
        }
    }
    printf("Started 3 tasks in the background (see cpus and top)\n");
    return 0;       // They go on without us
}
