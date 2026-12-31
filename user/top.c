// top.c - Shows all tasks, again and again, until you press a key

#include "user.h"

int main(void) {
    if (try_key() < 0) {
        print_error("top: needs the keyboard, so it can't run in the background\n");
        return 1;
    }

    printf("\033[2J\033[HAll tasks (press any key to stop)\n");
    while (1) {
        printf("\033[3;1H\033[J");      // Go to line 3, and clear from there
        int count = print_tasks();
        system_info_t info;
        if (count < 0 || system_info(&info) != 0) return 1;
        printf("\nUptime: %lus  Tasks: %d/%lu  Free memory: %lu pages\n",
               info.uptime / 1000000, count, info.max_tasks, info.pages_free);

        for (int i = 0; i < 10; i++) {
            if (try_key() != KEY_NONE) {
                // An arrow is 3 keys. Don't leave the rest for the shell.
                while (try_key() < KEY_NONE) { }
                printf("\033[2J\033[H");
                return 0;
            }
            sleep_ms(50);
        }
    }
}
