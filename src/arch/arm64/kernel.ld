ENTRY(_start)
SECTIONS
{
    /* Leave 2 MiB at the base of QEMU virt RAM for the bare-metal DTB
     * (QEMU 10.x generates a 1 MiB padded blob at 0x40000000). */
    . = 0x40200000;

    .text : {
        *(.text.boot)
        *(.text.vectors)
        *(.text*)
    }

    .rodata : { *(.rodata*) }

    .data : { *(.data*) }

    .bss (NOLOAD) : {
        . = ALIGN(16);
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
        . += 0x20000;
        stack_top = .;
    }

    /DISCARD/ : { *(.comment) *(.note*) }
}
