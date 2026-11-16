// Asynchronous-interrupt state-integrity test (bare metal, UART window).
// Linux on the Primer 20K corrupts a register that the running code never
// writes (glibc __tunable_get_val: a0 between two `mul`s), and the
// bare-metal replays with only synchronous traps all pass. This test
// takes CLINT timer interrupts at random short intervals while a
// foreground loop runs DDR3 load misses, mul/divu and store/load-back,
// with 14 "idle" registers (s0..s11, a1, a2) that it never writes and
// checks every iteration. The M-mode handler saves all registers on a
// DDR3 stack, overwrites them with garbage, re-arms mtimecmp and restores
// everything (as a kernel entry/exit does). The foreground runs in M-mode
// (MIE) on even rounds and in U-mode on odd rounds.
// Error codes: 0..13 idle register s0..s11/a1/a2, 100 load value,
// 101 store/load-back, 102 divu/remu identity.
#include <stdint.h>
#include "uart16550.h"

#define DATA   0x80400000u   // 64 KiB, word = addr ^ KEY
#define SCR    0x80410000u   // 4 KiB store/load-back scratch
#define HSTK   0x80300000u   // handler stack top (DDR3)
#define KEY    0x5a5a1234u
#define CLINT_MTIMECMP 0x02004000u
#define CLINT_MTIME    0x0200BFF8u

static void putc_(char c) { uart16550_putc(c); while (!(UART16550_LSR & 0x40u)) { } }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex(uint32_t v) { for (int i = 7; i >= 0; i--) { uint32_t x = (v >> (4 * i)) & 0xF; putc_(x < 10 ? '0' + x : 'a' + x - 10); } }
extern uint32_t _bss_start, _bss_end;
void __attribute__((noreturn)) main(void);
void __attribute__((naked, noreturn, section(".text.init"))) start(void)
{
    asm volatile ("li sp, 0x2000\n addi sp, sp, -4\n la t0, _bss_start\n la t1, _bss_end\n1:\n beq t0, t1, 2f\n sw zero, 0(t0)\n addi t0, t0, 4\n j 1b\n2:\n j main\n");
}

volatile uint32_t h_cnt, h_lfsr = 0xACE1u, h_other, h_cause, h_epc, saved_sp;
volatile uint32_t e_cnt, e_code, e_val, e_exp, e_it, e_epc;

extern void mtrap(void);
extern uint32_t fg(uint32_t iters);
extern void fg_u(void);
extern void u_run(uint32_t iters);

