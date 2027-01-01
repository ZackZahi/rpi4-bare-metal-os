/* First code of every program. The kernel gives argc in x0 and argv in x1, but this library
 * expects what Linux has on the stack, with the environment too. src/rpi4os/start.c puts it
 * there. It needs 8 bytes for each argument and each string in the environment, and less than 512
 * for the rest. */
__asm__(
".text \n"
".global " START "\n"
".type " START ",%function\n"
START ":\n"
"	mov x29, #0\n"
"	mov x30, #0\n"
"	mov x19, x0\n"
"	mov x20, x1\n"
"	bl __rpi4os_environment\n"
"	mov x2, x20\n"
"	mov x1, x19\n"
"	add x3, x0, x19\n"
"	lsl x3, x3, #3\n"
"	add x3, x3, #(512 + 15)\n"
"	and x3, x3, #-16\n"
"	sub sp, sp, x3\n"
"	mov x0, sp\n"
"	bl __rpi4os_start\n"
"	mov x0, sp\n"
"	b " START "_c\n"
);
