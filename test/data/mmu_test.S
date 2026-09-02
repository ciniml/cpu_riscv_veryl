// Directed Sv32 MMU test (src/mmu.veryl) with a two-level page table,
// run on SimTop (memory at 0x8000_0000, 64 KiB). Complements
// riscv-tests' rv32si-p-dirty, which only uses a megapage under MPRV.
//
// Physical layout (all inside the 64 KiB image + RAM):
//   0x8000_0000  code / data (this file)                 ← 4 KiB pages
//   0x8000_4000  level-1 table (root)
//   0x8000_5000  level-0 table for VPN[1] = 0x200 (VA 0x8000_0000..)
//   0x8000_6000  level-0 table for VPN[1] = 0x040 (VA 0x1000_0000..)
//   0x8000_7000  "data page"  (mapped at VA 0x1000_0000 RW, and at
//                              VA 0x1000_1000 read-only)
//   0x8000_8000  "user page"  (U=1, RW, mapped at VA 0x1000_2000)
//   0x8000_9000  "noA page"   (A=0, mapped at VA 0x1000_3000)
//   0x8000_A000  "exec page"  (copy of a tiny routine, X-only, mapped
//                              at VA 0x1000_4000)
// Virtual mapping of the code region 0x8000_0000..0x8000_FFFF is
// identity through 16 level-0 leaves (S-mode RWX, A=1, D=1).
//
// The program switches to S-mode with paging on and checks:
//   1. code runs under translation (fetch through ITLB)
//   2. load/store via a non-identity mapping, data readback through
//      the physical alias
//   3. store to a read-only page → cause 15, stval = VA
//   4. load from an unmapped VA → cause 13, stval = VA
//   5. access to a U page from S without SUM → cause 13; with SUM ok
//   6. load from a page with A = 0 → cause 13; after software sets A,
//      the same load succeeds without an SFENCE.VMA
//   7. execute from an X-only page via a non-identity VA (fetch
//      translation + return)
//   8. fetch from a non-executable page → cause 12, stval = VA
// Traps are delegated to S-mode (medeleg) and handled at stvec; the
// handler skips the faulting instruction and records the cause/tval.
// Result: mailbox word 0x8000_1004 (physical == virtual) ← 0 pass,
// otherwise the failing step number.

#define MAILBOX     0x80001004
#define ROOT_PT     0x80004000
#define PT_CODE     0x80005000
#define PT_DEV      0x80006000
#define DATA_PAGE   0x80007000
#define USER_PAGE   0x80008000
#define NOA_PAGE    0x80009000
#define EXEC_PAGE   0x8000A000

#define VA_DATA_RW  0x10000000
#define VA_DATA_RO  0x10001000
#define VA_USER     0x10002000
#define VA_NOA      0x10003000
#define VA_EXEC     0x10004000
#define VA_NOX      0x10005000
#define VA_UNMAPPED 0x10006000

// PTE bits
#define PTE_V 0x01
#define PTE_R 0x02
#define PTE_W 0x04
#define PTE_X 0x08
#define PTE_U 0x10
#define PTE_A 0x40
#define PTE_D 0x80

    .text
    .globl _start
_start:
    j       main
    .align 2
// ---- S-mode trap handler: record cause/tval, skip the instruction ----
strap:
    csrr    s8, scause
    csrr    s9, stval
    csrr    t6, sepc
    // Instruction page fault: the faulting instruction is at a VA we
    // cannot step over; return to the address saved in s11 instead.
    li      t5, 12
    beq     s8, t5, 1f
    addi    t6, t6, 4
    csrw    sepc, t6
    sret
1:  csrw    sepc, s11
    sret

// Small routine copied into EXEC_PAGE: returns 0x1234 in a0 via ra.
exec_stub:
    li      a0, 0x1234
    ret
exec_stub_end:

main:
    // ---- build the page tables (M-mode, physical) ----
    // root: VPN[1]=0x200 → PT_CODE, VPN[1]=0x040 → PT_DEV (non-leaf: V only)
    li      t0, ROOT_PT + 0x200 * 4
    li      t1, (PT_CODE >> 12) << 10 | PTE_V
    sw      t1, 0(t0)
    li      t0, ROOT_PT + 0x040 * 4
    li      t1, (PT_DEV >> 12) << 10 | PTE_V
    sw      t1, 0(t0)
    // PT_CODE: 16 identity leaves for 0x8000_0000..0x8000_FFFF, S RWX A D
    li      t0, PT_CODE
    li      t2, 0
    li      t1, (0x80000000 >> 12) << 10 | PTE_V | PTE_R | PTE_W | PTE_X | PTE_A | PTE_D
