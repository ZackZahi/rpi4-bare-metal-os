// time.c - Shows how long the system has been on

#include "user.h"

int main(void) {
    system_info_t info;
    if (system_info(&info) != 0) return 1;
    unsigned long seconds = info.uptime / 1000000;
    printf("Uptime: %lu seconds (%lu h %lu min)\n",
           seconds, seconds / 3600, seconds / 60 % 60);
    return 0;
}
