// Raw-Ethernet boot-image loader for the Tang Primer 20K (loaded through
// the bootrom's UART window, <= 4 KiB). Host side: tools/ethload.py.
//
// Frames use EtherType 0x88B5 and start with the magic "RVLD" + a type
// byte after the 14-byte Ethernet header (all integers little-endian):
//   host -> board  DATA (1): seq u32, addr u32, len u16, pad[3], payload[len] (payload at frame offset 32)
//                  END  (2): entry u32, a1 u32, nseg u8, then nseg x {addr u32, len u32, crc32 u32}
//   board -> host  ACK  (0x81): seq u32
//                  DONE (0x82): nseg u8, ok[nseg] (1 = CRC matched)
// Every DATA is written to `addr` and acknowledged; END makes the board
// verify each segment's CRC-32 over DDR3, reply DONE, and if all match,
// fence.i and jump to `entry` with a0 = 0, a1 = `a1` (like the SD boot).
#include <stdint.h>
#include "uart16550.h"
#include "eth.h"

#define ETHERTYPE 0x88B5u

static void putc_(char c) { uart16550_putc(c); }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex(uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0; i--) {
        uint32_t d = (v >> (4 * i)) & 0xF;
        putc_(d < 10 ? '0' + d : 'a' + d - 10);
    }
}

static uint8_t  buf[1536] __attribute__((aligned(4)));
static uint32_t crc_table[256];

static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crc_table[n] = c;
    }
}
static uint32_t crc_mem(uint32_t addr, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)addr;
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) c = crc_table[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return ~c;
}
static inline uint32_t rd32(const uint8_t *p) { return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

// reply: swap MACs, keep the EtherType, type byte + body
static void reply(uint32_t type, uint32_t body_len)
{
    for (int i = 0; i < 6; i++) { uint8_t t = buf[i]; buf[i] = buf[6 + i]; buf[6 + i] = t; }
    buf[18] = (uint8_t)type;
    uint32_t len = 19 + body_len;
    if (len < 60) { for (uint32_t i = len; i < 60; i++) buf[i] = 0; len = 60; }
    while (eth_send(buf, len) != 0) { }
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
    crc_init();
    int phy = eth_phy_find();
    if (phy >= 0) { eth_phy_init((uint32_t)phy); for (int w = 0; w < 30; w++) { if (eth_link_up((uint32_t)phy)) break; for (volatile int d = 0; d < 300000; d++) { } } }
    puts_("\r\n[ethload] phy "); puthex((uint32_t)phy, 2); puts_(phy >= 0 && eth_link_up((uint32_t)phy) ? " link up" : " no link");
    puts_(", waiting for frames (EtherType 88B5)\r\n");
    uint32_t frames = 0;
    for (;;) {
        int n = eth_recv(buf, sizeof buf);
        if (n < 19 || buf[12] != (ETHERTYPE >> 8) || buf[13] != (ETHERTYPE & 0xFFu)
            || buf[14] != 'R' || buf[15] != 'V' || buf[16] != 'L' || buf[17] != 'D') {
            continue;
        }
        if (buf[18] == 1u && n >= 32) {
            uint32_t seq = rd32(&buf[19]), addr = rd32(&buf[23]);
            uint32_t len = buf[27] | ((uint32_t)buf[28] << 8);
            if (32u + len <= (uint32_t)n && addr >= 0x80000000u) {
                const uint8_t *src = &buf[32];             // word aligned (buf is)
                uint8_t *dst = (uint8_t *)addr;
                uint32_t i = 0;
                if ((addr & 3u) == 0u) {
                    const uint32_t *sw = (const uint32_t *)src;
                    uint32_t *dw = (uint32_t *)dst;
                    for (; i + 4u <= len; i += 4u) *dw++ = *sw++;
                }
                for (; i < len; i++) dst[i] = src[i];
                frames++;
                if ((frames & 0x3FFu) == 0u) { putc_('.'); }
            }
            wr32(&buf[19], seq);
            reply(0x81u, 4);
        } else if (buf[18] == 2u && n >= 28) {
            uint32_t entry = rd32(&buf[19]), a1 = rd32(&buf[23]);
            uint32_t nseg = buf[27];
            uint32_t all_ok = 1;
            uint8_t ok[8];
            if (nseg > 8u) nseg = 8u;
            puts_("\r\n[ethload] END: verifying ");
            for (uint32_t s = 0; s < nseg; s++) {
                const uint8_t *d = &buf[28 + 12 * s];
                uint32_t addr = rd32(d), len = rd32(d + 4), want = rd32(d + 8);
                uint32_t got = crc_mem(addr, len);
                ok[s] = got == want;
                if (!ok[s]) all_ok = 0;
                puthex(addr, 8); putc_(ok[s] ? '+' : '!'); putc_(' ');
            }
            buf[19] = (uint8_t)nseg;
            for (uint32_t s = 0; s < nseg; s++) buf[20 + s] = ok[s];
            reply(0x82u, 1 + nseg);
            if (all_ok) {
                puts_("ok, jumping\r\n");
                while (!(UART16550_LSR & 0x40u)) { }
                asm volatile (
                    "fence.i\n"
                    "mv a0, zero\n"
                    "mv a1, %0\n"
                    "jr %1\n"
                    : : "r"(a1), "r"(entry) : "a0", "a1"
                );
            }
            puts_("CRC mismatch\r\n");
        }
    }
}