asm(
"    .text\n"
"    .macro CONST reg, idx\n"
"    li \\reg, ((0x9e3779b9 * (\\idx + 1)) & 0xffffffff)\n"
"    .endm\n"
"    .macro CHK reg, idx\n"
"    mv t4, \\reg\n    CONST t5, \\idx\n    li t6, \\idx\n    bne t4, t5, fg_err\n"
"    .endm\n"
"    .macro INITALL\n"
"    CONST s0,0\n CONST s1,1\n CONST s2,2\n CONST s3,3\n CONST s4,4\n CONST s5,5\n CONST s6,6\n"
"    CONST s7,7\n CONST s8,8\n CONST s9,9\n CONST s10,10\n CONST s11,11\n CONST a1,12\n CONST a2,13\n"
"    li a7, 0x5a5a1234\n"
"    .endm\n"

// ---- M-mode trap handler ----
"    .balign 4\n    .globl mtrap\n"
"mtrap:\n"
"    csrrw sp, mscratch, sp\n"
"    addi sp, sp, -128\n"
"    sw x1,4(sp)\n sw x3,12(sp)\n sw x4,16(sp)\n sw x5,20(sp)\n sw x6,24(sp)\n sw x7,28(sp)\n"
"    sw x8,32(sp)\n sw x9,36(sp)\n sw x10,40(sp)\n sw x11,44(sp)\n sw x12,48(sp)\n sw x13,52(sp)\n"
"    sw x14,56(sp)\n sw x15,60(sp)\n sw x16,64(sp)\n sw x17,68(sp)\n sw x18,72(sp)\n sw x19,76(sp)\n"
"    sw x20,80(sp)\n sw x21,84(sp)\n sw x22,88(sp)\n sw x23,92(sp)\n sw x24,96(sp)\n sw x25,100(sp)\n"
"    sw x26,104(sp)\n sw x27,108(sp)\n sw x28,112(sp)\n sw x29,116(sp)\n sw x30,120(sp)\n sw x31,124(sp)\n"
"    csrr t0, mcause\n"
"    bgez t0, mtrap_sync\n"
// clobber everything but sp/t0 (as a kernel would use them)
"    lui x1,0xdead1\n lui x3,0xdead3\n lui x4,0xdead4\n lui x6,0xdead6\n lui x7,0xdead7\n"
"    lui x8,0xdead8\n lui x9,0xdead9\n lui x10,0xdeada\n lui x11,0xdeadb\n lui x12,0xdeadc\n"
"    lui x13,0xdeadd\n lui x14,0xdeade\n lui x15,0xdeadf\n lui x16,0xbeef0\n lui x17,0xbeef1\n"
"    lui x18,0xbeef2\n lui x19,0xbeef3\n lui x20,0xbeef4\n lui x21,0xbeef5\n lui x22,0xbeef6\n"
"    lui x23,0xbeef7\n lui x24,0xbeef8\n lui x25,0xbeef9\n lui x26,0xbeefa\n lui x27,0xbeefb\n"
"    lui x28,0xbeefc\n lui x29,0xbeefd\n lui x30,0xbeefe\n lui x31,0xbeeff\n"
"    la t1, h_cnt\n lw t2, 0(t1)\n addi t2, t2, 1\n sw t2, 0(t1)\n"
// lfsr = (lfsr >> 1) ^ (-(lfsr & 1) & 0xB400)
"    la t1, h_lfsr\n lw t2, 0(t1)\n andi t3, t2, 1\n neg t3, t3\n li t4, 0xB400\n and t3, t3, t4\n"
"    srli t2, t2, 1\n xor t2, t2, t3\n sw t2, 0(t1)\n"
"    andi t2, t2, 1023\n addi t2, t2, 400\n"
"    li t1, 0x0200BFF8\n lw t3, 0(t1)\n lw t4, 4(t1)\n"            // mtime lo/hi
"    add t5, t3, t2\n sltu t6, t5, t3\n add t4, t4, t6\n"
"    li t1, 0x02004000\n li t6, -1\n sw t6, 4(t1)\n sw t5, 0(t1)\n sw t4, 4(t1)\n"
"    j mtrap_ret\n"
"mtrap_sync:\n"
"    li t1, 8\n beq t0, t1, mtrap_exit\n"
"    la t1, h_other\n lw t2, 0(t1)\n addi t2, t2, 1\n sw t2, 0(t1)\n"
"    la t1, h_cause\n sw t0, 0(t1)\n csrr t2, mepc\n la t1, h_epc\n sw t2, 0(t1)\n"
"mtrap_exit:\n"                                                      // U-mode ecall or fault: end the round
"    li t0, 0x80\n csrc mie, t0\n"
"    la t0, test_done_ret\n csrw mepc, t0\n li t0, 0x1800\n csrs mstatus, t0\n li t0, 0x80\n csrc mstatus, t0\n"
"    li t0, 0x80300000\n csrw mscratch, t0\n la t0, saved_sp\n lw sp, 0(t0)\n mret\n"
"mtrap_ret:\n"
"    lw x1,4(sp)\n lw x3,12(sp)\n lw x4,16(sp)\n lw x5,20(sp)\n lw x6,24(sp)\n lw x7,28(sp)\n"
"    lw x8,32(sp)\n lw x9,36(sp)\n lw x10,40(sp)\n lw x11,44(sp)\n lw x12,48(sp)\n lw x13,52(sp)\n"
"    lw x14,56(sp)\n lw x15,60(sp)\n lw x16,64(sp)\n lw x17,68(sp)\n lw x18,72(sp)\n lw x19,76(sp)\n"
"    lw x20,80(sp)\n lw x21,84(sp)\n lw x22,88(sp)\n lw x23,92(sp)\n lw x24,96(sp)\n lw x25,100(sp)\n"
"    lw x26,104(sp)\n lw x27,108(sp)\n lw x28,112(sp)\n lw x29,116(sp)\n lw x30,120(sp)\n lw x31,124(sp)\n"
"    addi sp, sp, 128\n"
"    csrrw sp, mscratch, sp\n"
"    mret\n"

// ---- foreground: a0 = iterations ----
"    .balign 4\n    .globl fg\n"
"fg:\n"
"    addi sp, sp, -64\n"
"    sw ra,0(sp)\n sw s0,4(sp)\n sw s1,8(sp)\n sw s2,12(sp)\n sw s3,16(sp)\n sw s4,20(sp)\n sw s5,24(sp)\n"
"    sw s6,28(sp)\n sw s7,32(sp)\n sw s8,36(sp)\n sw s9,40(sp)\n sw s10,44(sp)\n sw s11,48(sp)\n"
"    mv a3, a0\n li a4, 0\n li a5, 0x80400000\n li a6, 0x80410000\n"
"    INITALL\n"
"fg_loop:\n"
"    li t3, 4112\n mul t3, a4, t3\n li t4, 0xFFFC\n and t3, t3, t4\n add t0, a5, t3\n"
"    lw t1, 0(t0)\n xor t2, t0, a7\n"
"    mv t4, t1\n mv t5, t2\n li t6, 100\n bne t4, t5, fg_err\n"
"    mul t3, t1, s0\n"
"    andi t4, a4, 1023\n slli t4, t4, 2\n add t4, a6, t4\n"
"    sw t3, 0(t4)\n lw t5, 0(t4)\n mv t4, t3\n li t6, 101\n bne t4, t5, fg_err\n"
"    divu t3, t1, s1\n remu t5, t1, s1\n mul t4, t3, s1\n add t4, t4, t5\n mv t5, t1\n li t6, 102\n bne t4, t5, fg_err\n"
"    CHK s0,0\n CHK s1,1\n CHK s2,2\n CHK s3,3\n CHK s4,4\n CHK s5,5\n CHK s6,6\n"
"    CHK s7,7\n CHK s8,8\n CHK s9,9\n CHK s10,10\n CHK s11,11\n CHK a1,12\n CHK a2,13\n"
"fg_next:\n"
"    addi a4, a4, 1\n"
"    bne a4, a3, fg_loop\n"
"    lw ra,0(sp)\n lw s0,4(sp)\n lw s1,8(sp)\n lw s2,12(sp)\n lw s3,16(sp)\n lw s4,20(sp)\n lw s5,24(sp)\n"
"    lw s6,28(sp)\n lw s7,32(sp)\n lw s8,36(sp)\n lw s9,40(sp)\n lw s10,44(sp)\n lw s11,48(sp)\n"
"    addi sp, sp, 64\n"
"    ret\n"
"fg_err:\n"                                                           // t6 = code, t4 = got, t5 = expected
"    la t0, e_cnt\n lw t1, 0(t0)\n addi t2, t1, 1\n sw t2, 0(t0)\n"
"    bnez t1, 1f\n"
"    la t0, e_code\n sw t6, 0(t0)\n la t0, e_val\n sw t4, 0(t0)\n la t0, e_exp\n sw t5, 0(t0)\n la t0, e_it\n sw a4, 0(t0)\n"
"1:  INITALL\n"
"    j fg_next\n"

"    .balign 4\n    .globl fg_u\n"
"fg_u:\n"
"    call fg\n"
"    ecall\n"
"2:  j 2b\n"
// u_run(a0 = iters): run fg in U-mode; the handler returns to test_done_ret
"    .balign 4\n    .globl u_run\n"
"u_run:\n"
"    addi sp, sp, -64\n"
"    sw ra,0(sp)\n sw s0,4(sp)\n sw s1,8(sp)\n sw s2,12(sp)\n sw s3,16(sp)\n sw s4,20(sp)\n sw s5,24(sp)\n"
"    sw s6,28(sp)\n sw s7,32(sp)\n sw s8,36(sp)\n sw s9,40(sp)\n sw s10,44(sp)\n sw s11,48(sp)\n sw gp,52(sp)\n sw tp,56(sp)\n"
"    la t0, saved_sp\n sw sp, 0(t0)\n"
"    li t0, 0x80\n csrs mie, t0\n"
"    li t0, 0x1800\n csrc mstatus, t0\n"
"    la t0, fg_u\n csrw mepc, t0\n mret\n"
"    .globl test_done_ret\n"
"test_done_ret:\n"
"    lw ra,0(sp)\n lw s0,4(sp)\n lw s1,8(sp)\n lw s2,12(sp)\n lw s3,16(sp)\n lw s4,20(sp)\n lw s5,24(sp)\n"
"    lw s6,28(sp)\n lw s7,32(sp)\n lw s8,36(sp)\n lw s9,40(sp)\n lw s10,44(sp)\n lw s11,48(sp)\n lw gp,52(sp)\n lw tp,56(sp)\n"
"    addi sp, sp, 64\n"
"    ret\n"
);

