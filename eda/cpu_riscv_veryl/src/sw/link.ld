OUTPUT_ARCH( "riscv" )
ENTRY(start)

/* Lower half of the BSRAM is reserved for the bootrom (code + .data + stack);
 * the upper half (0x1000..0x1FFF) is reserved for a user program loaded over
 * UART by the bootloader. The link will fail loudly if the bootrom no longer
 * fits in 4 KiB. */
MEMORY
{
    mem(rx) : ORIGIN = 0x00000000, LENGTH = 4096
}

SECTIONS
{
    .isr_vector : {
        . = ALIGN(4);
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } > mem

    .text : {
        . = ALIGN(4);
        *(.text)
        . = ALIGN(4);
    } > mem

    .rodata : {
        . = ALIGN(4);
        *(.rodata)
        . = ALIGN(4);
    } > mem

    .data : {
        PROVIDE(_data_start = .);
        . = ALIGN(4);
        *(.sdata .sdata.* .data .data.*)
        . = ALIGN(4);
        PROVIDE(_data_end = .);
    } > mem

    .bss : {
        PROVIDE(_bss_start = .);
        *(.sbss .sbss.* .bss .bss.*)
        . = ALIGN(4);
        PROVIDE(_bss_end = .);
    } > mem

    PROVIDE(stack_bottom = .);
    PROVIDE(_end = .);
    PROVIDE(end = .);
    PROVIDE(ramend = ORIGIN(mem) + LENGTH(mem));
}
