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
        puts_(" id "); puthex(eth_mdio_read((uint32_t)phy, 2), 4); puthex(eth_mdio_read((uint32_t)phy, 3), 4);
        puts_(" link "); puts_(eth_link_up((uint32_t)phy) ? "up" : "down");
        puts_("\r\n");
    }
    puts_("[ethecho] echoing\r\n");
    for (;;) {
        int n = eth_recv(buf, sizeof buf);
        if (n == -1) {
            continue;
        }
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
