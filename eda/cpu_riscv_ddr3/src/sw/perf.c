// Performance measurement program for the Tang Primer 20K (RV32IMAC @ 27 MHz,
// custom DDR3 controller, ICache 8 KiB / DCache 4 KiB write-through).
//
// Loaded over UART by the bootrom and run from the 8 KiB BSRAM. Prints its
// results on the UART (115200 8N1). Timing uses the SysInfo free-running
// CYCLE counter (0xA000_2000, +1 per CPU clock); deltas are taken as
// unsigned 32-bit subtractions so they are wrap-safe as long as each
// measured region stays well under the ~159 s wrap period (they do — these
// are ms-scale). Bandwidths are derived from the SysInfo FREQ register.
//
// Measurements:
//   1. DDR3 sequential write bandwidth  (MB/s)
//   2. DDR3 sequential read  bandwidth  (MB/s)
//   3. DDR3 random-access read latency  (cycles/access, ns/access)
//   4. CPU integer throughput           (a compiler-resistant hash kernel)
//   5. Cache effect: small (fits DCache) vs large (misses) read cost

#include <stdint.h>
#include "uart16550.h"

#define DDR3_BASE   0x80000000u
#define SYSINFO     0xA0002000u
#define REG_CYCLE   (*(volatile uint32_t *)(SYSINFO + 0x00))
#define REG_FREQ    (*(volatile uint32_t *)(SYSINFO + 0x04))
#define GPIO_OUT    (*(volatile uint32_t *)0xA0000000u)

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
// Print a fixed-point value given as (integer*100 + hundredths).
static void putfix2(uint32_t x100)
{
    putdec(x100 / 100); putc_('.');
    uint32_t f = x100 % 100;
    putc_('0' + f / 10); putc_('0' + f % 10);
}

static uint32_t cyc_freq;        // CPU clock in Hz (from SysInfo)
static uint32_t freq_mhz;        // cyc_freq / 1_000_000

// Elapsed microseconds for a cycle delta (freq is an exact MHz multiple).
static uint32_t cyc_to_us(uint32_t cycles) { return cycles / freq_mhz; }

static uint32_t xorshift(uint32_t *s)
{
    uint32_t x = *s; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return *s = x;
}

