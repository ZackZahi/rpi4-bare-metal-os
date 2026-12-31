// disk.c - Shows how much room there is on the SD card

#include "user.h"

static void show(const char *name, unsigned long bytes) {
    unsigned long kb = bytes / 1024;
    if (kb >= 10 * 1024) printf("%s%lu MB\n", name, kb / 1024);
    else                 printf("%s%lu KB\n", name, kb);
}

int main(void) {
    disk_info_t info;
    if (disk_info(&info) != 0) {
        print_error("disk: there is no SD card that I can use\n");
        return 1;
    }
    printf("SD card, in the folder /sd\n");
    show("Size: ", info.size);
    show("Used: ", info.size - info.free);
    show("Free: ", info.free);
    return 0;
}
