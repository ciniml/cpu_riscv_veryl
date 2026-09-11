// MMU self-test for the Tang Primer 20K (UART-window program, runs from
// the bootrom BSRAM; page tables and test pages live in DDR3).
//
// Two Sv32 address spaces (root1, root2) map the same virtual page VA_X to
// two different physical pages P1 / P2 whose code returns 1 / 2 in a0.
// Everything else (this program at 0x0000_0000, DDR3, UART) is mapped
// identically in both. In S-mode the test switches satp back and forth
// N times and, after each switch, calls VA_X and checks the returned
// value; the ITLB/DTLB are primed with the *old* translations right
// before each switch, so a stale entry surviving the switch shows up as
// the wrong value. A data-side check loads the first word of the page
// through a second virtual page mapped the same way. Results per round
// (mismatches / iterations, unexpected traps) are printed on the UART.
#include <stdint.h>
#include "uart16550.h"

#define DDR3        0x80000000u
#define ROOT1       (DDR3 + 0x00100000u)
#define ROOT2       (DDR3 + 0x00101000u)
#define PT_CODE1    (DDR3 + 0x00102000u)   // level-0 table for VA_X's 4 MiB region, space 1
#define PT_CODE2    (DDR3 + 0x00103000u)   // ... space 2
#define P1          (DDR3 + 0x00104000u)   // code page: li a0,1; ret
#define P2          (DDR3 + 0x00105000u)   // code page: li a0,2; ret
#define VA_X        0x40000000u            // test virtual page (VPN1 = 0x100, VPN0 = 0)
#define VA_D        0x40001000u            // data test page (VPN0 = 1), same physical pages

#define PTE_V 0x01u
#define PTE_R 0x02u
#define PTE_W 0x04u
#define PTE_X 0x08u
#define PTE_A 0x40u
#define PTE_D 0x80u
#define LEAF  (PTE_V | PTE_R | PTE_W | PTE_X | PTE_A | PTE_D)

static void putc_(char c) { uart16550_putc(c); while (!(UART16550_LSR & 0x40u)) { } }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex(uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0; i--) {
        uint32_t d = (v >> (4 * i)) & 0xF;
        putc_(d < 10 ? '0' + d : 'a' + d - 10);
    }
}

extern uint32_t _bss_start, _bss_end;
void __attribute__((noreturn)) main(void);
void __attribute__((naked, noreturn, section(".text.init"))) start(void)
{
    asm volatile (
        "li   sp, 0x2000\n"
        "addi sp, sp, -4\n"
        "la   t0, _bss_start\n"
        "la   t1, _bss_end\n"
        "1:\n"
        "  beq  t0, t1, 2f\n"
        "  sw   zero, 0(t0)\n"
        "  addi t0, t0, 4\n"
        "  j    1b\n"
        "2:\n"
        "j main\n"
    );
}

// results written by the S-mode loop (identity-mapped BSRAM)
volatile uint32_t res_iters, res_bad1, res_bad2, res_badd, res_trap, res_cause, res_tval, res_epc;

// M-mode trap handler and the S-mode test loop (assembly, see the top comment)
extern void smode_loop(void);
extern void mtrap(void);
asm(
"    .text\n"
"    .balign 4\n"
"    .globl mtrap\n"
"mtrap:\n"                           // M-mode trap: ecall from S ends the test; anything else = failure
"    csrr t0, mcause\n"
"    li   t1, 9\n"
"    beq  t0, t1, 1f\n"
"    la   t2, res_trap\n    lw t3, 0(t2)\n    addi t3, t3, 1\n    sw t3, 0(t2)\n"
"    la   t2, res_cause\n   sw t0, 0(t2)\n"
"    csrr t0, mtval\n     la t2, res_tval\n    sw t0, 0(t2)\n"
"    csrr t0, mepc\n      la t2, res_epc\n     sw t0, 0(t2)\n"
"1:  la   t0, test_done_ret\n"
"    csrw mepc, t0\n"
"    li   t0, 0x1800\n"              // MPP = M
"    csrs mstatus, t0\n"
"    mret\n"
"    .globl smode_loop\n"
"smode_loop:\n"                      // S-mode, satp = root1 (s0). s2 = N. PTE for VA_X lives at PT_CODE1[0] = s9
"    li   s3, 0\n    li s4, 0\n    li s5, 0\n    li s6, 0\n"
"    li   s7, 0x40000000\n"          // VA_X
"    li   s9, 0x80102000\n"          // &PT_CODE1[0] (identity mapped)
"    li   s10, 0x80104000\n"         // P1
"    li   s11, 0x80105000\n"         // P2
"2:\n"
"    # (a) sfence.vma: PTE -> P1, touch VA_X (expect 1), PTE -> P2, sfence.vma, touch VA_X (expect 2)\n"
"    srli t0, s10, 12\n    slli t0, t0, 10\n    ori t0, t0, 0xcf\n    sw t0, 0(s9)\n    sfence.vma\n"
"    jalr ra, s7, 0\n"
"    srli t0, s11, 12\n    slli t0, t0, 10\n    ori t0, t0, 0xcf\n    sw t0, 0(s9)\n    sfence.vma\n"
"    jalr ra, s7, 0\n    li t0, 2\n    beq a0, t0, 3f\n    addi s3, s3, 1\n"
"3:  # (b) csrw satp (same root): PTE -> P1, satp write, touch (expect 1), PTE -> P2, satp write, touch (expect 2)\n"
"    srli t0, s10, 12\n    slli t0, t0, 10\n    ori t0, t0, 0xcf\n    sw t0, 0(s9)\n    csrw satp, s0\n"
"    jalr ra, s7, 0\n"
"    srli t0, s11, 12\n    slli t0, t0, 10\n    ori t0, t0, 0xcf\n    sw t0, 0(s9)\n    csrw satp, s0\n"
"    jalr ra, s7, 0\n    li t0, 2\n    beq a0, t0, 4f\n    addi s4, s4, 1\n"
"4:  # (c) control: PTE -> P1, sfence, touch; PTE -> P2, NO flush, touch (expect stale 1 = TLB caching works)\n"
"    srli t0, s10, 12\n    slli t0, t0, 10\n    ori t0, t0, 0xcf\n    sw t0, 0(s9)\n    sfence.vma\n"
"    jalr ra, s7, 0\n"
"    srli t0, s11, 12\n    slli t0, t0, 10\n    ori t0, t0, 0xcf\n    sw t0, 0(s9)\n"
"    jalr ra, s7, 0\n    li t0, 1\n    beq a0, t0, 5f\n    addi s5, s5, 1\n"
"5:  addi s6, s6, 1\n    bne s6, s2, 2b\n"
"    la   t0, res_iters\n   sw s6, 0(t0)\n"
"    la   t0, res_bad1\n    sw s3, 0(t0)\n"                       // (a) sfence failures
"    la   t0, res_bad2\n    sw s4, 0(t0)\n"                       // (b) satp-write failures
"    la   t0, res_badd\n    sw s5, 0(t0)\n"                       // (c) control: no-flush should keep the stale entry
"    ecall\n"
);

