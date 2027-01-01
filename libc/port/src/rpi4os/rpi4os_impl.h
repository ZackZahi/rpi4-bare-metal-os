// rpi4os_impl.h - What the files in this folder share

#include "../../include/rpi4os.h"

// Turn an error of the kernel into the negative errno number that musl expects. Anything from
// 0 up stays as it is.
hidden long __rpi4os_result(long result);

// Start a program. fds: what it gets as 0, 1 and 2. Returns its ID, or a negative errno number.
hidden long __rpi4os_spawn(const char *path, char *const argv[], char *const envp[], const int fds[3]);

// From wait4(): how a program ended, as the W... macros of <sys/wait.h> want it
hidden int __rpi4os_status(const process_end_t *end);

// How big the stack is that the linker asked for
hidden unsigned long __rpi4os_stack_size(void);

// Instead of mmap() and munmap(), for malloc() only
hidden void *__rpi4os_malloc_map(void *address, unsigned long size, int protection, int flags, int fd, long offset);
hidden int __rpi4os_malloc_unmap(void *address, unsigned long size);
