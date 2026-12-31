// cpus.c - Shows what each core is doing

#include "user.h"

#define MAX_LISTED 32

int main(void) {
    system_info_t info;
    task_info_t tasks[MAX_LISTED];
    int count = list_tasks(tasks, MAX_LISTED);
    if (count < 0 || system_info(&info) != 0) return 1;

    printf("CORE  STATUS   TICKS     SWITCHES  TASK\n");
    for (int i = 0; i < SYSTEM_CORES; i++) {
        const char *name = "idle";
        for (int t = 0; t < count && t < MAX_LISTED; t++)
            if (tasks[t].core == i) name = tasks[t].name;
        printf("%-6d%-9s%-10lu%-10lu%s\n", i, info.core[i].online ? "online" : "offline",
               info.core[i].ticks, info.core[i].switches, name);
    }
    return 0;
}
