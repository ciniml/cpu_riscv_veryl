/* Linker script for user programs loaded by the bootrom over UART.
 *
 * The bootrom writes the image starting at 0x0000 (lower 4 KiB) and then
 * jumps to 0x0000 — so the file's first byte must be the reset stub
 * (`.text.init`). The upper half (0x1000-0x1FFF) is reserved for the
 * user's .bss + runtime stack; that region holds stale bootrom code at
 * UART-load time but is unused once the user takes over.
 *
 *   user (rwx) 0x0000..0x0FFF : .text + .rodata + .data
 *                                  ↑ binary image (loaded by UART)
 *   high (rwx) 0x1000..0x1FFF : .bss + stack
 *                                  ↑ runtime-only; not in the binary file
 *
 * The user start stub clears _bss_start.._bss_end before calling main.
 */
OUTPUT_ARCH( "riscv" )
ENTRY(start)

MEMORY
{
    user (rwx) : ORIGIN = 0x00000000, LENGTH = 0x00001000
    high (rwx) : ORIGIN = 0x00001000, LENGTH = 0x00001000
}

SECTIONS
{
    .text : {
        . = ALIGN(4);
        KEEP(*(.text.init))   /* entry stub — must be first */
        *(.text)
        *(.text.*)
        . = ALIGN(4);
    } > user

    .rodata : {
        . = ALIGN(4);
        *(.rodata)
        *(.rodata.*)
        . = ALIGN(4);
    } > user

    .data : {
        . = ALIGN(4);
        *(.sdata .sdata.* .data .data.*)
        . = ALIGN(4);
    } > user

    .bss : {
        PROVIDE(_bss_start = .);
        *(.sbss .sbss.* .bss .bss.*)
        . = ALIGN(4);
        PROVIDE(_bss_end = .);
    } > high

    PROVIDE(ramend = ORIGIN(high) + LENGTH(high));   /* 0x2000 */
}
