// Ethernet PHY-loopback self-test (Tang Primer 20K, UART-window program).
//
// Puts the RTL8201F into loopback (BMCR bit 14) so everything the MAC
// transmits comes straight back through the PHY's receive path, then
// sends frames of several lengths whose last byte sweeps 0x00..0xFF and
// compares each received copy byte for byte. Reports over the UART:
//   [lb] len=... last=.. : ok | LEN got .. | FCS bad | diff@pos exp got ...
// This isolates the MAC<->PHY RMII transmit interface from the cable and
// the host NIC.
#include <stdint.h>
#include "uart16550.h"
#include "eth.h"
#define ETH_DBG_CTRL (*(volatile uint32_t *)(ETH_BASE + 0x20))
#define ETH_DBG_DATA (*(volatile uint32_t *)(ETH_BASE + 0x24))
static uint32_t dumped = 0;

static void putc_(char c) { uart16550_putc(c); }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex(uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0; i--) {
        uint32_t d = (v >> (4 * i)) & 0xF;
        putc_(d < 10 ? '0' + d : 'a' + d - 10);
    }
}

static uint8_t tx[1536] __attribute__((aligned(4)));
static uint8_t rx[1536] __attribute__((aligned(4)));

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

static void delay(uint32_t n) { for (volatile uint32_t i = 0; i < n; i++) { } }

void __attribute__((noreturn)) main(void)
{
    puts_("\r\n[lb] phy ");
    int phy = eth_phy_find();
    if (phy < 0) { puts_("not found\r\n"); for (;;) { } }
    puthex((uint32_t)phy, 2);
    uint32_t bmcr = eth_mdio_read((uint32_t)phy, 0);
    puts_(" bmcr="); puthex(bmcr, 4);
    eth_mdio_write((uint32_t)phy, 0, 0x6100u);          // loopback, 100 Mb/s, full duplex, AN off
    delay(2000000);                                       // let the PHY settle
    puts_(" -> "); puthex(eth_mdio_read((uint32_t)phy, 0), 4);
    puts_("\r\n[lb] start\r\n");

    static const uint16_t lens[] = { 60, 61, 62, 63, 64, 100, 313, 538, 1000, 1514 };
    uint32_t total = 0, fails = 0;
    for (uint32_t li = 0; li < sizeof lens / sizeof lens[0]; li++) {
        uint32_t len = lens[li];
        for (uint32_t last = 0; last < 256; last += (len >= 1000 ? 17 : 1)) {
            for (uint32_t i = 0; i < len; i++) tx[i] = (uint8_t)(i * 7 + last + li);
            tx[len - 1] = (uint8_t)last;
            // drain anything pending
            while (eth_recv(rx, sizeof rx) != -1) { }
            ETH_DBG_CTRL = 1;                          // re-arm the TX trace
            while (eth_send(tx, len) != 0) { }
            int n; uint32_t guard = 0;
            // raw receive: deliver bad-FCS frames too (flag in fcsok)
            int fcsok = 1;
            do {
                uint32_t st = ETH_RX_STATUS;
                if (st & ETH_RX_STATUS_AVAIL) {
                    n = (int)ETH_RX_STATUS_LEN(st); fcsok = (st & ETH_RX_STATUS_FCS_OK) != 0;
                    uint32_t *w = (uint32_t *)rx;
                    for (int i = 0; i < n; i += 4) *w++ = ETH_RX_DATA;
                    ETH_RX_CTRL = 1;
                } else n = -1;
                guard++;
            } while (n == -1 && guard < 2000000u);
            if (n >= 0 && !fcsok) {
                puts_("[lb] len="); puthex(len, 4); puts_(" last="); puthex(last, 2); puts_(" : FCS bad, got len "); puthex((uint32_t)n, 4);
                puts_(" tail "); for (int i = (n >= 3 ? n - 3 : 0); i < n; i++) puthex(rx[i], 2); puts_("\r\n");
                n = -2;
            }
            total++;
            int bad = 0;
            if (n == -1) { puts_("[lb] len="); puthex(len, 4); puts_(" last="); puthex(last, 2); puts_(" : NO FRAME\r\n"); bad = 1; }
            else if (n == -2) { bad = 1; }
            else if ((uint32_t)n != len) { puts_("[lb] len="); puthex(len, 4); puts_(" last="); puthex(last, 2); puts_(" : LEN got "); puthex((uint32_t)n, 4); puts_("\r\n"); bad = 1; }
            else {
                for (uint32_t i = 0; i < len; i++) {
                    if (rx[i] != tx[i]) {
                        if (!bad) { puts_("[lb] len="); puthex(len, 4); puts_(" last="); puthex(last, 2); puts_(" :"); }
                        if (bad < 4) { puts_(" diff@"); puthex(i, 4); putc_('='); puthex(tx[i], 2); putc_('/'); puthex(rx[i], 2); }
                        bad++;
                    }
                }
                if (bad) puts_("\r\n");
            }
            if (bad) fails++;
            if (bad && dumped < 2) {
                dumped++;
                uint32_t c = ETH_DBG_CTRL;
                puts_("[trace] frozen="); puthex((c >> 8) & 1, 1); puts_(" wp="); puthex(c & 63, 2); puts_(" (st:dib:byte:txd:en)\r\n");
                for (uint32_t k = 0; k < 64; k++) {
                    uint32_t w = ETH_DBG_DATA & 0xFFFFu;
                    puthex(w >> 13, 1); putc_(':'); puthex((w >> 11) & 3, 1); putc_(':'); puthex((w >> 3) & 0xFF, 2); putc_(':'); puthex((w >> 1) & 3, 1); putc_(':'); puthex(w & 1, 1);
                    putc_((k & 7) == 7 ? '\n' : ' ');
                    if ((k & 7) == 7) putc_('\r');
                }
            }
        }
        puts_("[lb] len="); puthex(len, 4); puts_(" done, fails so far="); puthex(fails, 4); puts_("/"); puthex(total, 4); puts_("\r\n");
    }
    puts_("[lb] END fails="); puthex(fails, 4); puts_(" total="); puthex(total, 4); puts_("\r\n");
    eth_phy_init((uint32_t)phy);                          // leave the PHY in normal mode
    puts_("[lb] phy restored, bmcr="); puthex(eth_mdio_read((uint32_t)phy, 0), 4); puts_("\r\n");
    for (;;) { }
}
