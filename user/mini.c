// mini.c - A very small shell, to show that a program can be one

#include "user.h"

#define MAX_WORDS 32

// Split a line into words, in place. Returns how many there are.
static int split(char *s, char *words[]) {
    int count = 0;
    while (count < MAX_WORDS) {
        while (*s == ' ') *s++ = '\0';
        if (*s == '\0') break;
        words[count++] = s;
        while (*s && *s != ' ') s++;
    }
    *s = '\0';          // In case there are too many
    words[count] = 0;   // spawn() needs this at the end
    return count;
}

static void run(char *words[]) {
    // Ctrl+C stops the program, but not us
    int id = spawn_named(words, SPAWN_KEYBOARD | SPAWN_SURVIVE);
    if (id < 0) {
        printf("mini: can't run %s\n", words[0]);
        return;
    }
    process_end_t end;
    wait(id, &end, 0);
    if (end.reason != END_EXIT || end.code != 0) {
        char text[END_TEXT_MAX];
        printf("mini: %s %s\n", words[0], end_text(&end, text));
    }
}

int main(void) {
    printf("Type the name of a program, cd FOLDER, or exit.\n");
    catch_ctrl_c(1);    // At our prompt, it only cancels the line

    char path[DIR_PATH_MAX], line[128];
    char *words[MAX_WORDS + 1];
    while (1) {
        printf("mini:%s> ", get_dir(path, sizeof(path)) >= 0 ? path : "?");
        if (read_line(line, sizeof(line)) < 0) {        // Ctrl+D
            printf("\n");
            return 0;
        }
        int count = split(line, words);
        if (count == 0) continue;

        // These can't be programs: they are about this process itself
        if (str_equal(words[0], "exit")) return 0;
        if (str_equal(words[0], "cd")) {
            const char *folder = count > 1 ? words[1] : "/";
            if (change_dir(folder) != 0)
                printf("mini: %s is not a folder\n", folder);
            continue;
        }
        run(words);
    }
}
