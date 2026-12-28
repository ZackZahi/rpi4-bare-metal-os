// start.S - First code of every user program. The kernel has set up the stack, and
// put main()'s arguments in x0 (argc) and x1 (argv).

#include "syscall.h"

.global _start
_start:
    bl      main
    // main's return value is in x0, where exit() expects its code
    mov     x8, #SYS_EXIT
    svc     #0
