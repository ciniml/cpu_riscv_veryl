// Ethernet echo test program for the Tang Primer 20K (loaded through the
// bootrom's UART window; fits the 4 KiB user region).
//
// Reflects every received frame with a good FCS: destination and source
// MAC swapped, everything else unchanged. Prints the PHY id / link state
// once and then a counter line every 256 frames (rx / echoed / bad-FCS /
// too-long) so the host script (tools/ethtest.py) can cross-check.
#include <stdint.h>
#include "uart16550.h"
#include "eth.h"

static void putc_(char c) { uart16550_putc(c); }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex(uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0; i--) {
        uint32_t d = (v >> (4 * i)) & 0xF;
        putc_(d < 10 ? '0' + d : 'a' + d - 10);
    }
}

static uint8_t buf[1536] __attribute__((aligned(4)));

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
    uint32_t rx = 0, echoed = 0, bad = 0, dropped = 0;
    puts_("\r\n[ethecho] phy ");
    int phy = eth_phy_find();
    if (phy < 0) {
        puts_("not found\r\n");
    } else {
        puthex((uint32_t)phy, 2);
        eth_phy_init((uint32_t)phy);
        for (int w = 0; w < 30; w++) { if (eth_link_up((uint32_t)phy)) break; for (volatile int d = 0; d < 300000; d++) { } }
        puts_(" id "); puthex(eth_mdio_read((uint32_t)phy, 2), 4); puthex(eth_mdio_read((uint32_t)phy, 3), 4);
        puts_(" link "); puts_(eth_link_up((uint32_t)phy) ? "up" : "down");
        puts_("\r\n[ethecho] regs");
        for (uint32_t r = 0; r < 32; r++) {
            if (r == 6) r = 16;
            putc_(' '); puthex(r, 2); putc_('='); puthex(eth_mdio_read((uint32_t)phy, r), 4);
        }
        puts_("\r\n");
    }
    puts_("[ethecho] echoing\r\n");
    for (;;) {
        int n = eth_recv(buf, sizeof buf);
        if (n == -1) {
            continue;
        }
        if (rx + bad < 8u && n > 0) {
            puts_("[rx len="); puthex((uint32_t)n, 4); puts_(" seq="); puthex(((uint32_t)buf[14] << 24) | ((uint32_t)buf[15] << 16) | ((uint32_t)buf[16] << 8) | buf[17], 8);
            puts_(" last2="); puthex(buf[n - 2], 2); puthex(buf[n - 1], 2); puts_("]\r\n");
        }
        if (rx + bad < 64u) putc_(n == -2 ? 'b' : 'r');
        if (n == -2) {
            bad++;
        } else {
            rx++;
            if (n >= 14) {
                for (int i = 0; i < 6; i++) {
                    uint8_t t = buf[i]; buf[i] = buf[6 + i]; buf[6 + i] = t;
                }
                while (eth_send(buf, (uint32_t)n) != 0) { }
                echoed++;
                if (rx < 64u) putc_('e');
            } else {
                dropped++;
            }
        }
        if (((rx + bad) & 0xFFu) == 0u) {
            puts_("[ethecho] rx="); puthex(rx, 8); puts_(" echo="); puthex(echoed, 8);
            puts_(" bad="); puthex(bad, 8); puts_(" drop="); puthex(dropped, 8);
            puts_(" hwerr="); puthex(ETH_RX_STATUS_ERRORS(ETH_RX_STATUS), 2); puts_("\r\n");
        }
    }
}
