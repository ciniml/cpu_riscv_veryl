// Directed test for the CLINT (src/clint.veryl) and the `time` CSR,
// run on the full `Top` (memory at 0, CLINT at 0x0200_0000).
//
// Result is reported through the GPIO OUT register (0xA000_0000):
//   0x600D0000          pass
//   0xBAD00000 | code   failure
//
// Build:
//   ${RV}/bin/riscv64-unknown-elf-gcc -mabi=ilp32 -march=rv32i \
//       -nostdlib -nostartfiles -Wl,-Ttext=0x0 clint_test.S -o clint_test.elf
//   ${RV}/bin/riscv64-unknown-elf-objcopy -O binary clint_test.elf clint_test.bin
//   od -An -tx4 -w4 -v clint_test.bin | sed 's/^ *//' > clint_test.hex

#define CLINT       0x02000000
#define MSIP        (CLINT + 0x0000)
#define MTIMECMP_LO (CLINT + 0x4000)
#define MTIMECMP_HI (CLINT + 0x4004)
#define MTIME_LO    (CLINT + 0xBFF8)
#define MTIME_HI    (CLINT + 0xBFFC)
#define GPIO_OUT    0xA0000000

    .text
    .globl _start
_start:
    j       main
    .align 2
trap:
    csrr    t4, mcause
    li      t5, 0x80000007      // M timer interrupt
    beq     t4, t5, tmr_irq
    li      t5, 0x80000003      // M software interrupt
    beq     t4, t5, sw_irq
    li      a0, 9
    j       fail
tmr_irq:
    // Disarm: mtimecmp.hi = 0xFFFFFFFF, then check mip.MTIP dropped.
    li      t0, MTIMECMP_HI
    li      t1, -1
    sw      t1, 0(t0)
    csrr    t4, mip
    andi    t4, t4, 0x80
    bnez    t4, fail_tmr_stuck
    li      s2, 1
    mret
sw_irq:
    li      t0, MSIP
    sw      zero, 0(t0)
    csrr    t4, mip
    andi    t4, t4, 0x8
    bnez    t4, fail_sw_stuck
    li      s3, 1
    mret

main:
    la      t0, trap
    csrw    mtvec, t0
    li      s2, 0
    li      s3, 0

    // ---- 1. time CSR advances and tracks mtime ----
    csrr    t0, time
    csrr    t1, time
    bgeu    t0, t1, fail1
    li      t2, MTIME_LO
    lw      t3, 0(t2)
    csrr    t0, time
    sub     t0, t0, t3          // time - mtime (both read within a few cycles)
    li      t1, 64
    bgeu    t0, t1, fail2
    csrr    t0, timeh
    lw      t3, 0(t2)
    lw      t1, 4(t2)           // mtime hi
    bne     t0, t1, fail3       // (both still 0 this early)

    // ---- 2. timer interrupt: mtimecmp = mtime + 300 ----
    li      t2, MTIME_LO
    lw      t3, 0(t2)
    addi    t3, t3, 300
    li      t0, MTIMECMP_HI
    sw      zero, 0(t0)
    li      t0, MTIMECMP_LO
    sw      t3, 0(t0)
    csrr    t4, mip
    andi    t4, t4, 0x80
    bnez    t4, fail4           // not yet pending
    li      t1, 0x80            // MTIE
    csrw    mie, t1
    csrsi   mstatus, 0x8        // MIE
    li      s0, 0
1:  addi    s0, s0, 1
    li      t1, 10000
    bgeu    s0, t1, fail5       // never fired
    beqz    s2, 1b
    // mtime must have passed mtimecmp when it fired.
    lw      t1, 0(t2)
    bltu    t1, t3, fail6

    // ---- 3. software interrupt via msip ----
    li      t1, 0x8             // MSIE only
    csrw    mie, t1
    li      t0, MSIP
    li      t1, 1
    sw      t1, 0(t0)
    li      s0, 0
1:  addi    s0, s0, 1
    li      t1, 1000
    bgeu    s0, t1, fail7
    beqz    s3, 1b

    // ---- 4. mtime is writable ----
    csrci   mstatus, 0x8
    li      t2, MTIME_LO
    li      t1, 0x10000000
    sw      t1, 0(t2)
    lw      t0, 0(t2)
    bltu    t0, t1, fail8
    csrr    t0, time
    bltu    t0, t1, fail8

    li      t0, GPIO_OUT
    li      t1, 0x600D0000
    sw      t1, 0(t0)
1:  j       1b

fail1: li a0, 1; j fail
fail2: li a0, 2; j fail
fail3: li a0, 3; j fail
fail4: li a0, 4; j fail
fail5: li a0, 5; j fail
fail6: li a0, 6; j fail
fail7: li a0, 7; j fail
fail8: li a0, 8; j fail
fail_tmr_stuck: li a0, 10; j fail
fail_sw_stuck:  li a0, 11; j fail
fail:
    li      t0, GPIO_OUT
    li      t1, 0xBAD00000
    or      t1, t1, a0
    sw      t1, 0(t0)
1:  j       1b
