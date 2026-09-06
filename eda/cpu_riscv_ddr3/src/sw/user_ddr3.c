// DDR3 bring-up program for the Tang Primer 20K (loaded over UART by
// the bootrom, runs from the 8 KiB BSRAM so nothing depends on DDR3
// until it is verified).
//
//   1. waits for Ddr3Ctrl init_done and prints the auto-calibration
//      result (STATUS.cal_ok / cal_fail, RD_CAL)
//   2. read-capture sweep (diagnostic): writes known lines, then tries
//      every (RD_LAT 4..15, RD_SEL) and prints the ones that read back
//      correctly; the auto-calibrated value should sit in the middle of
//      the reported run. Writing RD_CAL overrides the hardware result, so
//      the best sweep value is left in place for the memory test.
//   3. prints the DQS / DQ sample histories of the last read (where the
//      strobe toggles is where the data is)
//   4. with the best setting, a memory test over the first 16 MiB
//      (address-in-data + random patterns) and a byte / half-word test
//
// Output is on the UART (115200 8N1). See doc/ddr3_controller.md.
// putc_ drains fully (TEMT) after each byte so UART TX never overlaps DDR3.

#include <stdint.h>
#include "uart16550.h"

#define DDR3_BASE   0x80000000u
#define DDR3_SIZE   0x08000000u
#define DDR3_CTL    0xA0007000u
#define REG_STATUS  (*(volatile uint32_t *)(DDR3_CTL + 0x00))
#define REG_RD_CAL  (*(volatile uint32_t *)(DDR3_CTL + 0x04))
#define REG_DBG(i)  (*(volatile uint32_t *)(DDR3_CTL + 0x08 + 4 * (i)))
#define REG_WR_CAL  (*(volatile uint32_t *)(DDR3_CTL + 0x38))
#define GPIO_OUT    (*(volatile uint32_t *)0xA0000000u)
// SIM_SMALL: shrink the long loops so the program finishes in Verilator
// (test_user_ddr3 in src/tb_ddr3.veryl); the code paths stay the same.
#ifdef SIM_SMALL
#define MEMTEST_BYTES   0x00004000u
#define STRESS_BYTES    0x00004000u
#define RAND_LINES      256u
#define RETENTION_BYTES 0x00002000u
#define RETENTION_WAIT  2000u
#define SWEEP_LAT_MAX   10
#define STRESS_PASSES   1
#else
#define MEMTEST_BYTES   0x01000000u
#define STRESS_BYTES    0x02000000u
#define RAND_LINES      32768u
#define RETENTION_BYTES 0x00800000u
#define RETENTION_WAIT  (27000000u / 8)
#define SWEEP_LAT_MAX   15
#define STRESS_PASSES   0
#endif

// Fully synchronous putc: after queuing the byte, wait for TEMT (TX FIFO
// AND shifter empty, LSR bit6) so the byte is physically transmitted
// before the next instruction. This time-separates every UART byte from
// any following DDR3 traffic -- on the board, DDR3's 297 MT/s I/O
// switching concurrent with the UART TX drain corrupts the serial output
// (power/SI droop), so draining fully is both the diagnostic and the fix.
static void putc_(char c) { uart16550_putc(c); while (!(UART16550_LSR & 0x40u)) { } }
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
    // bit 0 (oldest slot) first, a space every 8 slots (one pclk)
    for (int i = 0; i < 64; i++) {
        uint32_t w = i < 32 ? lo : hi;
        putc_(((w >> (i & 31)) & 1) ? '1' : '0');
        if ((i & 7) == 7) putc_(' ');
    }
}

static uint32_t xorshift(uint32_t *s)
{
    uint32_t x = *s; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return *s = x;
}

// Test pattern for the sweep: 4 lines at different banks / rows.
static const uint32_t sweep_addr[4] = { DDR3_BASE + 0x00000000, DDR3_BASE + 0x00100010,
                                        DDR3_BASE + 0x01234560, DDR3_BASE + 0x07FFFFF0 };

