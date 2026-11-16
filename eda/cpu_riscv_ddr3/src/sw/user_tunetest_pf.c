// user_tunetest_u plus Linux-like page faults: before each call the U-mode
// loop asks (ecall) an S-mode handler to clear the V bit of the
// tunable_list page and/or the valp ("stack") page, so the function's
// loads / store take a page fault in the middle. The S handler runs from
// DDR3 (like the kernel), saves all registers on a DDR3 stack, sets V
// again, sfence.vma, restores everything and srets. A wrong callback a0
// (or valp value) = state corrupted across the trap.
#include <stdint.h>
#include "uart16550.h"

#define DDR3   0x80000000u
#define ROOT   (DDR3 + 0x00100000u)
#define PT0    (DDR3 + 0x00101000u)   // level-0 table for VA 0x4000_0000..0x403F_FFFF
#define PBASE  (DDR3 + 0x00110000u)   // physical pages for the VA 0x4000_0000 region
#define VBASE  0x40000000u
#define CODE   (VBASE + 0xbb08u)
#define TLIST  (VBASE + 0x19278u)
#define ENTRY  (TLIST + 12u * 112u)
#define VALPG  (VBASE + 0x20000u)
#define VALP   (VALPG + 0xde0u)
#define DUMMY  (VBASE + 0x30000u)     // 8 dummy pages: code `ret` at +0, data at +0x800
#define VAL    0x00020000u

#define PTE_V 0x01u
#define PTE_R 0x02u
#define PTE_W 0x04u
#define PTE_X 0x08u
#define PTE_U 0x10u
#define PTE_A 0x40u
#define PTE_D 0x80u
#define ULEAF (PTE_V | PTE_R | PTE_W | PTE_X | PTE_U | PTE_A | PTE_D)
#define LEAF  (PTE_V | PTE_R | PTE_W | PTE_X | PTE_A | PTE_D)

static void putc_(char c) { uart16550_putc(c); while (!(UART16550_LSR & 0x40u)) { } }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex(uint32_t v) { for (int i = 7; i >= 0; i--) { uint32_t x = (v >> (4 * i)) & 0xF; putc_(x < 10 ? '0' + x : 'a' + x - 10); } }
extern uint32_t _bss_start, _bss_end;
void __attribute__((noreturn)) main(void);
void __attribute__((naked, noreturn, section(".text.init"))) start(void)
{
    asm volatile ("li sp, 0x2000\n addi sp, sp, -4\n la t0, _bss_start\n la t1, _bss_end\n1:\n beq t0, t1, 2f\n sw zero, 0(t0)\n addi t0, t0, 4\n j 1b\n2:\n j main\n");
}

static const uint8_t fn[84] = {
    0x93, 0x07, 0x00, 0x07, 0xb3, 0x07, 0xf5, 0x02, 0x17, 0xd7, 0x00, 0x00, 0x13, 0x07, 0x87, 0x76,
    0x09, 0x48, 0xba, 0x97, 0x94, 0x5b, 0x63, 0x8b, 0x06, 0x03, 0x63, 0x69, 0xd8, 0x02, 0x9d, 0xc6,
    0x03, 0xa8, 0x87, 0x04, 0x83, 0xa8, 0xc7, 0x04, 0x23, 0xa0, 0x05, 0x01, 0x23, 0xa2, 0x15, 0x01,
    0x93, 0x07, 0x00, 0x07, 0x33, 0x05, 0xf5, 0x02, 0xb3, 0x07, 0xa7, 0x00, 0x83, 0xc7, 0x07, 0x05,
    0x89, 0xcb, 0x01, 0xca, 0x13, 0x05, 0x85, 0x04, 0x3a, 0x95, 0x02, 0x86, 0xbc, 0x47, 0x9c, 0xc1,
    0xc5, 0xb7, 0x82, 0x80,
};

volatile uint32_t cb_a0, res_bad[4], res_first, res_trap, res_cause, res_tval, res_epc, saved_sp;

void __attribute__((naked)) cb(void)
{
    asm volatile ("la t0, cb_a0\n sw a0, 0(t0)\n ret\n");
}

