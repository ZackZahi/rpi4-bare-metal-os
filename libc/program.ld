/* program.ld - Linker script for programs with the C library (see tools/rpi4os-cc)
 *
 * Like user/user.ld, with what musl needs on top of that:
 *   - The file's own header is in memory too. musl finds the thread-local variables with it.
 *   - Thread-local variables. Every program has one thread, which needs its copy of them.
 *   - Lists of functions to run before and after main()
 *
 * The linker makes the list of segments itself. Only then does it put the size of the stack in
 * there, from `-z stack-size=`.
 */

ENTRY(_start)

SECTIONS
{
    PROVIDE_HIDDEN(__ehdr_start = 0x8000000000);
    . = 0x8000000000 + SIZEOF_HEADERS;

    .rodata : { *(.rodata .rodata.* .gnu.linkonce.r.*) }
    .eh_frame_hdr : { *(.eh_frame_hdr) }
    .eh_frame : { KEEP(*(.eh_frame)) }

    /* Permissions are per page, so each segment starts on a new one */
    . = ALIGN(4096);
    .init : { KEEP(*(.init)) }
    .text : { *(.text .text.* .gnu.linkonce.t.*) }
    .fini : { KEEP(*(.fini)) }
    PROVIDE(etext = .);

    . = ALIGN(4096);
    .tdata : { *(.tdata .tdata.*) }
    .tbss : { *(.tbss .tbss.* .tcommon) }
    .preinit_array : {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    }
    .init_array : {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    }
    .fini_array : {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    }
    .data.rel.ro : { *(.data.rel.ro .data.rel.ro.*) }
    .got : { *(.got) *(.got.plt) }
    .data : { *(.data .data.* .gnu.linkonce.d.*) }
    PROVIDE(edata = .);
    .bss : { *(.bss .bss.* .gnu.linkonce.b.*) *(COMMON) }
    PROVIDE(end = .);
    PROVIDE(_end = .);

    /DISCARD/ : { *(.comment) *(.note*) *(.interp) }
}
