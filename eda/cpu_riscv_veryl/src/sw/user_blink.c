// Sample user program — uploaded over UART by the bootrom and entered
// at 0x1000. Mirrors bootrom.c's main loop but rotates the lit LED in
// the *opposite* direction so a successful load is visible at a glance:
// the bit that was walking "up" (0 → 1 → 2 → ...) now walks "down".
//
// The UART loopback is preserved so the link stays usable.

#include <stdint.h>

static volatile uint32_t * const REG_GPIO_OUT      = (volatile uint32_t *)0xA0000000;
static volatile uint32_t * const REG_UART_DATA     = (volatile uint32_t *)0xA0001000;
static volatile uint32_t * const REG_UART_STATUS   = (volatile uint32_t *)0xA0001004;
static volatile uint32_t * const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000;
static volatile uint32_t * const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004;

#define UART_STATUS_TX_READY  (1u << 0)
#define UART_DATA_RX_VALID    (1u << 16)

static void uart_putc(char c)
{
    while ((*REG_UART_STATUS & UART_STATUS_TX_READY) == 0) { }
    *REG_UART_DATA = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s) {
        uart_putc(*s++);
    }
}

void __attribute__((noreturn)) main(void);

extern uint32_t _bss_start;
extern uint32_t _bss_end;

// Entry stub — must be the very first byte of the image so that the
// bootrom's `((void(*)(void))0x0000)()` call lands here. Sets up the
// stack at the top of the BSRAM (0x2000), zero-fills .bss (the linker
// places it in the upper half — stale bootrom bytes after UART load),
// then jumps to main.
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
    const uint32_t LED_BITS = 6;
    // Start with the topmost LED lit so the first transition visibly
    // moves "down" relative to the bootrom pattern.
    uint32_t led_out = 1u << (LED_BITS - 1);
    *REG_GPIO_OUT = led_out;

    uart_puts("\r\nuser_blink: reverse LED rotation @ 0x1000\r\n");

    const uint32_t tick_cycles = *REG_SYSINFO_FREQ / 4u; // 250 ms
    uint32_t next_tick = *REG_SYSINFO_CYCLE + tick_cycles;

    for (;;) {
        // Keep the loopback alive while waiting for the next tick.
        uint32_t rx = *REG_UART_DATA;
        if (rx & UART_DATA_RX_VALID) {
            uart_putc((char)(rx & 0xffu));
        }

        if ((int32_t)(*REG_SYSINFO_CYCLE - next_tick) >= 0) {
            // Reverse rotation: shift right, wrap LSB → MSB.
            led_out = (led_out >> 1) | ((led_out & 1u) << (LED_BITS - 1));
            led_out &= (1u << LED_BITS) - 1u;
            *REG_GPIO_OUT = led_out;
            next_tick += tick_cycles;
        }
    }
}