extern void mtrap(void);
extern uint8_t strap_begin[], strap_end[];
#define STRAP   0x80200000u
#define KSTACK  0x80300000u
#define SCNT    0x80300100u   // [0] page faults, [1] ecalls, [2] other S traps, [3] last scause
asm(
"    .text\n    .balign 4\n    .globl strap_begin\n    .globl strap_end\n"
"strap_begin:\n"
"    csrrw sp, sscratch, sp\n    addi sp, sp, -128\n"
"    sw x1,4(sp)\n sw x3,12(sp)\n sw x4,16(sp)\n sw x5,20(sp)\n sw x6,24(sp)\n sw x7,28(sp)\n"
"    sw x8,32(sp)\n sw x9,36(sp)\n sw x10,40(sp)\n sw x11,44(sp)\n sw x12,48(sp)\n sw x13,52(sp)\n"
"    sw x14,56(sp)\n sw x15,60(sp)\n sw x16,64(sp)\n sw x17,68(sp)\n sw x18,72(sp)\n sw x19,76(sp)\n"
"    sw x20,80(sp)\n sw x21,84(sp)\n sw x22,88(sp)\n sw x23,92(sp)\n sw x24,96(sp)\n sw x25,100(sp)\n"
"    sw x26,104(sp)\n sw x27,108(sp)\n sw x28,112(sp)\n sw x29,116(sp)\n sw x30,120(sp)\n sw x31,124(sp)\n"
"    csrr t0, sscratch\n sw t0, 8(sp)\n"
"    li s0, 0x80300100\n"
"    csrr t0, scause\n sw t0, 12(s0)\n"
"    li t1, 8\n beq t0, t1, 3f\n"
"    li t1, 13\n beq t0, t1, 2f\n li t1, 15\n beq t0, t1, 2f\n"
"    lw t2, 8(s0)\n addi t2, t2, 1\n sw t2, 8(s0)\n"
"    csrr t0, sepc\n addi t0, t0, 4\n csrw sepc, t0\n j 5f\n"
"2:  lw t2, 0(s0)\n addi t2, t2, 1\n sw t2, 0(s0)\n"
"    csrr t1, stval\n srli t1, t1, 12\n andi t1, t1, 0x3ff\n slli t1, t1, 2\n li t2, 0x80101000\n add t1, t1, t2\n"
"    lw t2, 0(t1)\n ori t2, t2, 1\n sw t2, 0(t1)\n"
"    sfence.vma\n j 5f\n"
"3:  lw t2, 4(s0)\n addi t2, t2, 1\n sw t2, 4(s0)\n"
"    csrr t0, sepc\n addi t0, t0, 4\n csrw sepc, t0\n"
"    lw a6, 64(sp)\n"                     /* user a6 = mask: bit0 data page, bit1 valp page, bit2 exit */
"    andi t0, a6, 4\n beqz t0, 4f\n ecall\n"
"4:  andi t0, a6, 1\n beqz t0, 6f\n li t1, 0x80101064\n lw t2, 0(t1)\n andi t2, t2, -2\n sw t2, 0(t1)\n"
"6:  andi t0, a6, 2\n beqz t0, 7f\n li t1, 0x80101080\n lw t2, 0(t1)\n andi t2, t2, -2\n sw t2, 0(t1)\n"
"7:  sfence.vma\n"
"5:  lw x1,4(sp)\n lw x3,12(sp)\n lw x4,16(sp)\n lw x5,20(sp)\n lw x6,24(sp)\n lw x7,28(sp)\n"
"    lw x8,32(sp)\n lw x9,36(sp)\n lw x10,40(sp)\n lw x11,44(sp)\n lw x12,48(sp)\n lw x13,52(sp)\n"
"    lw x14,56(sp)\n lw x15,60(sp)\n lw x16,64(sp)\n lw x17,68(sp)\n lw x18,72(sp)\n lw x19,76(sp)\n"
"    lw x20,80(sp)\n lw x21,84(sp)\n lw x22,88(sp)\n lw x23,92(sp)\n lw x24,96(sp)\n lw x25,100(sp)\n"
"    lw x26,104(sp)\n lw x27,108(sp)\n lw x28,112(sp)\n lw x29,116(sp)\n lw x30,120(sp)\n lw x31,124(sp)\n"
"    addi sp, sp, 128\n csrrw sp, sscratch, sp\n sret\n"
"strap_end:\n"
);
asm(
"    .text\n    .balign 4\n    .globl mtrap\n"
"mtrap:\n"
"    csrr t0, mcause\n    li t1, 9\n    beq t0, t1, 1f\n"
"    la t2, res_trap\n  lw t3, 0(t2)\n  addi t3, t3, 1\n  sw t3, 0(t2)\n"
"    la t2, res_cause\n sw t0, 0(t2)\n"
"    csrr t0, mtval\n   la t2, res_tval\n sw t0, 0(t2)\n"
"    csrr t0, mepc\n    la t2, res_epc\n  sw t0, 0(t2)\n"
"1:  la t0, test_done_ret\n csrw mepc, t0\n li t0, 0x1800\n csrs mstatus, t0\n"
"    la t0, saved_sp\n lw sp, 0(t0)\n mret\n"
);

