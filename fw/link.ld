/*
 * Link an application into the S32/DL32 app area.
 *
 * FLASH: everything behind the 8 KB bootloader, FLASH_SIZE from the Makefile.
 *        The S32 bootloader accepts update blocks 4..0x7F = 0x08002000..
 *        0x0803FFFF (248 KB on the 256 KB GD32F303), confirmed from its dump
 *        (dispatcher at 0x080014bc); the S16 has 128 KB of flash.
 * RAM:   RAM_SIZE from the Makefile (S32 / DL32: 48 KB, density register;
 *        S16: 20 KB, STM32F103RB). .data and .bss from the bottom, the
 *        stack from the top down to _ebss (startup.c paints it, `mem` on
 *        the console shows how deep it went).
 */
ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x08002000, LENGTH = FLASH_SIZE
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = RAM_SIZE
}

_estack = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS
{
    .isr_vector : { KEEP(*(.isr_vector)) } > FLASH

    .text : {
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
        _etext = .;
    } > FLASH

    _sidata = LOADADDR(.data);
    .data : {
        . = ALIGN(4);
        _sdata = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > RAM AT > FLASH

    _app_end = LOADADDR(.data) + SIZEOF(.data);   /* end of the flash image */

    .bss : {
        . = ALIGN(4);
        _sbss = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > RAM

    /DISCARD/ : { *(.ARM.exidx*) }
}