static void arm_timer(void)
{
    volatile uint32_t *cmp = (volatile uint32_t *)CLINT_MTIMECMP;
    volatile uint32_t *mt = (volatile uint32_t *)CLINT_MTIME;
    uint32_t lo = mt[0], hi = mt[1], n = lo + 1000u;
    cmp[1] = 0xFFFFFFFFu; cmp[0] = n; cmp[1] = hi + (n < lo);
}

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[irqtest] start\r\n");
    for (uint32_t a = DATA; a < DATA + 0x10000u; a += 4) *(volatile uint32_t *)a = a ^ KEY;
    asm volatile ("csrw mtvec, %0\n csrw mscratch, %1" : : "r"(mtrap), "r"(HSTK));
    asm volatile ("csrw mideleg, zero\n csrw medeleg, zero\n csrw satp, zero");
    const uint32_t iters = 100000u;
    for (uint32_t round = 0;; round++) {
        e_cnt = 0; h_cnt = 0; h_other = 0;
        int umode = round & 1;
        arm_timer();
        if (!umode) {
            asm volatile ("li t0, 0x80\n csrs mie, t0\n csrsi mstatus, 8" ::: "t0");
            fg(iters);
            asm volatile ("csrci mstatus, 8\n li t0, 0x80\n csrc mie, t0" ::: "t0");
        } else {
            u_run(iters);
        }
        puts_("[irqtest] round "); puthex(round); puts_(umode ? " U" : " M");
        puts_(" irqs="); puthex(h_cnt); puts_(" errs="); puthex(e_cnt);
        if (e_cnt) { puts_(" code="); puthex(e_code); puts_(" got="); puthex(e_val); puts_(" exp="); puthex(e_exp); puts_(" it="); puthex(e_it); }
        if (h_other) { puts_(" traps="); puthex(h_other); puts_(" cause="); puthex(h_cause); puts_(" epc="); puthex(h_epc); }
        puts_("\r\n");
    }
}
