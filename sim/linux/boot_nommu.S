// Reset stub for the nommu simulation: a0 = hartid 0, a1 = DTB address,
// jump to the kernel Image at the start of RAM. Placed at the Core's
// START_ADDR (end of RAM) by the harness.
    .text
    .globl _start
_start:
    li      a0, 0
    li      a1, 0x83f80000
    li      t0, 0x80000000
    jr      t0