// U-mode body
static void __attribute__((noinline)) uloop(uint32_t iters)
{
    for (uint32_t i = 0; i < iters; i++) {
        uint32_t m = i & 3u;
        cb_a0 = 0;
        *(volatile uint32_t *)VALP = 0;
        register uint32_t a6 asm("a6") = m;
        asm volatile ("ecall" : : "r"(a6) : "memory");
        register uint32_t a0 asm("a0") = 12;
        register uint32_t a1 asm("a1") = VALP;
        register uint32_t a2 asm("a2") = (uint32_t)cb;
        register uint32_t a7 asm("a7") = 0x193;
        asm volatile ("jalr ra, %4" : "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a7) : "r"(CODE)
                      : "ra", "t0", "t1", "a3", "a4", "a5", "a6", "memory");
        if (cb_a0 != ENTRY + 72u || *(volatile uint32_t *)VALP != VAL) {
            if (!res_first) res_first = cb_a0 ? cb_a0 : 1;
            res_bad[m]++;
        }
    }
    register uint32_t a6 asm("a6") = 4;
    asm volatile ("ecall" : : "r"(a6) : "memory");
}

static void wr(uint32_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static uint32_t pa_of(uint32_t va) { return PBASE + (va - VBASE); }

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[tunetest_pf] start\r\n");
    for (uint32_t a = ROOT; a < ROOT + 2 * 4096u; a += 4) wr(a, 0);
    wr(ROOT + 0x000 * 4, (0x00000000u >> 12) << 10 | ULEAF);   // program (BSRAM), U
    wr(ROOT + 0x280 * 4, (0xA0000000u >> 12) << 10 | LEAF);    // MMIO, S only
    for (uint32_t i = 0; i < 32; i++)
        wr(ROOT + (0x200 + i) * 4, ((DDR3 + (i << 22)) >> 12) << 10 | LEAF);
    wr(ROOT + 0x100 * 4, (PT0 >> 12) << 10 | PTE_V);
    for (uint32_t p = 0; p < 0x40; p++)                         // 4 KiB pages VA 0x4000_0000 + p*4K
        wr(PT0 + p * 4, (pa_of(VBASE + p * 4096u) >> 12) << 10 | ULEAF);
    // code, data, dummies (written through the identity-mapped physical address)
    for (int i = 0; i < 84; i++) *(volatile uint8_t *)(pa_of(CODE) + i) = fn[i];
    for (int i = 0; i < 28; i++) wr(pa_of(ENTRY) + i * 4, 0);
    wr(pa_of(ENTRY) + 48, 2);
    wr(pa_of(ENTRY) + 72, VAL);
    *(volatile uint8_t *)(pa_of(ENTRY) + 80) = 1;
    for (uint32_t k = 0; k < 8; k++) wr(pa_of(DUMMY + k * 4096u), 0x00008067u);  // ret
    for (uint8_t *p = strap_begin; p < strap_end; p++) *(volatile uint8_t *)(STRAP + (p - strap_begin)) = *p;
    for (int k = 0; k < 4; k++) wr(SCNT + k * 4, 0);
    asm volatile ("fence.i");
    asm volatile ("csrw mtvec, %0" : : "r"(mtrap));
    asm volatile ("csrw medeleg, %0\n csrw mideleg, zero\n csrw mie, zero" : : "r"((1u << 8) | (1u << 12) | (1u << 13) | (1u << 15)));
    asm volatile ("csrw stvec, %0\n csrw sscratch, %1" : : "r"(STRAP), "r"(KSTACK));
    uint32_t satp = (1u << 31) | (ROOT >> 12);
    for (uint32_t round = 0;; round++) {
        for (int k = 0; k < 4; k++) res_bad[k] = 0;
        res_first = res_trap = 0;
        asm volatile ("csrw sscratch, %0" : : "r"(KSTACK));
        asm volatile (
            "la t0, saved_sp\n sw sp, 0(t0)\n"
            "csrw satp, %0\n sfence.vma\n fence.i\n"
            "li t0, 0x1800\n csrc mstatus, t0\n"        // MPP = U
            "csrw mepc, %1\n mv a0, %2\n mret\n"
            ".globl test_done_ret\ntest_done_ret:\n"
            : : "r"(satp), "r"(uloop), "r"(40000u)
            : "t0", "t1", "t2", "t3", "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7", "ra",
              "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "memory");
        asm volatile ("csrw satp, zero\n sfence.vma");
        puts_("[tunetest_pf] round "); puthex(round);
        for (int k = 0; k < 4; k++) { putc_(' '); puthex(res_bad[k]); }
        puts_(" pf="); puthex(*(volatile uint32_t *)SCNT); puts_(" sother="); puthex(*(volatile uint32_t *)(SCNT + 8));
        puts_(" first="); puthex(res_first); puts_(" traps="); puthex(res_trap);
        if (res_trap) { puts_(" cause="); puthex(res_cause); puts_(" tval="); puthex(res_tval); puts_(" epc="); puthex(res_epc); }
        puts_("\r\n");
    }
}
