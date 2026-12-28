// programs.S - Puts the user programs in the kernel image
//
// To add one: write user/NAME.c, add NAME to USER_PROGRAMS in the Makefile and
// a PROGRAM line here.

// Adds a program_t (see program.h) to the table. The image itself goes in a
// second part of the section, after the table.
.macro PROGRAM name
    .quad   name_\name, image_\name, image_end_\name
    .pushsection .rodata, 1
name_\name:
    .asciz  "\name"
    .balign 8
image_\name:
    .incbin "build/user/\name\().bin"
image_end_\name:
    .popsection
.endm

.section .rodata
.balign 8
.global programs
programs:
    PROGRAM hello
    PROGRAM private
    PROGRAM fault
    PROGRAM snoop
    PROGRAM spin
    .quad   0, 0, 0
