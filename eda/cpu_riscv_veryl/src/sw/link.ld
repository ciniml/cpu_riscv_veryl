OUTPUT_ARCH( "riscv" )
ENTRY(_boot_start)

/* New BSRAM layout:
 *   0x0000-0x000F : .isr_vector (jump table — only the 1st slot is the
 *                   reset vector; the others are placeholders that also
 *                   jump to _boot_start). After a UART load this region
 *                   is overwritten by the user image's reset stub.
 *   0x0010-0x0FFF : zero-padded by `objcopy --pad-to 0x2000 --gap-fill 0`.
 *                   This is the destination region the bootrom writes
 *                   user-program bytes into.
 *   0x1000-0x1FFF : bootrom .text/.rodata/.data/.bss + bootrom-time stack.
 *                   The link will fail loudly if the bootrom no longer
 *                   fits in 4 KiB (with ~256 B headroom for stack).
 */
MEMORY
{
    vec  (rx)  : ORIGIN = 0x00000000, LENGTH = 0x00000010
    boot (rwx) : ORIGIN = 0x00001000, LENGTH = 0x00001000
}

SECTIONS
{
    .isr_vector 0x00000000 : {
        . = ALIGN(4);
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } > vec

    .text : {
        . = ALIGN(4);
        *(.text)
        *(.text.*)
        . = ALIGN(4);
    } > boot

    .rodata : {
        . = ALIGN(4);
        *(.rodata)
        *(.rodata.*)
        . = ALIGN(4);
    } > boot

    .data : {
        PROVIDE(_data_start = .);
        . = ALIGN(4);
        *(.sdata .sdata.* .data .data.*)
        . = ALIGN(4);
        PROVIDE(_data_end = .);
    } > boot

    .bss : {
        PROVIDE(_bss_start = .);
        *(.sbss .sbss.* .bss .bss.*)
        . = ALIGN(4);
        PROVIDE(_bss_end = .);
    } > boot

    PROVIDE(stack_bottom = .);
    PROVIDE(_end = .);
    PROVIDE(end = .);
    PROVIDE(ramend = ORIGIN(boot) + LENGTH(boot));   /* 0x2000 — top of BSRAM */
}
