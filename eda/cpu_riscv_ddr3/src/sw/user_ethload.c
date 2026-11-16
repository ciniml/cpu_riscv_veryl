// Ethernet boot-image loader for the Tang Primer 20K (loaded through the
// bootrom's UART window, <= 4 KiB). Host side: tools/ethload.py.
//
// Two transports carry the same messages:
//   raw Ethernet, EtherType 0x88B5 (payload at frame offset 14; needs a raw
//     socket on the host) — the original;
//   UDP/IPv4, port 7331 (payload at frame offset 42): the board answers ARP
//     for ETHLOAD_IP (default 192.168.37.2, MAC 02:52:56:45:54:48) and also
//     accepts datagrams sent to a broadcast IP, so the host needs nothing but
//     an ordinary UDP socket (`tools/ethload.py --udp 192.168.37.2 sd.img`).
//
// Messages start with the magic "RVLD" + a type byte (integers little-endian):
//   host -> board  DATA (1): seq u32, addr u32, len u16, pad[3], payload[len] (payload at message offset 18)
//                  END  (2): entry u32, a1 u32, nseg u8, then nseg x {addr u32, len u32, crc32 u32}
//   board -> host  ACK  (0x81): seq u32
//                  DONE (0x82): nseg u8, ok[nseg] (1 = CRC matched)
// Every DATA is written to `addr` and acknowledged; END makes the board
// verify each segment's CRC-32 over DDR3, reply DONE, and if all match,
// fence.i and jump to `entry` with a0 = 0, a1 = `a1` (like the SD boot).
#include <stdint.h>
#include "uart16550.h"
#include "eth.h"

#define ETHERTYPE_RAW 0x88B5u
#define UDP_PORT      7331u
#ifndef ETHLOAD_IP
#define ETHLOAD_IP 0xC0A82502u          // 192.168.37.2
#endif
static const uint8_t board_mac[6] = {0x02, 0x52, 0x56, 0x45, 0x54, 0x48};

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
static inline uint32_t rd32be(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static inline void wr32be(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static inline void wr16be(uint8_t *p, uint32_t v) { p[0] = v >> 8; p[1] = v; }

static uint32_t csum16(const uint8_t *p, uint32_t len)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i + 1 < len; i += 2) s += ((uint32_t)p[i] << 8) | p[i + 1];
    if (len & 1u) s += (uint32_t)p[len - 1] << 8;
    while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
    return ~s & 0xFFFFu;
}

static void send_padded(uint32_t len)
{
    if (len < 60) { for (uint32_t i = len; i < 60; i++) buf[i] = 0; len = 60; }
    while (eth_send(buf, len) != 0) { }
}

// Reply with the message (type + body already at buf[msg_off + 4 ..]) over
// the transport the request came on. msg_off = 14 (raw) or 42 (UDP).
static void reply(uint32_t msg_off, uint32_t type, uint32_t body_len)
{
    buf[msg_off + 4] = (uint8_t)type;
    uint32_t mlen = 5 + body_len;
    if (msg_off == 14u) {
        for (int i = 0; i < 6; i++) { uint8_t t = buf[i]; buf[i] = buf[6 + i]; buf[6 + i] = t; }
    } else {
        // Ethernet: to the sender, from us
        for (int i = 0; i < 6; i++) { buf[i] = buf[6 + i]; buf[6 + i] = board_mac[i]; }
        // IPv4 header
        uint32_t src_ip = rd32be(&buf[26]);
        uint32_t sport = ((uint32_t)buf[34] << 8) | buf[35];
        buf[14] = 0x45; buf[15] = 0;
        wr16be(&buf[16], 20 + 8 + mlen);
        buf[18] = 0; buf[19] = 0; buf[20] = 0; buf[21] = 0;   // id, flags/frag
        buf[22] = 64; buf[23] = 17;                            // ttl, UDP
        buf[24] = 0; buf[25] = 0;
        wr32be(&buf[26], ETHLOAD_IP);
        wr32be(&buf[30], src_ip);
        wr16be(&buf[24], csum16(&buf[14], 20));
        // UDP header (checksum 0 = none)
        wr16be(&buf[34], UDP_PORT);
        wr16be(&buf[36], sport);
        wr16be(&buf[38], 8 + mlen);
        buf[40] = 0; buf[41] = 0;
    }
    send_padded(msg_off + mlen);
}

