// Minimal blink demo for the riscv-veryl FPGA build.
// Writes a rotating bit pattern to the GPIO output (mapped at 0xA0000000).
//
// The reset vector lives at 0x00000000 and just jumps to `start`. We don't
// implement traps yet, so the other entries also jump to `start`.

#include <stdint.h>

extern void __attribute__((naked))
__attribute__((section(".isr_vector"))) isr_vector(void)
{
    asm volatile ("j start");  // 0x00 reset
    asm volatile ("j start");  // 0x04 unused
    asm volatile ("j start");  // 0x08 unused
    asm volatile ("j start");  // 0x0c unused
    asm volatile ("j start");  // 0x10 unused
    asm volatile ("j start");  // 0x14 unused
    asm volatile ("j start");  // 0x18 unused
    asm volatile ("j start");  // 0x1c unused
}

void __attribute__((noreturn)) main(void);
extern uint32_t _bss_start;
extern uint32_t _bss_end;

static void init(void)
{
    uint32_t *bss_end = &_bss_end;
    for (volatile uint32_t *bss = &_bss_start; bss < bss_end; bss++) {
        *bss = 0;
    }
}

extern void __attribute__((naked)) start(void)
{
    asm volatile ("la sp, ramend");
    asm volatile ("addi sp, sp, -4");
    init();
    main();
}

static volatile uint32_t * const REG_GPIO_OUT = (volatile uint32_t *)0xA0000000;

// UART memory-mapped registers (see src/uart.veryl).
//   +0x0 DATA   : write[7:0] → TX FIFO; read → {15'b0, rxValid, 8'b0, rxData}
//   +0x4 STATUS : read → {30'b0, rxValid, txReady}
static volatile uint32_t * const REG_UART_DATA   = (volatile uint32_t *)0xA0001000;
static volatile uint32_t * const REG_UART_STATUS = (volatile uint32_t *)0xA0001004;

#define UART_STATUS_TX_READY  (1u << 0)
#define UART_STATUS_RX_VALID  (1u << 1)
#define UART_DATA_RX_VALID    (1u << 16)

// SysInfo memory-mapped registers (see src/sys_info.veryl).
//   +0x0 CYCLE : 32-bit free-running counter (1 tick per CPU clock)
//   +0x4 FREQ  : CPU clock frequency in Hz (constant)
static volatile uint32_t * const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000;
static volatile uint32_t * const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004;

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

// Drain any pending RX byte and echo it back. Called from the LED-tick
// wait loop so loopback keeps running while we're idling for 250 ms.
static void uart_service(void)
{
    uint32_t rx = *REG_UART_DATA;
    if (rx & UART_DATA_RX_VALID) {
        uart_putc((char)(rx & 0xffu));
    }
}

void __attribute__((noreturn)) main(void)
{
    const uint32_t LED_BITS = 6;
    uint32_t led_out = 1;

    uart_puts("\r\nriscv-veryl bootrom: UART loopback ready (115200 8N1)\r\n");

    // 250 ms in cycles. Read the freq register once so the same binary
    // works regardless of the synthesized CLOCK_FREQ_HZ.
    const uint32_t tick_cycles = *REG_SYSINFO_FREQ / 4u;
    uint32_t next_tick = *REG_SYSINFO_CYCLE + tick_cycles;

    for (;;) {
        // Service the UART continuously — don't block while waiting for
        // the LED tick.
        uart_service();

        // Wrap-safe deadline check: the counter is 32-bit and wraps
        // every ~159 s at 27 MHz. Casting the difference to signed
        // means "now - next >= 0" fires correctly across the wrap.
        if ((int32_t)(*REG_SYSINFO_CYCLE - next_tick) >= 0) {
            led_out = (led_out << 1) | (led_out >> (LED_BITS - 1));
            led_out &= (1u << LED_BITS) - 1u;
            *REG_GPIO_OUT = led_out;
            next_tick += tick_cycles;
        }
    }
}