// Global volatile sink so the compiler cannot drop the measured loops.
volatile uint32_t g_sink;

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
    cyc_freq = REG_FREQ;
    freq_mhz = cyc_freq / 1000000u;
    if (freq_mhz == 0) freq_mhz = 1;

    puts_("\r\n=== riscv-veryl performance test ===\r\n");
    puts_("CPU clock: "); putdec(cyc_freq); puts_(" Hz\r\n\r\n");

    volatile uint32_t *mem = (volatile uint32_t *)DDR3_BASE;
    const uint32_t bytes = 0x00800000u;      // 8 MiB test region
    const uint32_t words = bytes / 4u;
    uint32_t t0, dt, us;

    // ---- 1. sequential write bandwidth ----
    t0 = REG_CYCLE;
    for (uint32_t i = 0; i < words; i++) mem[i] = i * 0x01010101u + 0x9E3779B9u;
    dt = REG_CYCLE - t0;
    us = cyc_to_us(dt);
    puts_("[1] DDR3 seq write : "); putdec(bytes >> 20); puts_(" MiB in "); putdec(dt);
    puts_(" cyc = ");
    // MB/s (1e6 bytes/s) *100 = bytes*100 / us ; bytes*100 fits in 32 bit.
    putfix2(us ? (bytes * 100u) / us : 0); puts_(" MB/s\r\n");

    // ---- 2. sequential read bandwidth ----
    uint32_t sum = 0;
    t0 = REG_CYCLE;
    for (uint32_t i = 0; i < words; i++) sum += mem[i];
    dt = REG_CYCLE - t0;
    us = cyc_to_us(dt);
    g_sink = sum;
    puts_("[2] DDR3 seq read  : "); putdec(bytes >> 20); puts_(" MiB in "); putdec(dt);
    puts_(" cyc = ");
    putfix2(us ? (bytes * 100u) / us : 0); puts_(" MB/s\r\n");

    // ---- 3. random-access read latency ----
    // Pseudo-random word addresses over the 8 MiB region defeat both the
    // ICache-independent access and the DCache (128 lines of 4 words each,
    // so consecutive random hits almost always miss).
    const uint32_t naccess = 200000u;
    uint32_t idx = 1u, rsum = 0;
    t0 = REG_CYCLE;
    for (uint32_t i = 0; i < naccess; i++) {
        idx = xorshift(&idx);
        rsum += mem[idx & (words - 1u)];
    }
    dt = REG_CYCLE - t0;
    g_sink = rsum;
    puts_("[3] DDR3 random rd : "); putdec(naccess); puts_(" reads, ");
    // cycles/access *100
    putfix2((dt / naccess) * 100u + ((dt % naccess) * 100u) / naccess);
    puts_(" cyc/acc, ");
    // ns/access *100 = cyc/acc * 1000/MHz *100 ; use dt*1000/(naccess) then /MHz
    {
        // ns per access = dt * 1e9 / freq / naccess = (dt/naccess) * 1000 / MHz
        uint32_t cyc_x100 = (dt / naccess) * 100u + ((dt % naccess) * 100u) / naccess;
        uint32_t ns_x100 = (cyc_x100 * 1000u) / freq_mhz;
        putfix2(ns_x100); puts_(" ns/acc\r\n");
    }

    // ---- 4. CPU integer throughput (FNV-1a-style hash kernel) ----
    // Runs entirely from registers/ICache/DCache-resident stack; volatile
    // sink prevents elimination. Report million-iterations/s (x100).
    const uint32_t iters = 4000000u;
    uint32_t h = 2166136261u;
    t0 = REG_CYCLE;
    for (uint32_t i = 0; i < iters; i++) {
        h ^= i;
        h *= 16777619u;
        h += (h << 7) ^ (h >> 3);
    }
    dt = REG_CYCLE - t0;
    g_sink = h;
    us = cyc_to_us(dt);
    puts_("[4] CPU int kernel : "); putdec(iters); puts_(" iters in "); putdec(dt);
    puts_(" cyc = ");
    // Miter/s *100 = iters*100 / us  (iters*100 = 4e8, fits)
    putfix2(us ? (iters * 100u) / us : 0); puts_(" Miter/s, ");
    // cycles/iter *100
    putfix2((dt / iters) * 100u + ((dt % iters) * 100u) / iters);
    puts_(" cyc/iter\r\n");

    // ---- 5. cache effect: small (fits DCache) vs large (misses) ----
    // Small buffer 2 KiB fits in the 4 KiB DCache; large buffer 32 KiB does
    // not, so it streams from DDR3 on every pass. Same total access count.
    const uint32_t small_words = 512u;       // 2 KiB
    const uint32_t large_words = 8192u;      // 32 KiB
    const uint32_t total = 2000000u;
    uint32_t s = 0;

    t0 = REG_CYCLE;
    for (uint32_t i = 0; i < total; i++) s += mem[i & (small_words - 1u)];
    dt = REG_CYCLE - t0;
    g_sink = s;
    uint32_t small_cyc_x100 = (dt / total) * 100u + ((dt % total) * 100u) / total;

    s = 0;
    t0 = REG_CYCLE;
    for (uint32_t i = 0; i < total; i++) s += mem[i & (large_words - 1u)];
    dt = REG_CYCLE - t0;
    g_sink = s;
    uint32_t large_cyc_x100 = (dt / total) * 100u + ((dt % total) * 100u) / total;

    puts_("[5] cache small 2K : "); putfix2(small_cyc_x100); puts_(" cyc/acc (hits)\r\n");
    puts_("    cache large32K : "); putfix2(large_cyc_x100); puts_(" cyc/acc (misses)\r\n");

    puts_("\r\n=== done ===\r\n");
    GPIO_OUT = 0x600D0000u;
    for (;;) {
        for (volatile uint32_t d = 0; d < 2000000u; d++) { }
        GPIO_OUT ^= 0x10u;
    }
}
