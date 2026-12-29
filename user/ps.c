// ps.c - Lists all tasks

#include "user.h"

#define MAX_LISTED 64

// The spaces after `used` characters, up to the next column
static const char *gap(unsigned long used, unsigned long width) {
    static const char spaces[] = "                ";
    unsigned long n = used < width ? width - used : 1;
    return spaces + sizeof(spaces) - 1 - n;
}

static unsigned long digits(unsigned int value) {
    unsigned long n = 1;
    for (; value >= 10; value /= 10) n++;
    return n;
}

int main(void) {
    static task_info_t tasks[MAX_LISTED];
    int count = list_tasks(tasks, MAX_LISTED);
    if (count < 0) return 1;
    if (count > MAX_LISTED) count = MAX_LISTED;

    printf("ID    PARENT  NAME            STATE    CORE  WAITING FOR\n");
    for (int i = 0; i < count; i++) {
        task_info_t *task = &tasks[i];
        const char *state = task->state == STATE_READY   ? "ready" :
                            task->state == STATE_RUNNING ? "running" : "waiting";
        char core[2] = { task->core < 0 ? '-' : '0' + task->core, 0 };
        // One printf for the whole line, so other output can't get in between
        printf("%u%s%u%s%s%s%s%s%s     %s\n",
               task->id, gap(digits(task->id), 6),
               task->parent, gap(digits(task->parent), 8),
               task->name, gap(str_len(task->name), 16),
               state, gap(str_len(state), 9), core, task->waiting_for);
    }
    return 0;
}
