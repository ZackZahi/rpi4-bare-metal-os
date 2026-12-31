// mem.c - Shows how much memory is in use

#include "user.h"

int main(void) {
    system_info_t info;
    if (system_info(&info) != 0) return 1;
    printf("Total: %lu pages (%lu MB)  Used: %lu  Free: %lu\n",
           info.pages, info.pages * info.page_size / (1024 * 1024),
           info.pages - info.pages_free, info.pages_free);
    return 0;
}
