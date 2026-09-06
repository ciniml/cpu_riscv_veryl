// Directed regression test for the "interrupt latched with the pre-CSR-write
// interrupt-enable state" hazard.
//
// Background: an interrupt is attached to the instruction in ID as
//   id_take_int = id_valid && csr_int_pending
// and carried down the pipe; it is NOT re-evaluated against the live CSR
// state at the commit (MEM) point. A CSR write to mstatus (e.g. the
// `csrci mstatus, MIE` that spin_lock_irqsave uses to disable interrupts)
// only commits at MEM, so during the ~2 cycle window while it is in EX/MEM
// the instruction(s) right behind it in ID still see the OLD MIE. If an
// interrupt source asserts in that window, the interrupt is wrongly taken
// on an instruction inside the just-disabled critical section, which on a
// UP kernel manifests as a spinlock lock-up (do_raw_spin_lock).
//
// This test sweeps the interrupt's rising edge (in single-cycle steps)
// across all pipeline phases relative to a `csrci mstatus, MIE`. For each
// sweep step the bench raises meip `d+1` cycles after a marker store; a
// generous pre-`csrci` gap of nops means small d lands the edge before the
// disable, large d after it, and some d lands it exactly in the shadow
// window. A correct core masks the whole disabled region, so the (level)
// interrupt is only ever taken at or after the re-enabling `csrsi`; taking
// it inside [dis0, csrsi_lbl) is the bug and sets a sticky flag.
//
// Result codes (written to 0x8000_1004): 0 = pass, 10 = interrupt taken in
// the disabled region (BUG), 12 = vacuous (no interrupt ever fired — the
// bench never raised meip; test setup is broken), 6 = unexpected cause.
//
// Protocol with the testbench (test_irq_shadow in src/tb_core.veryl):
//   store d    to 0x8000_1014  → arm: meip will rise d+1 cycles after marker
//   store any  to 0x8000_1010  → marker: starts the countdown to raise meip
//   store 2    to 0x8000_1000  → drop meip and cancel any pending countdown
//   store a0   to 0x8000_1004  → report result (0 = pass) and stop
//
// Build:
//   ${RV}/bin/riscv64-unknown-elf-gcc -mabi=ilp32 -march=rv32i \
//       -nostdlib -nostartfiles -Wl,-Ttext=0x80000000 \
//       irq_shadow_test.S -o irq_shadow_test.elf
//   ${RV}/bin/riscv64-unknown-elf-objcopy -O binary irq_shadow_test.elf irq_shadow_test.bin
//   od -An -tx4 -w4 -v irq_shadow_test.bin | sed 's/^ *//' > irq_shadow_test.hex

#define MAILBOX 0x80001000
#define RESULT  0x80001004
#define MARKER  0x80001010
#define ARM     0x80001014
#define NSWEEP  40

    .text
    .globl _start
_start:
    la      t0, trap
    csrw    mtvec, t0
    li      a0, MAILBOX
    la      a1, MARKER
    la      a2, ARM
    li      t1, 0x800           // MEIE
    csrw    mie, t1
    li      s5, 0               // bug flag (sticky)
    li      s3, 0               // number of interrupts observed (sanity)
    li      s6, 0               // sweep index d

sweep:
    li      s2, 0               // "interrupt seen this iteration" flag
    csrsi   mstatus, 0x8        // MIE = 1 (enable)
    sw      s6, 0(a2)           // arm: raise meip d+1 cycles after marker
    sw      a1, 0(a1)           // MARKER: start the countdown
    // Pre-csrci gap: as d sweeps, the meip edge walks across these nops,
    // then the csrci shadow, then the enabled region below.
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    csrci   mstatus, 0x8        // DISABLE MIE  <-- shadow starts here
dis0:
    addi    s0, s0, 1           // disabled region (mepc here => BUG)
    addi    s0, s0, 1
    addi    s0, s0, 1
    addi    s0, s0, 1
    addi    s0, s0, 1
    addi    s0, s0, 1
csrsi_lbl:
    csrsi   mstatus, 0x8        // ENABLE MIE  <-- legal target region begins
    // A pending (level) meip is taken here on a correct core.
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    addi    zero, zero, 0
    csrci   mstatus, 0x8        // MIE off before the next iteration
    li      t2, 2
    sw      t2, 0(a0)           // drop meip + cancel any pending countdown
    add     s3, s3, s2          // tally: did this iteration take an interrupt?
    addi    s6, s6, 1
    li      t3, NSWEEP
    blt     s6, t3, sweep

    // Done sweeping.
    bnez    s5, fail_shadow     // interrupt landed in a disabled region
    beqz    s3, fail_vacuous    // never took an interrupt: setup broken
    li      a0, 0
    j       exit_m

fail_shadow:
    li      a0, 10              // interrupt taken inside the disabled region
    j       exit_m
fail_vacuous:
    li      a0, 12              // no interrupt ever fired
    j       exit_m

    // ---- trap handler (M-mode) ----
    .align 2
trap:
    csrr    t4, mcause
    li      t5, 0x8000000b      // M external interrupt
    bne     t4, t5, unexpected
    csrr    s1, mepc            // where the interrupt hit
    li      t2, 2
    sw      t2, 0(a0)           // drop meip immediately (avoid re-fire)
    li      s2, 1
    // Sticky bug detection: dis0 <= mepc < csrsi_lbl ?
    la      t4, dis0
    la      t6, csrsi_lbl
    bltu    s1, t4, 1f          // hit before the disabled region: legal-early
    bgeu    s1, t6, 1f          // hit at/after csrsi: correct (masked region)
    li      s5, 1               // BUG: interrupt landed in the disabled region
1:
    mret

unexpected:
    li      a0, 6               // unexpected cause
    j       exit_m

exit_m:
    li      t0, RESULT
    sw      a0, 0(t0)
1:
    j       1b
