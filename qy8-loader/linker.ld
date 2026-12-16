OUTPUT_FORMAT("elf32-littlearm", "elf32-bigarm", "elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(_start)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x08001000, LENGTH = 64K
}

SECTIONS
{
    . = 0x08001000;

    .text : {
        *(.text.startup)
        *(.text*)
        *(.rodata*)
    } > RAM

    .data : {
        *(.data*)
    } > RAM

    .bss : {
        *(.bss*)
        *(COMMON)
    } > RAM

    /DISCARD/ : {
        *(.comment)
        *(.ARM.attributes)
        *(.note*)
    }
}
