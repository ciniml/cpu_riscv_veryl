// DDR3 read-capture margin test with the data patterns of the Linux
// crash sites (bare metal, UART window).
// The 25K trace capture showed Linux crashing on instruction words with a
// few bits taken from the neighbouring DDR3 burst beat (ld.so 0xbb38,
// libc 0x407ce, kernel 0xc0033138). This test fills a DDR3 region with
// those 16-byte lines (plus an address-derived random line), reads every
// line back through D-cache misses and records, per read-capture setting,
// the error count and the OR of the error bits of each of the 8 beats.
// Settings: the calibrated RD_SEL / RD_SEL_ODD and offsets of -1 / +1
// slot on each (software override through RD_CAL, restored afterwards).
#include <stdint.h>
#include "uart16550.h"

#define DDR3_CTL 0xA0007000u
#define REG(o)   (*(volatile uint32_t *)(DDR3_CTL + (o)))
#define BASE     0x80800000u
#define LINES    (1u << 16)        // 1 MiB
#define NPAT     4

static void putc_(char c) { uart16550_putc(c); while (!(UART16550_LSR & 0x40u)) { } }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex(uint32_t v) { for (int i = 7; i >= 0; i--) { uint32_t x = (v >> (4 * i)) & 0xF; putc_(x < 10 ? '0' + x : 'a' + x - 10); } }
static void puthex4(uint32_t v) { for (int i = 3; i >= 0; i--) { uint32_t x = (v >> (4 * i)) & 0xF; putc_(x < 10 ? '0' + x : 'a' + x - 10); } }
extern uint32_t _bss_start, _bss_end;
void __attribute__((noreturn)) main(void);
void __attribute__((naked, noreturn, section(".text.init"))) start(void)
{
    asm volatile ("li sp, 0x2000\n addi sp, sp, -4\n la t0, _bss_start\n la t1, _bss_end\n1:\n beq t0, t1, 2f\n sw zero, 0(t0)\n addi t0, t0, 4\n j 1b\n2:\n j main\n");
}

static const uint32_t pat[NPAT - 1][4] = {
    {0x0105a023u, 0x0115a223u, 0x07000793u, 0x02f50533u},   // ld.so 0xbb30
    {0x00478733u, 0x9463c310u, 0x306f014du, 0xf5931ca0u},   // libc 0x407c0
    {0x2783cd91u, 0x439c16c5u, 0xa503c395u, 0x86ca0987u},   // vmlinux 0xc0033130
};

static uint32_t expw(uint32_t line, uint32_t w)
{
    uint32_t p = line & 3u;
    if (p < NPAT - 1) return pat[p][w];
    uint32_t x = (line * 0x9e3779b9u) ^ (w * 0x85ebca6bu);
    x ^= x >> 15; x *= 0x2c1b3c6du; x ^= x >> 12;
    return x;
}

static uint32_t errs[NPAT], bmask[NPAT][8], first_a, first_g, first_e;

static void fill(void)
{
    for (uint32_t l = 0; l < LINES; l++)
        for (uint32_t w = 0; w < 4; w++) *(volatile uint32_t *)(BASE + l * 16u + w * 4u) = expw(l, w);
}

static void check(void)
{
    for (uint32_t l = 0; l < LINES; l++) {
        volatile uint32_t *p = (volatile uint32_t *)(BASE + l * 16u);
        uint32_t g[4] = {p[0], p[1], p[2], p[3]};
        for (uint32_t w = 0; w < 4; w++) {
            uint32_t e = expw(l, w), x = g[w] ^ e;
            if (x) {
                uint32_t k = l & 3u;
                if (!errs[0] && !errs[1] && !errs[2] && !errs[3]) { first_a = BASE + l * 16u + w * 4u; first_g = g[w]; first_e = e; }
                errs[k]++;
                bmask[k][w * 2] |= x & 0xFFFFu;
                bmask[k][w * 2 + 1] |= x >> 16;
            }
        }
    }
}

static void run(const char *tag, uint32_t rdcal, int passes)
{
    for (int k = 0; k < NPAT; k++) { errs[k] = 0; for (int b = 0; b < 8; b++) bmask[k][b] = 0; }
    REG(0x04) = rdcal;
    for (int i = 0; i < passes; i++) check();
    puts_(tag); puts_(" rdcal="); puthex(REG(0x04));
    for (int k = 0; k < NPAT; k++) { puts_(" p"); putc_('0' + k); putc_('='); puthex(errs[k]); }
    puts_("\r\n");
    if (errs[0] | errs[1] | errs[2] | errs[3]) {
        puts_("   first a="); puthex(first_a); puts_(" got="); puthex(first_g); puts_(" exp="); puthex(first_e); puts_("\r\n");
        for (int k = 0; k < NPAT; k++) {
            if (!errs[k]) continue;
            puts_("   p"); putc_('0' + k); puts_(" beat-mask");
            for (int b = 0; b < 8; b++) { putc_(' '); puthex4(bmask[k][b]); }
            puts_("\r\n");
        }
    }
}

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[ddr3pat] start status="); puthex(REG(0x00));
    uint32_t cal = REG(0x04);
    puts_(" rdcal="); puthex(cal); puts_(" range="); puthex(REG(0x34));
    puts_(" recal ok/fail="); puthex(REG(0x2C)); putc_('/'); puthex(REG(0x30)); puts_("\r\n");
    REG(0x28) = 0;   // periodic re-calibration off (it would move RD_SEL under the sweep)
    fill();
    uint32_t sel = cal & 0x3Fu, lat = (cal >> 8) & 0xFu, odd = (cal >> 16) & 0x3Fu;
    for (uint32_t round = 0;; round++) {
        puts_("[ddr3pat] round "); puthex(round); puts_("\r\n");
        run(" cal   ", cal, 8);
        for (int de = -1; de <= 1; de++)
            for (int dodd = -1; dodd <= 1; dodd++) {
                if (!de && !dodd) continue;
                char tag[8] = {' ', 'e', de < 0 ? '-' : de > 0 ? '+' : '0', ' ', 'o', dodd < 0 ? '-' : dodd > 0 ? '+' : '0', ' ', 0};
                run(tag, ((odd + dodd) & 0x3Fu) << 16 | lat << 8 | ((sel + de) & 0x3Fu), 2);
            }
        REG(0x04) = cal;
    }
}
