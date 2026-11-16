// DDR3 DQ input-delay sweep (bare metal, UART window).
// Prints, for every IODELAY setting 0..127 (step 2), the passing RD_SEL
// runs of the hardware calibration scan for the even and odd beats, then
// re-runs the bootrom's eye centring (ddr3_dlycal.h) and prints the edges,
// the delay chosen and the margin to each edge in delay steps.
#include <stdint.h>
#include "uart16550.h"
#include "ddr3_dlycal.h"

static void putc_(char c) { uart16550_putc(c); while (!(UART16550_LSR & 0x40u)) { } }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex(uint32_t v, int n) { for (int i = n - 1; i >= 0; i--) { uint32_t x = (v >> (4 * i)) & 0xF; putc_(x < 10 ? '0' + x : 'a' + x - 10); } }
static void putdec(int32_t v) { char b[12]; int i = 0; if (v < 0) { putc_('-'); v = -v; } do { b[i++] = '0' + v % 10; v /= 10; } while (v); while (i) putc_(b[--i]); }
extern uint32_t _bss_start, _bss_end;
void __attribute__((noreturn)) main(void);
void __attribute__((naked, noreturn, section(".text.init"))) start(void)
{
    asm volatile ("li sp, 0x2000\n addi sp, sp, -4\n la t0, _bss_start\n la t1, _bss_end\n1:\n beq t0, t1, 2f\n sw zero, 0(t0)\n addi t0, t0, 4\n j 1b\n2:\n j main\n");
}

static void run(uint32_t h)
{
    if (!(h & 0x8000u)) { puts_("  --   "); return; }
    puts_("  "); putdec(h & 0x3Fu); putc_('-'); putdec((h >> 8) & 0x3Fu); putc_(' ');
}

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[ddr3dly] boot setting DQ_DLY="); puthex(DLYCAL_REG(0x38), 8);
    puts_(" RD_CAL="); puthex(DLYCAL_REG(0x04), 8); puts_("\r\n");
    uint32_t recal = DLYCAL_REG(0x28);
    DLYCAL_REG(0x28) = 0;                  // no periodic re-calibration during the sweep
    puts_("[ddr3dly] dly  even   odd\r\n");
    for (uint32_t d = 0; d <= DLYCAL_MAX; d += 2) {
        uint32_t r = dlycal_scan(d);
        puts_("[ddr3dly] "); putdec(d); puts_(d < 10 ? "  " : d < 100 ? " " : "");
        run(r & 0xFFFFu); run(r >> 16); puts_("\r\n");
    }
    struct dlycal_res c;
    ddr3_dlycal(&c);
    puts_("[ddr3dly] centring: d="); putdec(c.d); puts_(" k="); putdec(c.k);
    for (int p = 0; p < 2; p++) {
        puts_(p ? " odd" : " even"); puts_(" edges "); putdec(c.de[p]); putc_('/'); putdec(c.dl[p]);
        // eye width in steps: E = first0*K - de, L = (last0 + 1)*K - dl
        if (c.de[p] >= 0 && c.dl[p] >= 0) {
            uint32_t h = p ? c.r0 >> 16 : c.r0 & 0xFFFFu;
            int32_t n = (int32_t)((h >> 8) & 0x3Fu) + 1 - (int32_t)(h & 0x3Fu);
            puts_(" eye~"); putdec(n * c.k + c.de[p] - c.dl[p]);
        }
    }
    puts_(" RD_CAL="); puthex(DLYCAL_REG(0x04), 8); puts_("\r\n");
    DLYCAL_REG(0x28) = recal;
    puts_("[ddr3dly] done\r\n");
    for (;;) { }
}
