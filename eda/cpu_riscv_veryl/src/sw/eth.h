// EthMac (src/eth_mac.veryl) driver for bare-metal programs: PIO + FIFO
// frame send/receive and MDIO bit-banging. See doc/ethernet.md.
#ifndef ETH_H
#define ETH_H

#include <stdint.h>

#ifndef ETH_BASE
#define ETH_BASE 0xA0009000u
#endif
#define ETH_TX_DATA   (*(volatile uint32_t *)(ETH_BASE + 0x00))
#define ETH_TX_CTRL   (*(volatile uint32_t *)(ETH_BASE + 0x04))
#define ETH_TX_STATUS (*(volatile uint32_t *)(ETH_BASE + 0x08))
#define ETH_RX_STATUS (*(volatile uint32_t *)(ETH_BASE + 0x0C))
#define ETH_RX_DATA   (*(volatile uint32_t *)(ETH_BASE + 0x10))
#define ETH_RX_CTRL   (*(volatile uint32_t *)(ETH_BASE + 0x14))
#define ETH_MDIO      (*(volatile uint32_t *)(ETH_BASE + 0x18))
#define ETH_IRQ       (*(volatile uint32_t *)(ETH_BASE + 0x1C))

#define ETH_TX_STATUS_FREE(s)   ((s) & 0xFFFu)
#define ETH_TX_STATUS_BUSY      (1u << 16)
#define ETH_TX_STATUS_REC_FULL  (1u << 17)
#define ETH_TX_STATUS_OVF       (1u << 18)
#define ETH_RX_STATUS_LEN(s)    ((s) & 0x7FFu)
#define ETH_RX_STATUS_AVAIL     (1u << 15)
#define ETH_RX_STATUS_FCS_OK    (1u << 16)
#define ETH_RX_STATUS_ERRORS(s) ((s) >> 24)
#define ETH_MDIO_MDC    (1u << 0)
#define ETH_MDIO_OUT    (1u << 1)
#define ETH_MDIO_OE     (1u << 2)
#define ETH_MDIO_IN     (1u << 3)
#define ETH_MDIO_RST_N  (1u << 4)

#define ETH_MAX_FRAME 1518u

// Send one frame (dst/src/type/payload, no FCS). Returns 0 on success,
// -1 if it does not fit / the record FIFO is full right now.
static inline int eth_send(const uint8_t *buf, uint32_t len)
{
    uint32_t st = ETH_TX_STATUS;
    if (len > ETH_MAX_FRAME || ETH_TX_STATUS_FREE(st) < len || (st & ETH_TX_STATUS_REC_FULL)) {
        return -1;
    }
    uint32_t i = 0;
    if (((uintptr_t)buf & 3u) == 0u) {
        const uint32_t *w = (const uint32_t *)buf;
        for (; i + 4u <= len; i += 4u) {
            ETH_TX_DATA = *w++;
        }
    }
    for (; i < len; i++) {
        *(volatile uint8_t *)(ETH_BASE + 0x00) = buf[i];
    }
#ifdef ETH_TX_EXTRA_BYTE
    // experiment: push one dummy byte after the frame (excluded by the commit length)
    *(volatile uint8_t *)(ETH_BASE + 0x00) = 0xA5u;
#endif
    ETH_TX_CTRL = len;
    return 0;
}

// Poll for a received frame. Returns its length (FCS stripped) and copies
// up to `max` bytes into buf (the rest of the frame is dropped), or -1 if
// none is pending, or -2 for a frame with a bad FCS (it is discarded).
static inline int eth_recv(uint8_t *buf, uint32_t max)
{
    uint32_t st = ETH_RX_STATUS;
    if (!(st & ETH_RX_STATUS_AVAIL)) {
        return -1;
    }
    uint32_t len = ETH_RX_STATUS_LEN(st);
    if (!(st & ETH_RX_STATUS_FCS_OK)) {
        ETH_RX_CTRL = 1;
        return -2;
    }
    uint32_t n = len < max ? len : max;
    uint32_t i = 0;
    if (((uintptr_t)buf & 3u) == 0u) {
        uint32_t *w = (uint32_t *)buf;
        for (; i + 4u <= n; i += 4u) {
            *w++ = ETH_RX_DATA;
        }
    }
    if (i < n) {
        uint32_t last = ETH_RX_DATA;
        for (; i < n; i++) {
            buf[i] = (uint8_t)(last & 0xFFu);
            last >>= 8;
        }
    }
    ETH_RX_CTRL = 1;
    return (int)len;
}

