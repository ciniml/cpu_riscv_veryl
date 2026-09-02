// Directed test for the trap machinery that riscv-tests' `p` environment
// does not cover: an asynchronous M-mode external interrupt, the
// mstatus MIE/MPIE/MPP stack, and U-mode ECALL / illegal-CSR traps.
//
// Protocol with the testbench (test_irq in src/tb_core.veryl): the
// program writes a mailbox word at 0x8000_1000 —
//   1 → the bench raises i_meip,  2 → the bench drops it —
// and reports its result by writing a0 to 0x8000_1004 (0 = pass,
// otherwise the failure code). ECALL is used *inside* the test (U-mode
// syscall path), so the bench must not treat o_exit as "finished".
//
// Build:
//   ${RV}/bin/riscv64-unknown-elf-gcc -mabi=ilp32 -march=rv32i \
//       -nostdlib -nostartfiles -Wl,-Ttext=0x80000000 \
//       irq_test.S -o irq_test.elf
//   ${RV}/bin/riscv64-unknown-elf-objcopy -O binary irq_test.elf irq_test.bin
//   od -An -tx4 -w4 -v irq_test.bin | sed 's/^ *//' > irq_test.hex

#define MAILBOX 0x80001000

    .text
    .globl _start
_start:
    la      t0, trap
    csrw    mtvec, t0
    li      s0, 0               // loop counter
    li      s2, 0               // "interrupt seen" flag
    li      s4, 0               // U-mode trap counter
    li      a0, MAILBOX

    // ---- 1. external interrupt in M-mode ----
    li      t1, 0x800           // MEIE
    csrw    mie, t1
    csrsi   mstatus, 0x8        // MIE
    li      t2, 1
    sw      t2, 0(a0)           // ask the bench to raise meip
loop:
    addi    s0, s0, 1
    beqz    s2, loop

    // After the handler returned: MIE must be restored, MPP cleared to U.
    csrr    t4, mstatus
    li      t5, 0x1888          // MPP | MPIE | MIE
    and     t4, t4, t5
    li      t5, 0x0088          // expect MPP == U(0), MPIE == 1, MIE == 1
    bne     t4, t5, fail2
    // mepc was inside the loop: either the addi (loop+0) or the beqz
    // (loop+4).
    la      t5, loop
    sub     t6, s1, t5
    li      t5, 8
    bgeu    t6, t5, fail3
    // Precise resumption: the interrupted instruction was executed
    // exactly once after mret, not skipped and not duplicated. If it
    // was the addi the counter is one higher than at the interrupt,
    // if it was the beqz the counter is unchanged.
    beqz    t6, 1f
    addi    s3, s3, -1          // hit the beqz: no extra increment
1:
    bne     s0, s3, fail4

    // ---- 2. drop to U-mode ----
    csrci   mstatus, 0x8        // MIE off, so no more interrupts
    li      t1, 0x1800
    csrc    mstatus, t1         // MPP = U
    la      t0, umode
    csrw    mepc, t0
    mret

umode:
    // Reading an M-mode CSR from U must trap (illegal instruction).
    csrr    t0, mstatus
    // mret from U must trap (illegal instruction).
    mret
    // ECALL from U → cause 8.
    ecall
    // The handler bumps mepc past each trapping instruction and returns
    // here; s4 counts what it saw. Anything else is a failure.
    // (This code runs in U-mode; it must not touch CSRs.)
    li      t0, 3
    bne     s4, t0, fail5u
    li      a0, 0
    ecall                       // from U: cause 8 → handler → success exit
fail5u:
    li      a0, 5
    ecall

    // ---- trap handler (M-mode) ----
    .align 2
trap:
    csrr    t4, mcause
    li      t5, 0x8000000b      // M external interrupt
    beq     t4, t5, irq
    li      t5, 2               // illegal instruction (from U-mode tests)
    beq     t4, t5, u_illegal
    li      t5, 8               // ECALL from U
    beq     t4, t5, u_ecall
    li      a0, 6               // unexpected cause
    j       exit_m

irq:
    // Interrupt while in M-mode: MPP == M, MPIE == 1 (MIE was on), MIE == 0.
    csrr    t4, mstatus
    li      t5, 0x1888
    and     t4, t4, t5
    li      t5, 0x1880
    bne     t4, t5, fail1
    csrr    s1, mepc            // remember where it hit
    mv      s3, s0              // counter value at the interrupt
    addi    s3, s3, 1
    li      t2, 2
    sw      t2, 0(a0)           // bench drops meip
    li      s2, 1
    mret

u_illegal:
    // tval must hold the instruction bits.
    csrr    t4, mtval
    csrr    t6, mepc
    lw      t5, 0(t6)
    bne     t4, t5, fail7
    // The trap came from U: MPP == U.
    csrr    t4, mstatus
    li      t5, 0x1800
    and     t4, t4, t5
    bnez    t4, fail8
    addi    s4, s4, 1
    csrr    t6, mepc
    addi    t6, t6, 4
    csrw    mepc, t6
    mret

u_ecall:
    // Final "li a0,0; ecall" from U-mode arrives here with a0 == 0 → exit.
    beqz    a0, exit_m
    li      t0, 5
    beq     a0, t0, exit_m      // fail5u
    addi    s4, s4, 1
    csrr    t6, mepc
    addi    t6, t6, 4
    csrw    mepc, t6
    mret

fail1:  li a0, 1; j exit_m
fail2:  li a0, 2; j exit_m
fail3:  li a0, 3; j exit_m
fail4:  li a0, 4; j exit_m
fail7:  li a0, 7; j exit_m
fail8:  li a0, 8; j exit_m

exit_m:
    // Report a0 (0 = pass) to the bench and stop.
    li      t0, MAILBOX + 4
    sw      a0, 0(t0)
1:
    j       1b
