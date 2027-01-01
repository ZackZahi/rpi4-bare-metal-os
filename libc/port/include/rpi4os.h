/* rpi4os.h - For C programs: the system calls of this OS that the C library has nothing for,
 * such as SYS_DRAW. What they do, and the structs and numbers, is in rpi4os_calls.h. */

#ifndef RPI4OS_H
#define RPI4OS_H

#define USER_PROGRAM
#include <rpi4os_calls.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns what the kernel returns: below 0, it is one of the ERR_... numbers */
static inline long rpi4os_call(long number, long a, long b, long c, long d)
{
	register long x8 __asm__("x8") = number;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	__asm__ __volatile__("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory", "cc");
	return x0;
}

#ifdef __cplusplus
}
#endif

#endif
