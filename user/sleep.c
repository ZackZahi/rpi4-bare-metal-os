// sleep.c - Sleeps, then shows how long that really took

#include "user.h"

int main(int argc, char *argv[]) {
    int ms = argc == 2 ? parse_number(argv[1]) : 0;
    if (ms == 0) {
        print_error("Usage: sleep MILLISECONDS\n");
        return 1;
    }
    system_info_t before, after;
    system_info(&before);
    sleep_ms(ms);
    system_info(&after);
    printf("Slept for %lu us\n", after.uptime - before.uptime);
    return 0;
}
