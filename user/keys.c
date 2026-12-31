// keys.c - Shows the code of each key right when you press it

#include "user.h"

int main(void) {
    printf("Press some keys, and q to stop.\n");
    int key;
    while ((key = read_key()) >= 0) {
        if (key > 32 && key < 127) {
            char text[2] = { key, 0 };
            printf("%d  %s\n", key, text);
        } else {
            printf("%d\n", key);      // An arrow is 3 codes: 27, 91 and a letter
        }
        if (key == 'q') return 0;
    }
    print_error("keys: can't read the keyboard in the background\n");
    return 1;
}
