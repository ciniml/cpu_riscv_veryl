// Directed test for the PLIC (src/plic.veryl) using the UART's THRE
// interrupt as source 1, run on the full `Top` (memory at 0).
//
//   1. M context: priority/enable/threshold, external interrupt
//      (cause 0x8000000B) fires, claim returns 1, the UART interrupt is
//      cleared by reading IIR, complete releases the source, meip drops.
//   2. Threshold masks the interrupt (priority 1, threshold 1 → no irq).
//   3. S context with mideleg.SEIP: drop to S-mode with SIE+SEIE, the
//      interrupt arrives as cause 0x80000009 at stvec, claimed and
//      completed through context 1.
//   4. pending register reflects the raw source while unclaimed.
//
// Result via GPIO OUT (0xA000_0000): 0x600D0000 pass, 0xBAD00000|code fail.

#define UART_IER    0xA0001001
#define UART_IIR    0xA0001002
#define PLIC        0x0C000000
#define PLIC_PRIO1  (PLIC + 4)
#define PLIC_PEND   (PLIC + 0x1000)
#define PLIC_EN_M   (PLIC + 0x2000)
#define PLIC_EN_S   (PLIC + 0x2080)
#define PLIC_THR_M  (PLIC + 0x200000)
#define PLIC_CLM_M  (PLIC + 0x200004)
#define PLIC_THR_S  (PLIC + 0x201000)
#define PLIC_CLM_S  (PLIC + 0x201004)
#define GPIO_OUT    0xA0000000

    .text
    .globl _start
_start:
    j       main
    .align 2
mtrap:
    csrr    t4, mcause
    li      t5, 0x8000000B
    bne     t4, t5, fail_bad_m
    li      t0, PLIC_CLM_M
    lw      s1, 0(t0)                   // claim → id
    li      t5, 1
    bne     s1, t5, fail_claim_m
    li      t0, UART_IIR
    lb      zero, 0(t0)                 // reading IIR clears THRE
    li      t0, PLIC_CLM_M
    sw      s1, 0(t0)                   // complete
    li      s2, 1
    mret
strap:
    csrr    t4, scause
    li      t5, 0x80000009
    bne     t4, t5, fail_bad_s
    li      t0, PLIC_CLM_S
    lw      s1, 0(t0)
    li      t5, 1
    bne     s1, t5, fail_claim_s
    li      t0, UART_IIR
    lb      zero, 0(t0)
    li      t0, PLIC_CLM_S
    sw      s1, 0(t0)
    li      s3, 1
    sret

main:
    la      t0, mtrap
    csrw    mtvec, t0
    la      t0, strap
    csrw    stvec, t0
    li      s2, 0
    li      s3, 0

    // ---- 1. M context ----
    li      t0, PLIC_PRIO1
    li      t1, 3
    sw      t1, 0(t0)
    li      t0, PLIC_THR_M
    sw      zero, 0(t0)
    li      t0, PLIC_EN_M
    li      t1, 2                       // source 1
    sw      t1, 0(t0)
    li      t1, 0x800                   // MEIE
    csrw    mie, t1
    // Arm the UART THRE interrupt (TX FIFO is empty → pending at once).
    li      t0, UART_IER
    li      t1, 2
    sb      t1, 0(t0)
    // 4. pending bit visible before enabling MIE
    li      t0, PLIC_PEND
    lw      t2, 0(t0)
    andi    t2, t2, 2
    beqz    t2, fail4
    csrr    t2, mip
    li      t3, 0x800
    and     t2, t2, t3
    beqz    t2, fail1a                  // meip must be high
    csrsi   mstatus, 0x8                // MIE
    li      s0, 0
1:  addi    s0, s0, 1
    li      t1, 1000
    bgeu    s0, t1, fail1b
    beqz    s2, 1b
    csrci   mstatus, 0x8
    csrr    t2, mip
    li      t3, 0x800
    and     t2, t2, t3
    bnez    t2, fail1c                  // completed + IIR read → no irq

    // ---- 2. threshold masks ----
    li      t0, PLIC_PRIO1
    li      t1, 1
    sw      t1, 0(t0)
    li      t0, PLIC_THR_M
    sw      t1, 0(t0)                   // threshold 1 ≥ priority 1
    li      t0, UART_IER
    li      t1, 2
    sb      t1, 0(t0)                   // re-arm THRE (write IER with ETBEI, FIFO empty)
    li      t0, PLIC_PEND
    lw      t2, 0(t0)
    andi    t2, t2, 2
    beqz    t2, fail2a                  // pending, but...
    csrr    t2, mip
    li      t3, 0x800
    and     t2, t2, t3
    bnez    t2, fail2b                  // ...masked by the threshold
    li      t0, PLIC_THR_M
    sw      zero, 0(t0)
    csrr    t2, mip
    li      t3, 0x800
    and     t2, t2, t3
    beqz    t2, fail2c
    li      t0, PLIC_EN_M
    sw      zero, 0(t0)                 // disable M context
    csrr    t2, mip
    li      t3, 0x800
    and     t2, t2, t3
    bnez    t2, fail2d

    // ---- 3. S context ----
    li      t0, PLIC_EN_S
    li      t1, 2
    sw      t1, 0(t0)
    li      t0, PLIC_THR_S
    sw      zero, 0(t0)
    csrr    t2, mip
    li      t3, 0x200
    and     t2, t2, t3                  // SEIP
    beqz    t2, fail3a
    li      t1, 0x200
    csrw    mideleg, t1                 // delegate SEIP
    csrw    mie, t1                     // SEIE
    li      t1, 0x1800
    csrc    mstatus, t1
    li      t1, 0x0800                  // MPP = S
    csrs    mstatus, t1
    la      t0, smode
    csrw    mepc, t0
    mret
smode:
    csrsi   sstatus, 0x2                // SIE
    li      s0, 0
1:  addi    s0, s0, 1
    li      t1, 1000
    bgeu    s0, t1, fail3b
    beqz    s3, 1b
    csrci   sstatus, 0x2
    // Back to M via ecall (delegation off for ecall → mtrap) — simpler:
    // report from S-mode directly; GPIO is physical and paging is off.
    li      t0, GPIO_OUT
    li      t1, 0x600D0000
    sw      t1, 0(t0)
1:  j       1b

fail_bad_m:   li a0, 20; j fail
fail_claim_m: li a0, 21; j fail
fail_bad_s:   li a0, 30; j fail
fail_claim_s: li a0, 31; j fail
fail1a: li a0, 0x1a; j fail
fail1b: li a0, 0x1b; j fail
fail1c: li a0, 0x1c; j fail
fail2a: li a0, 0x2a; j fail
fail2b: li a0, 0x2b; j fail
fail2c: li a0, 0x2c; j fail
fail2d: li a0, 0x2d; j fail
fail3a: li a0, 0x3a; j fail
fail3b: li a0, 0x3b; j fail
fail4:  li a0, 4; j fail
fail:
    li      t0, GPIO_OUT
    li      t1, 0xBAD00000
    or      t1, t1, a0
    sw      t1, 0(t0)
1:  j       1b
