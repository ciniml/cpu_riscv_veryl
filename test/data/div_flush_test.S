// Directed test: a divide in EX when an older instruction traps in MEM.
//
// The trap flushes IF/ID/EX, so the divide must not execute; the handler
// returns to it and it runs exactly once. The divides overwrite their
// source (rd = rs1) so running one twice gives a different result
// (100 / 7 = 14, 14 / 7 = 2). The body runs three times: the first pass
// fetches from a cold I-cache (an instruction every ~3 cycles, so the
// divide never trails the trap); later passes hit and issue back to back.
// The tail adds dependency chains (RAW stalls, load-use, divide after
// divide) for the pipeline-trace check (tools/run_pipe_check.sh).
//
// Protocol with the testbench (test_div_flush in src/tb_core.veryl): the
// result goes to 0x8000_1004 (0 = pass, otherwise the failing case).
//
// Build (compressed only in case 5, so ecall / lw and div are adjacent):
//   ${RV}/bin/riscv64-unknown-elf-gcc -mabi=ilp32 -march=rv32imc \
//       -nostdlib -nostartfiles -Wl,-Ttext=0x80000000 \
//       div_flush_test.S -o div_flush_test.elf
//   ${RV}/bin/riscv64-unknown-elf-objcopy -O binary div_flush_test.elf div_flush_test.bin
//   od -An -tx4 -w4 -v div_flush_test.bin | sed 's/^ *//' > div_flush_test.hex

#define MAILBOX 0x80001000

    .option norvc
    .text
    .globl _start
_start:
    la      t0, trap
    csrw    mtvec, t0
    li      a0, MAILBOX
    li      s1, 0               // traps taken
    li      s3, 3               // passes
pass:
    li      a2, 7

    // ---- 1. ECALL in MEM, DIV in EX ----
    li      a1, 100
    ecall
    div     a1, a1, a2
    li      t0, 14
    li      a5, 1
    bne     a1, t0, done

    // ---- 2. misaligned load trap (raised in EX, taken in MEM), DIVU behind ----
    li      a3, 100
    lw      t1, 1(a0)
    divu    a3, a3, a2
    li      t0, 14
    li      a5, 2
    bne     a3, t0, done

    // ---- 3. REM behind an ECALL ----
    li      a4, 100
    ecall
    rem     a4, a4, a2          // 100 % 7 = 2, again 2 % 7 = 2 -> use rd = rs2 form
    li      a6, 30
    ecall
    rem     a2, a6, a2          // 30 % 7 = 2; twice: 30 % 2 = 0
    li      t0, 2
    li      a5, 3
    bne     a2, t0, done

    // ---- 4. dependency chains ----
    li      t1, 1
    add     t2, t1, t1
    add     t2, t2, t1
    add     t2, t2, t1          // 4
    sw      t2, 8(a0)
    lw      t3, 8(a0)
    add     t3, t3, t3          // load-use: 8
    li      a2, 7
    li      t4, 1000
    div     t4, t4, a2          // 142
    div     t4, t4, a2          // 20
    mul     t4, t4, t3          // 160
    li      t0, 160
    li      a5, 5
    bne     t4, t0, done

    // ---- 5. RAW inside compressed pairs (the fetch buffer hands both
    //      halves of a word over back to back; 32-bit instructions arrive
    //      too far apart for a RAW stall in this bench) ----
    .option rvc
    .balign 4
    c.li    a4, 3
    c.add   a4, a4              // RAW on a4: 6
    c.addi  a4, 1               // 7
    c.add   a4, a4              // RAW: 14
    c.sw    a4, 8(a0)
    c.nop
    c.lw    a3, 8(a0)
    c.add   a3, a4              // load-use: 28
    .option norvc
    li      t0, 28
    li      a5, 6
    bne     a3, t0, done

    addi    s3, s3, -1
    bnez    s3, pass

    li      t0, 12              // four traps per pass
    li      a5, 4
    bne     s1, t0, done
    li      a5, 0
done:
    sw      a5, 4(a0)
1:  j       1b

trap:
    csrr    t3, mepc
    addi    t3, t3, 4
    csrw    mepc, t3
    addi    s1, s1, 1
    mret
