// Bootrom for the riscv-veryl FPGA build.
// Walks an LED while listening for the UART download protocol; on
// "LOAD"+<le32 length>+<bytes> it writes the image into 0x0000 and
// jumps there.
//
// Memory layout (see link.ld):
//   0x0000-0x000F : .isr_vector — reset vector at 0x0000 jumps to
//                   _boot_start (which lives at 0x1000+). After a
//                   successful UART load this region is overwritten by
//                   the user image's reset stub.
//   0x0010-0x0FFF : zero-padded; UART load destination
//   0x1000-0x1FFF : bootrom .text/.rodata/.data/.bss + stack
//                   (the upper 4 KiB is also reused as the user's
//                   .bss + stack once control transfers).
//
// Traps aren't implemented yet, so every isr_vector slot just jumps to
// _boot_start as a placeholder.

#include <stdint.h>

// Reset vector — a single `j _boot_start` lives at 0x00000000. We don't
// implement any traps yet, so no further entries are needed; bytes
// 0x04..0x0F are zero-padded by the linker / objcopy and don't matter
// (they get overwritten by the user image's reset stub on UART load).
extern void __attribute__((naked))
__attribute__((section(".isr_vector"))) isr_vector(void)
{
    asm volatile ("j _boot_start");  // 0x00 reset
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

extern void __attribute__((naked)) _boot_start(void)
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

// User-program region (lower 4 KiB of the 8 KiB BSRAM, see link.ld /
// user.ld). A program received over UART is written here and then
// jumped to. The first 16 B of this region overlap with the bootrom's
// .isr_vector — UART load deliberately overwrites it with the user's
// own reset stub.
#define USER_LOAD_ADDR  0x00000000u
#define USER_LOAD_SIZE  0x00001000u  // 4 KiB

// Block until a byte arrives on the UART and return it. Reading DATA
// also pops the RX FIFO.
static uint8_t uart_getc(void)
{
    for (;;) {
        uint32_t rx = *REG_UART_DATA;
        if (rx & UART_DATA_RX_VALID) {
            return (uint8_t)(rx & 0xffu);
        }
    }
}

// Receive a 32-bit length, little-endian.
static uint32_t uart_get_u32_le(void)
{
    uint32_t v = (uint32_t)uart_getc();
    v |= ((uint32_t)uart_getc()) << 8;
    v |= ((uint32_t)uart_getc()) << 16;
    v |= ((uint32_t)uart_getc()) << 24;
    return v;
}

// Drain a pending RX byte and echo it; if a 4-byte "LOAD" magic is
// matched, enter download mode (returns 1 — caller jumps to the user
// program). Returns 0 if no byte was pending or no full magic was seen.
//
// We require the multi-byte magic instead of a single 'L' so that
// power-up transients on the UART RX line — which can produce one or
// two stray bytes before the host opens the port — cannot accidentally
// drop us into download mode and freeze the LED loop.
//
// Download protocol (PC → MCU):
//   PC sends "LOAD"
//   MCU replies "READY\r\n"
//   PC sends 4-byte little-endian length N (0 < N <= USER_LOAD_SIZE)
//   PC sends N bytes of program image
//   MCU writes them sequentially starting at USER_LOAD_ADDR (= 0x0000)
//   MCU replies "OK\r\n" and jumps to USER_LOAD_ADDR
// On any size error the MCU replies "ERR\r\n" and stays in the loop.
//
// `magic_idx` tracks how many magic bytes have matched so far. It
// persists across calls so the four bytes can arrive across separate
// `uart_service` invocations (with LED-tick checks in between).
static int uart_service(void)
{
    static const char MAGIC[4] = {'L', 'O', 'A', 'D'};
    static uint32_t magic_idx = 0;

    uint32_t rx = *REG_UART_DATA;
    if ((rx & UART_DATA_RX_VALID) == 0) {
        return 0;
    }
    char c = (char)(rx & 0xffu);

    // Match the magic byte-by-byte; on mismatch reset and echo the byte.
    if (c == MAGIC[magic_idx]) {
        magic_idx++;
        if (magic_idx < 4u) {
            return 0;
        }
        // Full "LOAD" matched — enter download mode.
        magic_idx = 0;
        uart_puts("\r\nREADY\r\n");
        uint32_t length = uart_get_u32_le();
        if (length == 0u || length > USER_LOAD_SIZE) {
            uart_puts("ERR\r\n");
            return 0;
        }
        volatile uint8_t *dst = (volatile uint8_t *)USER_LOAD_ADDR;
        for (uint32_t i = 0; i < length; i++) {
            dst[i] = uart_getc();
        }
        uart_puts("OK\r\n");
        return 1;
    }
    magic_idx = 0;
    // Default: echo the byte back (loopback behaviour).
    uart_putc(c);
    return 0;
}

static __attribute__((noreturn)) void jump_to_user(void)
{
    void (*entry)(void) = (void (*)(void))USER_LOAD_ADDR;
    entry();
    for (;;) { } // unreachable; user program is __attribute__((noreturn))-style
}

void __attribute__((noreturn)) main(void)
{
    const uint32_t LED_BITS = 6;
    uint32_t led_out = 1;

    uart_puts("\r\nriscv-veryl bootrom\r\n"
              "  UART 115200 8N1, loopback active\r\n"
              "  Send \"LOAD\"+<le32 length>+<bytes> to load a program at 0x0000\r\n");

    // 250 ms in cycles. Read the freq register once so the same binary
    // works regardless of the synthesized CLOCK_FREQ_HZ.
    const uint32_t tick_cycles = *REG_SYSINFO_FREQ / 4u;
    uint32_t next_tick = *REG_SYSINFO_CYCLE + tick_cycles;

    for (;;) {
        // Service the UART (echo / handle 'L') continuously so loopback
        // and the loader prompt stay responsive while we wait for ticks.
        if (uart_service()) {
            jump_to_user();
        }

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
