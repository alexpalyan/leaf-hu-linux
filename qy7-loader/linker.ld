/* Linker script for Clarion QY7 bare-metal bootloader (qy7-boot) */
OUTPUT_ARCH(sh)
ENTRY(_trampoline_start)

SECTIONS
{
    . = 0x88000000;

    .trampoline : {
        KEEP(*(.trampoline))
        . = 0x200;
    }

    .text : {
        *(.text*)
    }

    .rodata : {
        *(.rodata*)
    }

    .data : {
        *(.data*)
    }

    .noinit ALIGN(4) (NOLOAD) : {
        *(.noinit*)
    }

    .bss ALIGN(4) : {
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        __bss_end = .;
    }

    /DISCARD/ : {
        *(.comment)
        *(.note*)
    }
}