1:  sw      t1, 0(t0)
    addi    t0, t0, 4
    addi    t1, t1, 1 << 10
    addi    t2, t2, 1
    li      t3, 16
    bltu    t2, t3, 1b
    // PT_DEV entries
    li      t0, PT_DEV
    li      t1, (DATA_PAGE >> 12) << 10 | PTE_V | PTE_R | PTE_W | PTE_A | PTE_D
    sw      t1, 0(t0)                     // VA_DATA_RW
    li      t1, (DATA_PAGE >> 12) << 10 | PTE_V | PTE_R | PTE_A | PTE_D
    sw      t1, 4(t0)                     // VA_DATA_RO
    li      t1, (USER_PAGE >> 12) << 10 | PTE_V | PTE_R | PTE_W | PTE_U | PTE_A | PTE_D
    sw      t1, 8(t0)                     // VA_USER
    li      t1, (NOA_PAGE >> 12) << 10 | PTE_V | PTE_R | PTE_W | PTE_D
    sw      t1, 12(t0)                     // VA_NOA (A = 0)
    li      t1, (EXEC_PAGE >> 12) << 10 | PTE_V | PTE_X | PTE_A
    sw      t1, 16(t0)                     // VA_EXEC (X only)
    li      t1, (DATA_PAGE >> 12) << 10 | PTE_V | PTE_R | PTE_A | PTE_D
    sw      t1, 20(t0)                     // VA_NOX (R only, not X)
    sw      zero, 24(t0)                   // VA_UNMAPPED
    // copy exec_stub into EXEC_PAGE
    la      t0, exec_stub
    la      t1, exec_stub_end
    li      t2, EXEC_PAGE
1:  lw      t3, 0(t0)
    sw      t3, 0(t2)
    addi    t0, t0, 4
    addi    t2, t2, 4
    bltu    t0, t1, 1b
    fence.i

    // ---- delegate everything to S, enter S-mode with paging on ----
    la      t0, strap
    csrw    stvec, t0
    li      t0, 0xFFFF
    csrw    medeleg, t0
    li      t0, (1 << 31) | (ROOT_PT >> 12)
    csrw    satp, t0
    sfence.vma
    li      t0, 0x1800
    csrc    mstatus, t0
    li      t0, 0x0800                      // MPP = S
    csrs    mstatus, t0
    la      t0, smode
    csrw    mepc, t0
    mret

smode:
    // 1. we are executing translated code
    li      s0, 1

    // 2. non-identity data mapping
    li      s0, 2
    li      t0, VA_DATA_RW
    li      t1, 0xCAFE0001
    sw      t1, 0(t0)
    lw      t2, 0(t0)
    bne     t1, t2, fail
    li      t0, DATA_PAGE                   // identity alias
    lw      t2, 0(t0)
    bne     t1, t2, fail
    li      t0, VA_DATA_RO
    lw      t2, 0(t0)
    bne     t1, t2, fail

    // 3. store to read-only page → cause 15, stval = VA
    li      s0, 3
    li      s8, 0
    li      t0, VA_DATA_RO
    sw      t1, 0(t0)
    li      t5, 15
    bne     s8, t5, fail
    bne     s9, t0, fail

    // 4. load from an unmapped VA → cause 13
    li      s0, 4
    li      s8, 0
    li      t0, VA_UNMAPPED
    lw      t2, 0(t0)
    li      t5, 13
    bne     s8, t5, fail
    bne     s9, t0, fail

    // 5. U page from S: fault without SUM, ok with SUM
    li      s0, 5
    li      s8, 0
    li      t0, VA_USER
    lw      t2, 0(t0)
    li      t5, 13
    bne     s8, t5, fail
    li      t5, 1 << 18                     // sstatus.SUM
    csrs    sstatus, t5
    li      s8, 0
    li      t1, 0x55AA55AA
    sw      t1, 0(t0)
    lw      t2, 0(t0)
    bne     s8, zero, fail
    bne     t1, t2, fail
    csrc    sstatus, t5

    // 6. A = 0 page faults; setting A in the PTE fixes it without sfence
    li      s0, 6
    li      s8, 0
    li      t0, VA_NOA
    lw      t2, 0(t0)
    li      t5, 13
    bne     s8, t5, fail
    li      t3, PT_DEV
    lw      t4, 12(t3)
    ori     t4, t4, PTE_A
    sw      t4, 12(t3)
    li      s8, 0
    lw      t2, 0(t0)
    bne     s8, zero, fail

    // 7. execute from the X-only page through its VA
    li      s0, 7
    li      s8, 0
    li      t0, VA_EXEC
    li      a0, 0
    jalr    ra, t0, 0
    li      t5, 0x1234
    bne     a0, t5, fail
    bne     s8, zero, fail

    // 8. fetch from a non-executable page → cause 12, stval = VA
    li      s0, 8
    li      s8, 0
    la      s11, 1f
    li      t0, VA_NOX
    jalr    ra, t0, 0
1:  li      t5, 12
    bne     s8, t5, fail
    bne     s9, t0, fail

    li      s0, 0
fail:
    li      t0, MAILBOX
    sw      s0, 0(t0)
1:  j       1b
