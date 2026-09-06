// Stripped repro: user_ddr3's EXACT print helpers (verbatim) + the exact
// uart16550.h it uses, with a trivial main. Same build flags as user_ddr3
// (-march=rv32imc -Os). If putdec/puthex/putbits64 print 0x00 here on the
// board while puts_ literals print, the failing program is ~20 lines and
// can be diffed byte-for-byte against minrepro (which passes).
#include <stdint.h>
#include "uart16550.h"

static void putc_(char c) { uart16550_putc(c); }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex(uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0; i--) {
        uint32_t d = (v >> (4 * i)) & 0xF;
        putc_(d < 10 ? '0' + d : 'a' + d - 10);
    }
}
static void putdec(uint32_t v)
{
    char buf[11]; int n = 0;
    do { buf[n++] = '0' + v % 10; v /= 10; } while (v);
    while (n) putc_(buf[--n]);
}
static void putbits64(uint32_t hi, uint32_t lo)
{
    for (int i = 0; i < 64; i++) {
        uint32_t w = i < 32 ? lo : hi;
        putc_(((w >> (i & 31)) & 1) ? '1' : '0');
        if ((i & 7) == 7) putc_(' ');
    }
}

extern uint32_t _bss_start, _bss_end;
void __attribute__((noreturn)) main(void);
void __attribute__((naked, noreturn, section(".text.init"))) start(void)
{
    asm volatile("li sp,0x2000\n addi sp,sp,-4\n la t0,_bss_start\n la t1,_bss_end\n"
                 "1: beq t0,t1,2f\n sw zero,0(t0)\n addi t0,t0,4\n j 1b\n2:\n j main\n");
}

void __attribute__((noreturn)) main(void)
{
    volatile uint32_t seed = 42;      // keep off the constant-folder
    puts_("\r\nSTRIPPED\r\n");
    puts_("dec=");  putdec(seed);       puts_("\r\n");   // expect dec=42
    puts_("hex=");  puthex(seed, 8);    puts_("\r\n");   // expect hex=0000002a
    puts_("bits="); putbits64(0, seed); puts_("\r\n");   // expect bits=01010100 ...
    puts_("END\r\n");
    volatile uint32_t *led = (volatile uint32_t *)0xA0000000u;
    for (uint32_t x = 0;; x++) *led = x >> 18;
}