static void wr(uint32_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

static void build_tables(void)
{
    for (uint32_t a = ROOT1; a < ROOT1 + 4 * 4096u; a += 4) wr(a, 0);
    for (uint32_t root = ROOT1; root <= ROOT2; root += 0x1000u) {
        wr(root + 0x000 * 4, (0x00000000u >> 12) << 10 | LEAF);             // VA 0x0000_0000 megapage -> PA 0 (program)
        wr(root + 0x280 * 4, (0xA0000000u >> 12) << 10 | LEAF);             // VA 0xA000_0000 megapage (UART etc.)
        for (uint32_t i = 0; i < 32; i++)                                     // DDR3 128 MiB identity
            wr(root + (0x200 + i) * 4, ((0x80000000u + (i << 22)) >> 12) << 10 | LEAF);
    }
    wr(ROOT1 + 0x100 * 4, (PT_CODE1 >> 12) << 10 | PTE_V);                  // VA 0x4000_0000 region -> table 1
    wr(ROOT2 + 0x100 * 4, (PT_CODE2 >> 12) << 10 | PTE_V);                  // ... table 2
    wr(PT_CODE1 + 0 * 4, (P1 >> 12) << 10 | LEAF);                          // VA_X -> P1
    wr(PT_CODE2 + 0 * 4, (P2 >> 12) << 10 | LEAF);                          // VA_X -> P2
    wr(PT_CODE1 + 1 * 4, (P1 >> 12) << 10 | LEAF);                          // VA_D -> P1
    wr(PT_CODE2 + 1 * 4, (P2 >> 12) << 10 | LEAF);                          // VA_D -> P2
    wr(P1 + 0, 0x00100513u); wr(P1 + 4, 0x00008067u);                       // li a0,1 ; ret
    wr(P2 + 0, 0x00200513u); wr(P2 + 4, 0x00008067u);                       // li a0,2 ; ret
}

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[flushtest] building tables\r\n");
    build_tables();
    asm volatile ("fence.i");
    asm volatile ("csrw mtvec, %0" : : "r"(mtrap));
    asm volatile ("csrw medeleg, zero");
    asm volatile ("csrw mideleg, zero");
    asm volatile ("csrw mie, zero");
    for (uint32_t round = 1; round <= 4; round++) {
        uint32_t n = 5000;
        res_iters = res_bad1 = res_bad2 = res_badd = res_trap = 0;
        uint32_t root1 = (1u << 31) | (ROOT1 >> 12), root2 = (1u << 31) | (ROOT2 >> 12);
        // enter S-mode at smode_loop with satp = root1; mtrap brings us back to test_done_ret
        asm volatile (
            "csrw satp, %0\n"
            "sfence.vma\n"
            "li   t0, 0x1800\n"
            "csrc mstatus, t0\n"
            "li   t0, 0x0800\n"           // MPP = S
            "csrs mstatus, t0\n"
            "la   t0, smode_loop\n"
            "csrw mepc, t0\n"
            "mv   s0, %0\n"
            "mv   s1, %1\n"
            "mv   s2, %2\n"
            "mret\n"
            ".globl test_done_ret\n"
            "test_done_ret:\n"
            : : "r"(root1), "r"(root2), "r"(n) : "t0", "t1", "t2", "t3", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "a0", "ra", "memory");
        asm volatile ("csrw satp, zero\n sfence.vma");
        puts_("[flushtest] round "); puthex(round, 2); puts_(" iters="); puthex(res_iters, 8);
        puts_(" sfence_fail="); puthex(res_bad1, 8); puts_(" satpwr_fail="); puthex(res_bad2, 8);
        puts_(" noflush_fresh="); puthex(res_badd, 8); puts_(" traps="); puthex(res_trap, 4);
        if (res_trap) { puts_(" cause="); puthex(res_cause, 8); puts_(" tval="); puthex(res_tval, 8); puts_(" epc="); puthex(res_epc, 8); }
        puts_("\r\n");
    }
    puts_("[flushtest] END\r\n");
    for (;;) { }
}