// The D-cache (4 KiB direct-mapped, write-through) would otherwise serve
// every read after the first from the cache: touch the line that shares
// the cache index (same address with bit 12 flipped) so the test line is
// evicted and the next read really goes to the DRAM.
static void evict(uint32_t addr)
{
    (void)*(volatile uint32_t *)(addr ^ 0x1000u);
    (void)*(volatile uint32_t *)(addr ^ 0x2000u);
}

static int sweep_check(void)
{
    for (int l = 0; l < 4; l++) {
        volatile uint32_t *p = (volatile uint32_t *)sweep_addr[l];
        evict(sweep_addr[l]);
        for (int w = 0; w < 4; w++) {
            uint32_t exp = 0xA5000000u ^ (sweep_addr[l] + 4 * w) ^ (w * 0x01010101u);
            if (p[w] != exp) return 0;
        }
    }
    return 1;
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

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[ddr3] waiting for init_done...");
    while (!(REG_STATUS & 1)) { }
    puts_(" ok\r\n");

    uint32_t st0  = REG_STATUS;
    uint32_t cal0 = REG_RD_CAL;
    puts_("[ddr3] STATUS = "); puthex(st0, 8);
    puts_(st0 & 2 ? " (auto-cal ok)" : (st0 & 4 ? " (auto-cal FAILED, defaults)" : " (no auto-cal)"));
    puts_("  RD_CAL = "); puthex(cal0, 8);
    puts_(" (RD_LAT "); putdec((cal0 >> 8) & 0xF); puts_(" RD_SEL "); putdec(cal0 & 0x3F); puts_(" RD_SEL_ODD "); putdec((cal0 >> 16) & 0x3F); puts_(")\r\n");

    // ---- 2. write the sweep pattern (writes do not depend on RD_CAL) ----
    for (int l = 0; l < 4; l++) {
        volatile uint32_t *p = (volatile uint32_t *)sweep_addr[l];
        for (int w = 0; w < 4; w++)
            p[w] = 0xA5000000u ^ (sweep_addr[l] + 4 * w) ^ (w * 0x01010101u);
    }

    // First: does the auto-calibrated setting read the pattern back?
    int autocal_ok = sweep_check();
    puts_(autocal_ok ? "[ddr3] read-back at the auto-calibrated setting: OK\r\n"
                     : "[ddr3] read-back at the auto-calibrated setting: FAIL\r\n");
    puts_("  DQSL: "); putbits64(REG_DBG(1), REG_DBG(0)); puts_("\r\n");
    puts_("  DQ0 : "); putbits64(REG_DBG(5), REG_DBG(4)); puts_("\r\n");

    // For every RD_LAT: the RD_SEL values that read the pattern back, then
    // the DQSL history of the last read at that RD_LAT (a read burst shows
    // up as ..0000 1100 1100 1100 1100 00.. ; all zeros = nothing in the
    // window, so the DRAM's data is later / earlier than this window).
    puts_("[ddr3] read capture sweep (lat: good sel values / DQSL history)\r\n");
    int best_lat = -1, best_sel = -1, best_len = 0;
    for (int lat = 4; lat <= SWEEP_LAT_MAX; lat++) {
        puts_("  lat "); putdec(lat); puts_(": ");
        int run = 0, run_start = 0;
        for (int sel = 0; sel <= 63 - 14; sel++) {
            REG_RD_CAL = ((uint32_t)(sel + 2) << 16) | ((uint32_t)lat << 8) | (uint32_t)sel;
            if (sweep_check()) {
                putdec(sel); putc_(' ');
                if (run == 0) run_start = sel;
                run++;
                if (run > best_len) { best_len = run; best_lat = lat; best_sel = run_start + run / 2; }
            } else {
                run = 0;
            }
        }
        puts_("| DQSL "); putbits64(REG_DBG(1), REG_DBG(0));
        puts_("\r\n");
    }

    if (best_lat < 0 && autocal_ok) {
        // keep the hardware's choice
        REG_RD_CAL = cal0;
        best_lat = (int)((cal0 >> 8) & 0xF); best_sel = (int)(cal0 & 0x3F); best_len = 0;
        puts_("[ddr3] sweep found nothing better; using the auto-calibrated setting\r\n");
        evict(sweep_addr[0]);
        (void)*(volatile uint32_t *)sweep_addr[0];
    } else if (best_lat < 0) {
        puts_("[ddr3] no working RD_SEL found; DQS/DQ histories of a read at the default setting:\r\n");
        REG_RD_CAL = cal0;
        evict(sweep_addr[0]);
        (void)*(volatile uint32_t *)sweep_addr[0];
    } else {
        puts_("[ddr3] best: RD_LAT="); putdec(best_lat); puts_(" RD_SEL="); putdec(best_sel);
        puts_(" (run of "); putdec(best_len); puts_(")\r\n");
        REG_RD_CAL = ((uint32_t)(best_sel + 2) << 16) | ((uint32_t)best_lat << 8) | (uint32_t)best_sel;
        evict(sweep_addr[0]);
        (void)*(volatile uint32_t *)sweep_addr[0];
    }

    // ---- 3. histories of the last read ----
    puts_("  DQSL: "); putbits64(REG_DBG(1), REG_DBG(0)); puts_("\r\n");
    puts_("  DQSU: "); putbits64(REG_DBG(3), REG_DBG(2)); puts_("\r\n");
    puts_("  DQ0 : "); putbits64(REG_DBG(5), REG_DBG(4)); puts_("\r\n");
    puts_("  DQ8 : "); putbits64(REG_DBG(7), REG_DBG(6)); puts_("\r\n");

    if (best_lat < 0) {
        GPIO_OUT = 0x1F;
        for (;;) { }
    }

    // ---- 3b. write eye: WR_SHIFT 0 / 1 / 2 (data one slot early / centred / late) ----
    // Each shift writes 64 lines of random data (through the calibrated read
    // path) and reads them back; a shift that fails narrows the write margin
    // to its neighbours. 1 is the design point and must work.
    {
        uint32_t ws0 = REG_WR_CAL;
        puts_("[ddr3] write eye (WR_SHIFT: errors of 64 lines):");
        for (uint32_t sh = 0; sh < 3; sh++) {
            uint32_t werr = 0, ws = 0x1234ABCDu ^ (sh * 0x9E3779B9u);
            volatile uint32_t *pw = (volatile uint32_t *)(DDR3_BASE + 0x00600000u);
            REG_WR_CAL = sh;
            uint32_t w0 = ws;
            for (int i = 0; i < 256; i++) pw[i] = xorshift(&ws);
            REG_WR_CAL = 1;
            ws = w0;
            for (int i = 0; i < 256; i++) { if ((i & 3) == 0) evict(DDR3_BASE + 0x00600000u + 4 * i); if (pw[i] != xorshift(&ws)) werr++; }
            puts_("  "); putdec(sh); puts_("="); putdec(werr);
        }
        REG_WR_CAL = ws0;
        puts_("\r\n");
    }

    // ---- 4. memory test ----
    const uint32_t words = MEMTEST_BYTES / 4;
    volatile uint32_t *mem = (volatile uint32_t *)DDR3_BASE;
    uint32_t errors = 0;

    puts_("[ddr3] address pattern 16 MiB: write");
    for (uint32_t i = 0; i < words; i++) mem[i] = DDR3_BASE + 4 * i;
    puts_(" verify");
    for (uint32_t i = 0; i < words; i++) {
        uint32_t v = mem[i];
        if (v != DDR3_BASE + 4 * i) {
            if (errors < 8) { puts_("\r\n  mismatch @"); puthex(DDR3_BASE + 4 * i, 8); puts_(" got "); puthex(v, 8); }
            errors++;
        }
    }
    puts_("\r\n");

    uint32_t seed = 0x12345678u;
    puts_("[ddr3] random pattern 16 MiB: write");
    for (uint32_t i = 0; i < words; i++) mem[i] = xorshift(&seed);
    puts_(" verify");
    seed = 0x12345678u;
    for (uint32_t i = 0; i < words; i++) {
        uint32_t exp = xorshift(&seed);
        uint32_t v = mem[i];
        if (v != exp) {
            if (errors < 8) { puts_("\r\n  mismatch @"); puthex(DDR3_BASE + 4 * i, 8); puts_(" got "); puthex(v, 8); puts_(" exp "); puthex(exp, 8); }
            errors++;
        }
    }
    puts_("\r\n");

    // byte / half-word stores (DM masking)
    volatile uint8_t  *b = (volatile uint8_t *)(DDR3_BASE + 0x2000);
    volatile uint16_t *h = (volatile uint16_t *)(DDR3_BASE + 0x2010);
    for (int i = 0; i < 16; i++) b[i] = (uint8_t)(0x30 + i);
    for (int i = 0; i < 8; i++)  h[i] = (uint16_t)(0xC000 + i * 0x101);
    evict(DDR3_BASE + 0x2000); evict(DDR3_BASE + 0x2010);
    for (int i = 0; i < 16; i++) if (b[i] != (uint8_t)(0x30 + i)) errors++;
    for (int i = 0; i < 8; i++)  if (h[i] != (uint16_t)(0xC000 + i * 0x101)) errors++;
    if (*(volatile uint32_t *)(DDR3_BASE + 0x2000) != 0x33323130u) errors++;

    puts_("[ddr3] errors = "); putdec(errors); puts_(errors ? "  FAIL\r\n" : "  PASS\r\n");
    GPIO_OUT = errors ? 0x15 : 0x01;

    // ---- 5. stress / drift monitor (runs forever) ----
    // Each pass: a fresh random pattern over 32 MiB (write, then verify
    // with a different seed order so the reads are not cache hits), the
    // running error count, and a re-sweep of RD_SEL at the current RD_LAT
    // to watch the read eye move with temperature. LED4 toggles per pass.
    puts_("[ddr3] stress: pass / errors / eye at RD_LAT (good RD_SEL values)\r\n");
    const uint32_t swords = STRESS_BYTES / 4;
    uint32_t pass = 0, total_err = 0, sseed = 0x9E3779B9u;
    uint32_t cur = REG_RD_CAL;
    int cur_lat = (int)((cur >> 8) & 0xF);
    for (;;) {
        if (STRESS_PASSES && pass >= STRESS_PASSES) { puts_("[ddr3] stress done (sim)\r\n"); GPIO_OUT = 0x600D0000u; for (;;) { } }
        pass++;
        uint32_t seed0 = sseed;
        for (uint32_t i = 0; i < swords; i++) mem[i] = xorshift(&sseed);
        sseed = seed0;
        uint32_t perr = 0, first_bad = 0, first_got = 0, first_exp = 0;
        for (uint32_t i = 0; i < swords; i++) {
            uint32_t exp = xorshift(&sseed);
            uint32_t v = mem[i];
            if (v != exp) { if (perr == 0) { first_bad = DDR3_BASE + 4 * i; first_got = v; first_exp = exp; } perr++; }
        }
        total_err += perr;
        // eye sweep at the current RD_LAT (restores the setting afterwards)
        puts_("  pass "); putdec(pass); puts_(": errors "); putdec(perr); puts_(" (total "); putdec(total_err); puts_(")");
        if (perr) { puts_(" first @"); puthex(first_bad, 8); puts_(" got "); puthex(first_got, 8); puts_(" exp "); puthex(first_exp, 8); }
        puts_(" | eye lat "); putdec(cur_lat); puts_(":");
        for (int sel = 0; sel <= 49; sel++) {
            REG_RD_CAL = ((uint32_t)(sel + 2) << 16) | ((uint32_t)cur_lat << 8) | (uint32_t)sel;
            if (sweep_check()) { putc_(' '); putdec(sel); }
        }
        REG_RD_CAL = cur;
        puts_("\r\n");

        // Partial-write (DM) test: whole lines with a known pattern, then a
        // single word written into each line; every other byte of the line
        // must be untouched (catches DM / beat alignment errors).
        {
            uint32_t derr = 0;
            volatile uint32_t *pl = (volatile uint32_t *)(DDR3_BASE + 0x03000000u);
            for (uint32_t l = 0; l < 4096; l++) {
                for (int w = 0; w < 4; w++) pl[4 * l + w] = 0x11111111u * (uint32_t)(w + 1) ^ (l << 8);
            }
            for (uint32_t l = 0; l < 4096; l++) pl[4 * l + (l & 3)] = 0xDEAD0000u | l;
            for (uint32_t l = 0; l < 4096; l++) {
                evict(DDR3_BASE + 0x03000000u + 16 * l);
                for (int w = 0; w < 4; w++) {
                    uint32_t exp = (w == (int)(l & 3)) ? (0xDEAD0000u | l) : (0x11111111u * (uint32_t)(w + 1) ^ (l << 8));
                    if (pl[4 * l + w] != exp) derr++;
                }
            }
            puts_("    partial-write errors "); putdec(derr);
            total_err += derr;
        }

        // Sparse random-address test over the whole 128 MiB: 32768 random
        // lines (all rows / banks, random address transitions) get an
        // address-derived word, then every one is verified. Data ending up
        // at the wrong address (a marginal address / bank line under
        // simultaneous switching) shows up here and nowhere else.
        {
            uint32_t aerr = 0, as = 0x7F4A7C15u ^ (pass * 0x9E3779B9u);
            uint32_t a0 = as;
            for (uint32_t n = 0; n < RAND_LINES; n++) {
                uint32_t addr = DDR3_BASE + ((xorshift(&as) & 0x07FFFFF0u));
                *(volatile uint32_t *)addr = addr ^ 0x5A5A0000u ^ n;
            }
            as = a0;
            for (uint32_t n = 0; n < RAND_LINES; n++) {
                uint32_t addr = DDR3_BASE + ((xorshift(&as) & 0x07FFFFF0u));
                uint32_t v = *(volatile uint32_t *)addr;
                if (v != (addr ^ 0x5A5A0000u ^ n)) {
                    // a later write to the same line (address collision) is not an error
                    uint32_t bs = a0; int dup = 0;
                    for (uint32_t m = 0; m < RAND_LINES; m++) { uint32_t am = DDR3_BASE + ((xorshift(&bs) & 0x07FFFFF0u)); if (m > n && am == addr) { dup = 1; break; } }
                    if (!dup) { if (aerr == 0) { puts_("\r\n    rand-addr first @"); puthex(addr, 8); puts_(" got "); puthex(v, 8); } aerr++; }
                }
            }
            puts_("  rand-addr errors "); putdec(aerr);
            total_err += aerr;
        }

        // Retention test: 8 MiB written, then ~5 s with no DRAM traffic
        // (this code and its stack run from the BSRAM), then verified.
        // Errors here point at refresh rather than at the read eye.
        {
            uint32_t rerr = 0, rs = 0x2545F491u ^ pass;
            const uint32_t rwords = RETENTION_BYTES / 4;
            volatile uint32_t *pr = (volatile uint32_t *)(DDR3_BASE + 0x04000000u);
            uint32_t r0 = rs;
            for (uint32_t i = 0; i < rwords; i++) pr[i] = xorshift(&rs);
            for (volatile uint32_t d = 0; d < RETENTION_WAIT; d++) { }   // ~5 s at 27 MHz
            rs = r0;
            for (uint32_t i = 0; i < rwords; i++) if (pr[i] != xorshift(&rs)) rerr++;
            puts_("  retention(5s) errors "); putdec(rerr); puts_("\r\n");
            total_err += rerr;
        }
        GPIO_OUT ^= 0x10;
    }
}
