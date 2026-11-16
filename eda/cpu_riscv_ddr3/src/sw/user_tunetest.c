// Replays glibc's __tunable_get_val (the exact 84 bytes from ld.so,
// offset 0xbb08) from DDR3, as Linux on the Primer 20K crashed inside
// it with a corrupted a0 (the tunable id) at the second `mul a0,a0,a5`.
// The code is copied to DDR3 at the same page offset with its data
// (tunable_list, pc-relative) at the same relative position, and called
// like ptmalloc_init does (a0 = 12, a1 = valp on a DDR3 "stack",
// a2 = callback). The callback receives &tunable_list[12].val; a wrong
// pointer means the id was corrupted. Variants per iteration: I-cache
// cold (fence.i) or warm, D-cache line of the entry evicted or not.
#include <stdint.h>
#include "uart16550.h"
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

#define BASE   0x80405000u
#define CODE   (BASE + 0xbb08u)
#define TLIST  (BASE + 0x19278u)
#define ENTRY  (TLIST + 12u * 112u)
#define VALP   0x80600de0u
#define VAL    0x00020000u

volatile uint32_t cb_a0, cb_calls;
// Callback (tail-called through `jr a2`): record a0 and return to caller.
void __attribute__((naked)) cb(void)
{
    asm volatile ("la t0, cb_a0\n sw a0, 0(t0)\n la t0, cb_calls\n lw t1, 0(t0)\n addi t1, t1, 1\n sw t1, 0(t0)\n ret\n");
}

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[tunetest] start\r\n");
    volatile uint8_t *c = (volatile uint8_t *)CODE;
    for (int i = 0; i < 84; i++) c[i] = fn[i];
    volatile uint32_t *e = (volatile uint32_t *)ENTRY;
    for (int i = 0; i < 28; i++) e[i] = 0;
    e[48 / 4] = 2;                  // type SIZE_T
    e[72 / 4] = VAL;                // val (lo)
    e[76 / 4] = 0;
    *(volatile uint8_t *)(ENTRY + 80) = 1;  // initialized
    asm volatile ("fence.i");

    for (uint32_t round = 0;; round++) {
        uint32_t bad[4] = {0, 0, 0, 0}, firstv = 0;
        for (uint32_t i = 0; i < 40000; i++) {
            uint32_t v = i & 3u;
            if (v & 1u) asm volatile ("fence.i");
            if (v & 2u) {   // evict the entry's D-cache lines (4 KiB direct-mapped)
                volatile uint32_t *x = (volatile uint32_t *)(ENTRY + 4096u + ((i >> 2) & 3u) * 4096u);
                (void)x[0]; (void)x[12]; (void)x[18]; (void)x[20];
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
                if (!bad[0] && !bad[1] && !bad[2] && !bad[3]) firstv = cb_a0;
                bad[v]++;
            }
        }
        puts_("[tunetest] round "); puthex(round);
        for (int v = 0; v < 4; v++) { puts_(" bad"); putc_('0' + v); putc_('='); puthex(bad[v]); }
        puts_(" first="); puthex(firstv); puts_(" calls="); puthex(cb_calls); puts_("\r\n");
    }
}
