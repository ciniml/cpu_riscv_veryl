// Directed test: a page-table walk in flight across a satp write must not
// install a translation of the old address space (src/mmu.veryl walker
// abort on flush). Runs on SimTop (memory at 0x8000_0000, 64 KiB).
//
// Two root tables map the code region identically except page 2
// (VA 0x8000_2000): root1 -> P1 (reports 1 = FAIL), root2 -> P2
// (reports 0 = PASS). Running in S-mode under root1, the last instruction
// of page 1 (VA 0x8000_1FFC) is `csrw satp, root2`. The fetch unit has
// already requested the next sequential word, VA 0x8000_2000, whose ITLB
// walk (under root1!) is in flight when the CSR write commits and
// flushes the TLBs. Without the walker abort, that walk completes after
// the flush and installs VA 0x8000_2000 -> P1 into the new address
// space, so the refetch executes P1's code: mailbox <- 1. With the abort
// the refetch walks again under root2 and executes P2: mailbox <- 0.
//
// Physical layout:
//   0x8000_0000  page 0: this code (setup, S-mode entry)
//   0x8000_1000  page 1: mailbox word at +4, trigger stub at +0xFF4
//   0x8000_4000  ROOT1     0x8000_5000  ROOT2
//   0x8000_6000  PT1 (identity, page 2 -> P1)
//   0x8000_7000  PT2 (identity, page 2 -> P2)
//   0x8000_8000  P1 code     0x8000_9000  P2 code
// Result: mailbox word 0x8000_1004 (identity in both roots) <- 0 pass,
// 1 = stale translation used, 2 = trap taken.

#define MAILBOX  0x80001004
#define ROOT1    0x80004000
#define ROOT2    0x80005000
#define PT1      0x80006000
#define PT2      0x80007000
#define P1       0x80008000
#define P2       0x80009000

#define PTE_V 0x01
#define PTE_R 0x02
#define PTE_W 0x04
#define PTE_X 0x08
#define PTE_A 0x40
#define PTE_D 0x80
#define LEAF_RWX (PTE_V | PTE_R | PTE_W | PTE_X | PTE_A | PTE_D)

    .option norvc
    .text
    .globl _start
_start:
    j       main
    .align 2
// Any trap in S-mode is a failure (2).
strap:
    li      t0, MAILBOX
    li      t1, 2
    sw      t1, 0(t0)
1:  j       1b

// Code copied into P1 / P2: report and spin.
p1_stub:
    li      t0, MAILBOX
    li      t1, 1
    sw      t1, 0(t0)
1:  j       1b
p1_stub_end:
p2_stub:
    li      t0, MAILBOX
    li      t1, 0
    sw      t1, 0(t0)
1:  j       1b
p2_stub_end:

// Fill a level-0 table at a0 with 16 identity leaves for
// 0x8000_0000..0x8000_FFFF, then point page 2 at a1.
fill_pt:
    mv      t0, a0
    li      t2, 0
    li      t1, (0x80000000 >> 12) << 10 | LEAF_RWX
1:  sw      t1, 0(t0)
    addi    t0, t0, 4
    addi    t1, t1, 1 << 10
    addi    t2, t2, 1
    li      t3, 16
    bltu    t2, t3, 1b
    srli    t1, a1, 12
    slli    t1, t1, 10
    ori     t1, t1, LEAF_RWX
    sw      t1, 8(a0)                    // page 2 -> a1
    ret

copy_stub:                               // a0 = src, a1 = end, a2 = dst
1:  lw      t3, 0(a0)
    sw      t3, 0(a2)
    addi    a0, a0, 4
    addi    a2, a2, 4
    bltu    a0, a1, 1b
    ret

main:
    li      a0, PT1
    li      a1, P1
    jal     fill_pt
    li      a0, PT2
    li      a1, P2
    jal     fill_pt
    li      t0, ROOT1 + 0x200 * 4
    li      t1, (PT1 >> 12) << 10 | PTE_V
    sw      t1, 0(t0)
    li      t0, ROOT2 + 0x200 * 4
    li      t1, (PT2 >> 12) << 10 | PTE_V
    sw      t1, 0(t0)
    la      a0, p1_stub
    la      a1, p1_stub_end
    li      a2, P1
    jal     copy_stub
    la      a0, p2_stub
    la      a1, p2_stub_end
    li      a2, P2
    jal     copy_stub
    fence.i

    // delegate everything to S, enter S-mode under root1
    la      t0, strap
    csrw    stvec, t0
    li      t0, 0xFFFF
    csrw    medeleg, t0
    li      t0, (1 << 31) | (ROOT1 >> 12)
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
    // Prepare the new satp value, then jump to the trigger stub at the
    // end of page 1 so the fetch unit runs sequentially into page 2.
    li      t0, (1 << 31) | (ROOT2 >> 12)
    li      t1, 0x80001FF8
    jr      t1

    // ---- page 1, tail: the trigger (0x8000_1FF8..0x8000_1FFF) ----
    .org    0x1FF8
    nop
    csrw    satp, t0                        // last word of page 1 (0x8000_1FFC)
    // 0x8000_2000: page 2 = P1 or P2 depending on the translation used
