/* Linker script for user programs loaded by the bootrom over UART.
 * The image is written to 0x1000 (upper half of the 8 KiB BSRAM); the
 * lower half (0x0..0xFFF) is occupied by the bootrom itself.
 *
 * The image must start with the entry stub (`.text.init`) — the bootrom
 * calls into 0x1000 directly, so whatever is at file offset 0 / VMA
 * 0x1000 is treated as the entry point.
 */
OUTPUT_ARCH( "riscv" )
ENTRY(start)

MEMORY
{
    mem(rx) : ORIGIN = 0x00001000, LENGTH = 4096
}

SECTIONS
{
    .text : {
        . = ALIGN(4);
        KEEP(*(.text.init))   /* entry stub — must be first */
        *(.text)
        *(.text.*)
        . = ALIGN(4);
    } > mem

    .rodata : {
        . = ALIGN(4);
        *(.rodata)
        *(.rodata.*)
        . = ALIGN(4);
    } > mem

    .data : {
        . = ALIGN(4);
        *(.sdata .sdata.* .data .data.*)
        . = ALIGN(4);
    } > mem

    .bss : {
        PROVIDE(_bss_start = .);
        *(.sbss .sbss.* .bss .bss.*)
        . = ALIGN(4);
        PROVIDE(_bss_end = .);
    } > mem
}
