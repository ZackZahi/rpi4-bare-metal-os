/* user.ld - Linker script for user programs
 *
 * Every program is linked at PROCESS_BASE (vm.h). They can all use the same
 * address because each process has its own page tables.
 */

ENTRY(_start)

SECTIONS
{
    . = 0x8000000000;

    /* Read-only and executable. Starts with a program_header_t (program.h). */
    .text :
    {
        QUAD(_start)
        QUAD(__code_end)
        QUAD(__data_end)
        *(.text .text.*)
        *(.rodata .rodata.*)
    }

    /* Variables start on a new page, because they need other permissions */
    . = ALIGN(4096);
    __code_end = .;
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
    __data_end = .;

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
