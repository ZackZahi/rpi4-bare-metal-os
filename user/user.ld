/* user.ld - Linker script for user programs
 *
 * Every program is linked at PROCESS_BASE (vm.h). They can all use the same
 * address because each process has its own page tables.
 */

ENTRY(_start)

/* What the kernel's ELF loader sees (elf.h): pieces of the program that need
 * different permissions. FLAGS: 4 = read, 2 = write, 1 = run. */
PHDRS
{
    code      PT_LOAD FLAGS(5);
    constants PT_LOAD FLAGS(4);
    variables PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = 0x8000000000;

    .text : { *(.text .text.*) } :code

    /* Permissions are per page, so each segment starts on a new one */
    . = ALIGN(4096);
    .rodata : { *(.rodata .rodata.*) } :constants

    . = ALIGN(4096);
    .data : { *(.data .data.*) } :variables
    .bss : { *(.bss .bss.*) *(COMMON) } :variables

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
