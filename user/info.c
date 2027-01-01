// info.c - Describes the system

#include "user.h"

int main(void) {
    system_info_t info;
    if (system_info(&info) != 0) return 1;
    int online = 0;
    for (int i = 0; i < SYSTEM_CORES; i++)
        if (info.core[i].online) online++;

    unsigned long mb = 1024 * 1024;
    printf("Raspberry Pi 4 Bare Metal OS\n");
    printf("CPU: ARM Cortex-A72 (ARMv8-A) x %d cores\n", online);
    printf("Timer: %lu Hz\n", info.timer_hz);
    printf("Scheduler: preemptive round-robin on all cores (100ms quantum)\n");
    printf("Max tasks: %lu\n", info.max_tasks);
    printf("Memory: %lu MB free / %lu MB total\n",
           info.pages_free * info.page_size / mb, info.pages * info.page_size / mb);
    screen_info_t screen;
    if (screen_info(&screen) == 0)
        printf("Screen: %u x %u pixels, %u x %u characters\n",
               screen.width, screen.height, screen.columns, screen.rows);
    return 0;
}
