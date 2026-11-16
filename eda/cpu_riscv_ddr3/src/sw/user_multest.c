// M-extension multiplier self-test (M-mode, bare metal, UART window).
// Linux on the Primer 20K crashed in glibc __tunable_get_val with a
// `li a5,112; mul a0,a0,a5` result that is not a multiple of 7, right
// after two stores (sw/sw) to the DDR3 stack. This test checks:
//   R: random operands, all four MUL* ops vs a shift-add reference
//   S: the exact glibc sequence (two DDR3 stores, li, mul) vs x*112
//   L: load-use into mul (operand from a DDR3 load)
//   F: mul result forwarded into the next instruction
// and prints error counts plus the first failing case of each kind.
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

static uint32_t lfsr = 0x12345678u;
static uint32_t rnd(void) { lfsr ^= lfsr << 13; lfsr ^= lfsr >> 17; lfsr ^= lfsr << 5; return lfsr; }

// 32x32 -> 64 unsigned by shift-add (no M instructions).
static void __attribute__((noinline)) umul64(uint32_t a, uint32_t b, uint32_t *lo, uint32_t *hi)
{
    uint32_t l = 0, h = 0, al = a, ah = 0;
    for (int i = 0; i < 32; i++) {
        if (b & 1u) { uint32_t n = l + al; h += ah + (n < l); l = n; }
        ah = (ah << 1) | (al >> 31); al <<= 1; b >>= 1;
    }
    *lo = l; *hi = h;
}

static void report(const char *tag, uint32_t n, uint32_t a, uint32_t b, uint32_t got, uint32_t exp)
{
    puts_(tag); puts_(" errors="); puthex(n);
    if (n) { puts_(" first a="); puthex(a); puts_(" b="); puthex(b); puts_(" got="); puthex(got); puts_(" exp="); puthex(exp); }
    puts_("\r\n");
}

#define DDR ((volatile uint32_t *)0x80300000u)

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[multest] start\r\n");
    for (uint32_t pass = 0;; pass++) {
        uint32_t ne = 0, fa = 0, fb = 0, fg = 0, fx = 0;
        // R: random operands, every op
        for (uint32_t i = 0; i < 20000; i++) {
            uint32_t a = rnd(), b = rnd();
            if (i & 1) a &= 0xFFFu;
            uint32_t lo, hi, m, mh, mhu, mhsu;
            umul64(a, b, &lo, &hi);
            asm volatile ("mul %0,%1,%2" : "=r"(m) : "r"(a), "r"(b));
            asm volatile ("mulhu %0,%1,%2" : "=r"(mhu) : "r"(a), "r"(b));
            asm volatile ("mulh %0,%1,%2" : "=r"(mh) : "r"(a), "r"(b));
            asm volatile ("mulhsu %0,%1,%2" : "=r"(mhsu) : "r"(a), "r"(b));
            uint32_t eh = hi - ((int32_t)a < 0 ? b : 0) - ((int32_t)b < 0 ? a : 0);
            uint32_t ehsu = hi - ((int32_t)a < 0 ? b : 0);
            int bad = (m != lo) || (mhu != hi) || (mh != eh) || (mhsu != ehsu);
            if (bad) { if (!ne) { fa = a; fb = b; fg = m != lo ? m : mhu != hi ? mhu : mh != eh ? mh : mhsu; fx = m != lo ? lo : mhu != hi ? hi : mh != eh ? eh : ehsu; } ne++; }
        }
        report("[multest] R", ne, fa, fb, fg, fx);

        // S: glibc __tunable_get_val sequence
        ne = 0;
        for (uint32_t i = 0; i < 20000; i++) {
            uint32_t x = (i < 10000) ? (i & 31u) : rnd(), r, k = rnd();
            volatile uint32_t *p = DDR + (i & 255u) * 2;
            asm volatile ("sw %2,0(%3)\n sw %2,4(%3)\n li t1,112\n mul %0,%1,t1\n"
                          : "=&r"(r) : "r"(x), "r"(k), "r"(p) : "t1", "memory");
            uint32_t e = (x << 7) - (x << 4);
            if (r != e) { if (!ne) { fa = x; fb = 112; fg = r; fx = e; } ne++; }
        }
        report("[multest] S", ne, fa, fb, fg, fx);

        // L: load-use into mul
        ne = 0;
        for (uint32_t i = 0; i < 20000; i++) {
            uint32_t x = rnd() & 0xFFFFu, y = rnd() & 0xFFFFu, r, lo, hi;
            volatile uint32_t *p = DDR + 1024 + (i & 1023u) * 4;
            *p = y;
            asm volatile ("lw t1,0(%2)\n mul %0,%1,t1\n" : "=&r"(r) : "r"(x), "r"(p) : "t1", "memory");
            umul64(x, y, &lo, &hi);
            if (r != lo) { if (!ne) { fa = x; fb = y; fg = r; fx = lo; } ne++; }
        }
        report("[multest] L", ne, fa, fb, fg, fx);

        // F: mul -> add forwarding
        ne = 0;
        for (uint32_t i = 0; i < 20000; i++) {
            uint32_t x = rnd() & 0xFFFFu, y = rnd() & 0xFFFFu, r, lo, hi;
            asm volatile ("mul t1,%1,%2\n addi %0,t1,1\n" : "=&r"(r) : "r"(x), "r"(y) : "t1");
            umul64(x, y, &lo, &hi);
            if (r != lo + 1) { if (!ne) { fa = x; fb = y; fg = r; fx = lo + 1; } ne++; }
        }
        report("[multest] F", ne, fa, fb, fg, fx);
        puts_("[multest] pass "); puthex(pass); puts_(" done\r\n");
    }
}
