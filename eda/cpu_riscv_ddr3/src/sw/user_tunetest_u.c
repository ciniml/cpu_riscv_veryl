// U-mode + Sv32 version of user_tunetest: glibc's __tunable_get_val
// (84 bytes from ld.so offset 0xbb08) runs in U-mode from a 4 KiB page
// mapped through a level-0 table, with its pc-relative tunable_list on
// another 4 KiB page and valp on a third (the "stack"), as in a Linux
// process. Between calls the loop touches N dummy data pages and calls
// into N dummy code pages (N = 0..7) to evict ITLB / DTLB entries so the
// function's fetches and loads/stores need page-table walks; fence.i is
// issued from M-mode is not possible here, so the I-cache is cold only
// through aliasing code pages. A wrong callback a0 = corrupted id.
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

volatile uint32_t cb_a0, res_bad[8], res_first, res_trap, res_cause, res_tval, res_epc, saved_sp;

void __attribute__((naked)) cb(void)
{
    asm volatile ("la t0, cb_a0\n sw a0, 0(t0)\n ret\n");
}

extern void mtrap(void);
asm(
"    .text\n    .balign 4\n    .globl mtrap\n"
"mtrap:\n"
"    csrr t0, mcause\n    li t1, 8\n    beq t0, t1, 1f\n"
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
        uint32_t n = i & 7u, v = (i >> 3) & 7u;
        for (uint32_t k = 0; k < n; k++) {
            uint32_t pg = DUMMY + ((k + v) & 7u) * 4096u;
            (void)*(volatile uint32_t *)(pg + 0x800u);
            asm volatile ("jalr ra, %0" : : "r"(pg) : "ra");
        }
        cb_a0 = 0;
        *(volatile uint32_t *)VALP = 0;
        register uint32_t a0 asm("a0") = 12;
        register uint32_t a1 asm("a1") = VALP;
        register uint32_t a2 asm("a2") = (uint32_t)cb;
        register uint32_t a7 asm("a7") = 0x193;
        asm volatile ("jalr ra, %4" : "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a7) : "r"(CODE)
                      : "ra", "t0", "t1", "a3", "a4", "a5", "a6", "memory");
        if (cb_a0 != ENTRY + 72u || *(volatile uint32_t *)VALP != VAL) {
            if (!res_first) res_first = cb_a0 ? cb_a0 : 1;
            res_bad[n]++;
        }
    }
    asm volatile ("ecall");
}

static void wr(uint32_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static uint32_t pa_of(uint32_t va) { return PBASE + (va - VBASE); }

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[tunetest_u] start\r\n");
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
    asm volatile ("fence.i");
    asm volatile ("csrw mtvec, %0" : : "r"(mtrap));
    asm volatile ("csrw medeleg, zero\n csrw mideleg, zero\n csrw mie, zero");
    uint32_t satp = (1u << 31) | (ROOT >> 12);
    for (uint32_t round = 0;; round++) {
        for (int k = 0; k < 8; k++) res_bad[k] = 0;
        res_first = res_trap = 0;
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
        puts_("[tunetest_u] round "); puthex(round);
        for (int k = 0; k < 8; k++) { putc_(' '); puthex(res_bad[k]); }
        puts_(" first="); puthex(res_first); puts_(" traps="); puthex(res_trap);
        if (res_trap) { puts_(" cause="); puthex(res_cause); puts_(" tval="); puthex(res_tval); puts_(" epc="); puthex(res_epc); }
        puts_("\r\n");
    }
}
