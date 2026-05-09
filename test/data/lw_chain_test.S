// Regression test for the pipeline bug described in
// doc/cpu_pipeline_bug.md.
//
// Failing pattern observed on the FPGA: after a JAL returns from a
// callee, a six-LW callee-saved-restore sequence ending in
// `addi sp,sp,N; ret` corrupts s1 (s1 = pc-relative junk instead of
// the loaded value). We exercise that exact instruction order here.
//
// Layout:
//   _start sets up sp + a stack frame, primes [sp+0..28] with sentinels,
//   pre-loads s0..s4 with deliberately-wrong garbage, then JALs into a
//   minimal callee whose first instruction is `lw ra,28(sp)` (the
//   suspect chain). The callee's `ret` sends control back to a checker
//   block that verifies every restored register and ECALLs with x10=0
//   on success, x10=non-zero on failure (so the harness reports the
//   register that broke).
//
// Build:
//   ${RV}/bin/riscv64-unknown-elf-gcc -mabi=ilp32 -march=rv32i \
//       -nostdlib -nostartfiles -Wl,-Ttext=0x80000000 \
//       lw_chain_test.S -o lw_chain_test.elf
//   ${RV}/bin/riscv64-unknown-elf-objcopy -O binary lw_chain_test.elf \
//       lw_chain_test.bin
//   od -An -tx4 -w4 -v lw_chain_test.bin | sed 's/^ *//' \
//       > lw_chain_test.hex
//
// (See test/data/Makefile for the wired-up rule.)

    .text
    .globl _start
_start:
    // -------------------------------------------------------------
    // sp = 0x80001000 (4 KiB above .text — well clear of the code)
    // -------------------------------------------------------------
    lui   sp, 0x80001          // sp = 0x80001000
    addi  sp, sp, -32          // grow frame; the LW chain restores
                                //   ra,s0,s1,s2,s3,s4 from this frame

    // -------------------------------------------------------------
    // Stage the values that the LW chain will load.
    // sp+28 → ra (return target = `check_after_ret`)
    // sp+24 → s0 = 0x11111111
    // sp+20 → s1 = 0xCAFEBABE  ← the register the bug corrupts
    // sp+16 → s2 = 0x33333333
    // sp+12 → s3 = 0x44444444
    // sp+ 8 → s4 = 0x55555555
    // -------------------------------------------------------------
    la    t0, check_after_ret
    sw    t0, 28(sp)

    li    t0, 0x11111111
    sw    t0, 24(sp)
    li    t0, 0xCAFEBABE
    sw    t0, 20(sp)
    li    t0, 0x33333333
    sw    t0, 16(sp)
    li    t0, 0x44444444
    sw    t0, 12(sp)
    li    t0, 0x55555555
    sw    t0, 8(sp)

    // -------------------------------------------------------------
    // Poison the actual registers with values that *cannot* match the
    // expected post-restore state. If the LW chain runs correctly,
    // every poison is overwritten by the loaded sentinel.
    // -------------------------------------------------------------
    li    s0, 0xAA000000
    li    s1, 0xAA000001
    li    s2, 0xAA000002
    li    s3, 0xAA000003
    li    s4, 0xAA000004

    // -------------------------------------------------------------
    // The bug pattern: JAL into a tiny callee whose body ends with
    // the offending six-LW + addi + ret epilogue. The JAL writes ra
    // (= address of the LW chain) and the chain's first instruction
    // immediately re-writes ra from memory.
    // -------------------------------------------------------------
    jal   ra, callee_with_lw_chain

    // -------------------------------------------------------------
    // We never fall through here — the callee returns to
    // `check_after_ret` via `ret` (jalr x0,0(ra)).
    // -------------------------------------------------------------
    j     fail_unreachable

// ---------------------------------------------------------------------
// Callee. Body intentionally minimal so the only thing we exercise is
// the JAL → six-LW → addi sp → ret tail pattern. We don't bother
// saving any callee-saved regs because the caller already poisoned
// them — the loads come from the pre-staged frame above.
// ---------------------------------------------------------------------
    .globl callee_with_lw_chain
callee_with_lw_chain:
    // The disassembled buggy `draw_cell_at` epilogue, exactly:
    lw    ra, 28(sp)           // (a) loads return address
    lw    s0, 24(sp)
    lw    s1, 20(sp)           // (b) loads the suspect value 0xCAFEBABE
    lw    s2, 16(sp)
    lw    s3, 12(sp)
    lw    s4, 8(sp)
    addi  sp, sp, 32
    ret                         // jalr x0, 0(ra)

// ---------------------------------------------------------------------
// Post-return verification. ECALL fail-codes:
//   1: s1 corrupted   (the canonical bug)
//   2: s0 corrupted
//   3: s2 corrupted
//   4: s3 corrupted
//   5: s4 corrupted
//   6: ra didn't redirect to this label
//   7: control fell through past the JAL (callee never returned)
// On success, ECALL with x10 = 0.
// ---------------------------------------------------------------------
check_after_ret:
    li    t0, 0xCAFEBABE
    bne   s1, t0, fail_s1
    li    t0, 0x11111111
    bne   s0, t0, fail_s0
    li    t0, 0x33333333
    bne   s2, t0, fail_s2
    li    t0, 0x44444444
    bne   s3, t0, fail_s3
    li    t0, 0x55555555
    bne   s4, t0, fail_s4

    // Success: notify harness via ecall (a0 = 0).
    li    a0, 0
    ecall
    j     .                    // shouldn't be reached

fail_s1:
    li    a0, 1
    ecall
    j     .
fail_s0:
    li    a0, 2
    ecall
    j     .
fail_s2:
    li    a0, 3
    ecall
    j     .
fail_s3:
    li    a0, 4
    ecall
    j     .
fail_s4:
    li    a0, 5
    ecall
    j     .
fail_unreachable:
    li    a0, 7
    ecall
    j     .
