// Directed test for the DDR3 path of `TopDdr3` (src/top_ddr3.veryl),
// run from the bootrom BSRAM at 0 with the DDR3 model behind Ddr3Ctrl.
//
// Result is reported through the GPIO OUT register (0xA000_0000):
//   0x600D0000          pass
//   0xBAD00000 | code   failure
//
// Build:
//   ${RISCV}/bin/riscv64-unknown-elf-gcc -mabi=ilp32 -march=rv32i \
//       -nostdlib -nostartfiles -Wl,-Ttext=0x0 ddr3_test.S -o ddr3_test.elf
//   ${RISCV}/bin/riscv64-unknown-elf-objcopy -O binary ddr3_test.elf ddr3_test.bin
//   od -An -tx4 -w4 -v ddr3_test.bin | sed 's/^ *//' > ddr3_test.hex

#define GPIO_OUT   0xA0000000
#define DDR3_CTL   0xA0007000
#define DDR3_BASE  0x80000000

    .text
    .globl _start
_start:
    li      sp, 0x2000
    li      s0, GPIO_OUT
    li      s1, DDR3_CTL
    li      s2, DDR3_BASE

    // 1. wait for init_done
    li      t1, 0x100000
1:  lw      t0, 0(s1)
    andi    t0, t0, 1
    bnez    t0, 2f
    addi    t1, t1, -1
    bnez    t1, 1b
    li      a0, 1
    j       fail
2:
    // 2. word writes to 8 lines spread over banks / rows, then verify
    li      t1, 0                   // i
    li      t2, 8
3:  slli    t3, t1, 20              // stride 1 MiB -> different rows / banks
    add     t3, t3, s2
    slli    t4, t1, 4
    add     t3, t3, t4              // + 16 * i within the line group
    li      t5, 0x12345678
    add     t5, t5, t1
    sw      t5, 0(t3)
    not     t6, t5
    sw      t6, 4(t3)
    sw      t1, 12(t3)
    addi    t1, t1, 1
    bne     t1, t2, 3b

    li      t1, 0
4:  slli    t3, t1, 20
    add     t3, t3, s2
    slli    t4, t1, 4
    add     t3, t3, t4
    li      t5, 0x12345678
    add     t5, t5, t1
    lw      a1, 0(t3)
    li      a0, 2
    bne     a1, t5, fail
    not     t6, t5
    lw      a1, 4(t3)
    li      a0, 3
    bne     a1, t6, fail
    lw      a1, 12(t3)
    li      a0, 4
    bne     a1, t1, fail
    addi    t1, t1, 1
    bne     t1, t2, 4b

    // 3. byte / half-word stores into one line, read back as words
    li      t3, 0x80001230
    li      t5, 0
    sw      t5, 0(t3)
    sw      t5, 4(t3)
    sw      t5, 8(t3)
    sw      t5, 12(t3)
    li      t5, 0xAA
    sb      t5, 1(t3)
    li      t5, 0x55
    sb      t5, 6(t3)
    li      t5, 0xBEEF
    sh      t5, 10(t3)
    li      t5, 0xC0DE
    sh      t5, 12(t3)
    li      t5, 0x77
    sb      t5, 15(t3)
    lw      a1, 0(t3)
    li      t5, 0x0000AA00
    li      a0, 5
    bne     a1, t5, fail
    lw      a1, 4(t3)
    li      t5, 0x00550000
    li      a0, 6
    bne     a1, t5, fail
    lw      a1, 8(t3)
    li      t5, 0xBEEF0000
    li      a0, 7
    bne     a1, t5, fail
    lw      a1, 12(t3)
    li      t5, 0x7700C0DE
    li      a0, 8
    bne     a1, t5, fail
    lbu     a1, 15(t3)
    li      t5, 0x77
    li      a0, 9
    bne     a1, t5, fail
    lhu     a1, 10(t3)
    li      t5, 0xBEEF
    li      a0, 10
    bne     a1, t5, fail
    lb      a1, 1(t3)
    li      t5, 0xFFFFFFAA
    li      a0, 11
    bne     a1, t5, fail

    // 4. top of the 128 MiB and the line right below, no aliasing to 0
    li      t3, 0x87FFFFF0
    li      t5, 0xCAFEF00D
    sw      t5, 12(t3)
    li      t4, 0x80000000
    li      t6, 0x0BADF00D
    sw      t6, 12(t4)
    lw      a1, 12(t3)
    li      a0, 12
    bne     a1, t5, fail
    lw      a1, 12(t4)
    li      a0, 13
    bne     a1, t6, fail

    // 5. copy a small routine into DDR3 and run it there (fetch path)
    la      t3, ddr_code
    la      t4, ddr_code_end
    li      t5, 0x80100000
    mv      t6, t5
5:  lw      a1, 0(t3)
    sw      a1, 0(t6)
    addi    t3, t3, 4
    addi    t6, t6, 4
    bne     t3, t4, 5b
    fence.i                         // I-cache may hold stale lines for 0x80100000
    li      a0, 14
    li      a1, 100
    jalr    ra, 0(t5)               // returns a1 = a1 * 3 + 7 computed in DDR3
    li      t5, 307
    bne     a1, t5, fail

    // 6. read back the calibration register
    lw      a1, 4(s1)
    andi    a1, a1, 0x3f
    li      a0, 15
    beqz    a1, fail

    li      t0, 0x600D0000
    sw      t0, 0(s0)
6:  j       6b

fail:
    li      t0, 0xBAD00000
    or      t0, t0, a0
    sw      t0, 0(s0)
7:  j       7b

    .align 4
ddr_code:
    slli    t0, a1, 1
    add     a1, a1, t0
    addi    a1, a1, 7
    // a loop so several lines / a backward branch are fetched from DDR3
    li      t0, 4
8:  addi    t0, t0, -1
    bnez    t0, 8b
    ret
    .align 4
ddr_code_end:
    nop
