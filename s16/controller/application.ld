ENTRY(Reset_Handler)

MEMORY {
    /* Bounds taken from the decoded stock image, not assumed chip capacity. */
    APP (rx)  : ORIGIN = 0x08002000, LENGTH = 0x4000
    RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x4000
}

__stack_top = ORIGIN(RAM) + LENGTH(RAM);
__stack_limit = __stack_top - 0x400;

/* Do not let the linker map ELF headers below the application base. */
PHDRS {
    flash PT_LOAD FLAGS(5);
    init  PT_LOAD FLAGS(6);
    zero  PT_LOAD FLAGS(6);
}

SECTIONS {
    .vectors ORIGIN(APP) : {
        KEEP(*(.vectors))
    } > APP :flash

    .text : {
        *(.text .text.*)
        *(.rodata .rodata.*)
    } > APP :flash

    .ARM.exidx : { *(.ARM.exidx*) } > APP :flash

    .data : ALIGN(4) {
        __data_start = .;
        *(.data .data.*)
        . = ALIGN(4);
        __data_end = .;
    } > RAM AT > APP :init
    __data_load = LOADADDR(.data);

    .bss (NOLOAD) : ALIGN(4) {
        __bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM :zero

    ASSERT(SIZEOF(.vectors) == 0xe0, "unexpected application vector extent")
    ASSERT(__bss_end <= __stack_limit, "static RAM overlaps reserved stack")
}