// ARP request for our IP -> reply
static void arp_reply(void)
{
    if (rd32be(&buf[38]) != ETHLOAD_IP) return;
    for (int i = 0; i < 6; i++) { buf[i] = buf[6 + i]; buf[6 + i] = board_mac[i]; }
    buf[21] = 2;                                                    // opcode: reply
    for (int i = 0; i < 10; i++) buf[32 + i] = buf[22 + i];        // target = requester
    for (int i = 0; i < 6; i++) buf[22 + i] = board_mac[i];
    wr32be(&buf[28], ETHLOAD_IP);
    send_padded(42);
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
    puts_(", waiting (EtherType 88B5 or UDP "); puthex(ETHLOAD_IP, 8); puts_(":7331)\r\n");
    uint32_t frames = 0;
    for (;;) {
        int n = eth_recv(buf, sizeof buf);
        if (n < 42) continue;
        uint32_t et = ((uint32_t)buf[12] << 8) | buf[13];
        uint32_t off;
#ifdef ETHLOAD_DEBUG
        if ((et == 0x0800u || et == 0x0806u) && frames < 64u) { frames++; puts_("[rx] et="); puthex(et, 4); puts_(" n="); puthex((uint32_t)n, 4); puts_(" ip="); puthex(rd32be(&buf[30]), 8); puts_(" port="); puthex(((uint32_t)buf[36] << 8) | buf[37], 4); puts_("\r\n"); }
#endif
        if (et == ETHERTYPE_RAW) {
            off = 14;
        } else if (et == 0x0806u) {
            if (buf[21] == 1u) arp_reply();
            continue;
        } else if (et == 0x0800u && buf[14] == 0x45u && buf[23] == 17u
                   && (rd32be(&buf[30]) == ETHLOAD_IP || buf[33] == 0xFFu)
                   && ((uint32_t)buf[36] << 8 | buf[37]) == UDP_PORT) {
            off = 42;
        } else {
            continue;
        }
        const uint8_t *m = &buf[off];
        if ((uint32_t)n < off + 5u || m[0] != 'R' || m[1] != 'V' || m[2] != 'L' || m[3] != 'D') continue;
        if (m[4] == 1u && (uint32_t)n >= off + 18u) {
            uint32_t seq = rd32(&m[5]), addr = rd32(&m[9]);
            uint32_t len = m[13] | ((uint32_t)m[14] << 8);
            if (off + 18u + len <= (uint32_t)n && addr >= 0x80000000u) {
                const uint8_t *src = &m[18];             // word aligned (buf is, off is 14+18 or 42+18)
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
            wr32(&buf[off + 5], seq);
            reply(off, 0x81u, 4);
        } else if (m[4] == 2u && (uint32_t)n >= off + 14u) {
            uint32_t entry = rd32(&m[5]), a1 = rd32(&m[9]);
            uint32_t nseg = m[13];
            uint32_t all_ok = 1;
            uint8_t ok[8];
            if (nseg > 8u) nseg = 8u;
            puts_("\r\n[ethload] END: verifying ");
            for (uint32_t s = 0; s < nseg; s++) {
                const uint8_t *d = &m[14 + 12 * s];
                uint32_t addr = rd32(d), len = rd32(d + 4), want = rd32(d + 8);
                uint32_t got = crc_mem(addr, len);
                ok[s] = got == want;
                if (!ok[s]) all_ok = 0;
                puthex(addr, 8); putc_(ok[s] ? '+' : '!'); putc_(' ');
            }
            buf[off + 5] = (uint8_t)nseg;
            for (uint32_t s = 0; s < nseg; s++) buf[off + 6 + s] = ok[s];
            reply(off, 0x82u, 1 + nseg);
            if (all_ok) {
#if defined(RDCAL_DE) || defined(RDCAL_DO)
                // Diagnostic: shift the DDR3 read-capture slots (RD_CAL
                // software override) before starting the image.
#ifndef RDCAL_DE
#define RDCAL_DE 0
#endif
#ifndef RDCAL_DO
#define RDCAL_DO 0
#endif
                {
                    volatile uint32_t *rdcal = (volatile uint32_t *)0xA0007004u;
                    uint32_t v = *rdcal;
                    uint32_t se = ((v & 0x3Fu) + RDCAL_DE) & 0x3Fu, so = (((v >> 16) & 0x3Fu) + RDCAL_DO) & 0x3Fu;
                    *rdcal = so << 16 | (v & 0xF00u) | se;
                    puts_("rdcal "); puthex(v, 8); puts_(" -> "); puthex(*rdcal, 8); puts_("\r\n");
                }
#endif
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