// ---- MDIO (clause 22), bit-banged; MDC ~ a few hundred kHz at 27 MHz ----
static inline void eth_mdio_delay(void) { for (volatile int i = 0; i < 8; i++) { } }
static inline void eth_mdio_clk(uint32_t bits)
{
    ETH_MDIO = bits;                  eth_mdio_delay();
    ETH_MDIO = bits | ETH_MDIO_MDC;   eth_mdio_delay();
}
static inline void eth_mdio_out_bits(uint32_t v, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        eth_mdio_clk(ETH_MDIO_RST_N | ETH_MDIO_OE | (((v >> i) & 1u) ? ETH_MDIO_OUT : 0u));
    }
}
static inline uint32_t eth_mdio_read(uint32_t phy, uint32_t reg)
{
    eth_mdio_out_bits(0xFFFFFFFFu, 32);                      // preamble
    eth_mdio_out_bits((0x6u << 10) | (phy << 5) | reg, 14);  // ST=01 OP=10 PHYAD REGAD
    eth_mdio_clk(ETH_MDIO_RST_N);                             // turnaround: released (Z)
    eth_mdio_clk(ETH_MDIO_RST_N);                             // turnaround: PHY drives 0
    uint32_t v = 0;
    for (int i = 0; i < 16; i++) {
        ETH_MDIO = ETH_MDIO_RST_N; eth_mdio_delay();
        v = (v << 1) | ((ETH_MDIO & ETH_MDIO_IN) ? 1u : 0u);
        ETH_MDIO = ETH_MDIO_RST_N | ETH_MDIO_MDC; eth_mdio_delay();
    }
    ETH_MDIO = ETH_MDIO_RST_N;
    return v;
}
static inline void eth_mdio_write(uint32_t phy, uint32_t reg, uint32_t val)
{
    eth_mdio_out_bits(0xFFFFFFFFu, 32);
    eth_mdio_out_bits((0x5u << 10) | (phy << 5) | reg, 14);  // ST=01 OP=01
    eth_mdio_out_bits(0x2u, 2);                               // TA = 10
    eth_mdio_out_bits(val, 16);
    ETH_MDIO = ETH_MDIO_RST_N;
}
// Find the PHY address (first one whose BMSR is not 0/0xFFFF), -1 if none.
static inline int eth_phy_find(void)
{
    for (uint32_t a = 0; a < 32; a++) {
        uint32_t bmsr = eth_mdio_read(a, 1);
        if (bmsr != 0u && bmsr != 0xFFFFu) return (int)a;
    }
    return -1;
}
// Soft-reset the PHY and (re)start auto-negotiation. Clears any loopback /
// forced mode left by a previous program (the FPGA's reset pulse alone is
// too short to reset an RTL8201F). Returns when the reset bit clears.
static inline void eth_phy_init(uint32_t phy)
{
    eth_mdio_write(phy, 0, 0x8000u);                       // BMCR: soft reset
    for (int i = 0; i < 200; i++) {
        for (volatile int d = 0; d < 20000; d++) { }
        if ((eth_mdio_read(phy, 0) & 0x8000u) == 0u) break;
    }
    eth_mdio_write(phy, 0, 0x1200u);                       // AN enable + restart AN
}
static inline int eth_link_up(uint32_t phy)
{
    (void)eth_mdio_read(phy, 1);                   // latched-low bit: read twice
    return (eth_mdio_read(phy, 1) & 0x0004u) != 0u;
}

#endif
