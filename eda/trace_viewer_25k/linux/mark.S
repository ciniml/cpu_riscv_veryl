// mark <id>: label what Linux on the traced CPU (Tang Primer 20K) is doing, for the
// trace viewer. Executes the illegal instruction 0x5A_<id>_00B (custom-0 opcode, rd = 0,
// id = bits 23:12, 0..MARK_MAX); the trap's tval carries the word to the 25K, whose
// rvt_stats latches it (words 1488 / 1489) and the viewer shows the task name.
// The SIGILL is caught and the program exits with status 0.
// Static, no libc (rv32 Linux syscalls: rt_sigaction 134, exit 93).
#define MARK_MAX 15

    .section .text
    .globl _start
_start:
    lw      a1, 0(sp)               // argc
    li      t0, 0                   // id
    li      t1, 2
    blt     a1, t1, 3f
    lw      a2, 8(sp)               // argv[1]
1:  lbu     t2, 0(a2)
    beqz    t2, 2f
    addi    t2, t2, -48
    li      t3, 10
    mul     t0, t0, t3
    add     t0, t0, t2
    addi    a2, a2, 1
    j       1b
2:  li      t1, MARK_MAX
    bleu    t0, t1, 3f
    li      t0, 0
3:  // sigaction(SIGILL, {handler, flags 0, mask 0}, NULL, 8)
    la      a1, act
    la      t1, handler
    sw      t1, 0(a1)
    li      a0, 4
    li      a2, 0
    li      a3, 8
    li      a7, 134
    ecall
    // jump to marks[id] (one 4-byte illegal instruction each)
    la      t1, marks
    slli    t0, t0, 2
    add     t1, t1, t0
    jr      t1

handler:
    li      a0, 0
    li      a7, 93
    ecall

    .balign 4
marks:
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
    .word   0x5A00000B | (\n << 12)
    .endr

    .section .data
    .balign 4
act:
    .word   0, 0, 0, 0                // sa_handler, sa_flags, sa_mask (64 bit)
