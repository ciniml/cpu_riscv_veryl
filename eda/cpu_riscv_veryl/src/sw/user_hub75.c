// Sample user program — exercises the 64x32 HUB75 VRAM at 0xA000_5000.
// Uploaded over UART by the bootrom and entered at 0x0000.
//
// What you should see on the LED panel:
//   1. Top half: 8 vertical color stripes (8 cols each) cycling through
//      the full 3-bit palette (BLACK / BLUE / GREEN / CYAN / RED /
//      MAGENTA / YELLOW / WHITE). Confirms VRAM byte ordering + the bit
//      mapping bit2=R / bit1=G / bit0=B.
//   2. Bottom half: a single bouncing pixel whose colour is taken from
//      SW0..SW2 (SW0=R, SW1=G, SW2=B; switches are active-LOW when
//      pressed so "no switch pressed" yields white).
//
// SW3 cycles the bottom-half demo mode (bouncing dot / scanning line /
// checkerboard fade), pressed = next mode.
//
// SW7 freezes the animation while held.
//
// UART prints a one-line status (mode + frame count + cycles/frame) once
// per second.
//
// Address map (mirror of CLAUDE.md / src/dmem_decoder.veryl):
//   0xA000_5000 + row * PANEL_WIDTH + col  →  pixel byte (bit2=R/G/B)
// PANEL_WIDTH=64 / PANEL_HEIGHT=32 from src/hub75.veryl defaults.

#include <stdint.h>

static volatile uint32_t * const REG_GPIO_IN       = (volatile uint32_t *)0xA0000004;
static volatile uint32_t * const REG_UART_DATA     = (volatile uint32_t *)0xA0001000;
static volatile uint32_t * const REG_UART_STATUS   = (volatile uint32_t *)0xA0001004;
static volatile uint32_t * const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000;
static volatile uint32_t * const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004;
static volatile uint8_t  * const HUB75_VRAM        = (volatile uint8_t  *)0xA0005000;

#define UART_STATUS_TX_READY (1u << 0)

#define PANEL_WIDTH  64
#define PANEL_HEIGHT 64

// HUB75 pixel byte: bit2=R, bit1=G, bit0=B → 8 colors.
#define HC_BLACK   0x0
#define HC_BLUE    0x1
#define HC_GREEN   0x2
#define HC_CYAN    0x3
#define HC_RED     0x4
#define HC_MAGENTA 0x5
#define HC_YELLOW  0x6
#define HC_WHITE   0x7

#define NUM_MODES 3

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

// Shift-subtract divide-by-10 (RV32I has no hardware divide and we link
// with -nostdlib, so we can't lean on libgcc's __udivsi3 / __umodsi3).
static uint32_t div10(uint32_t v, uint32_t *rem_out)
{
    uint32_t q = 0;
    uint32_t rem = 0;
    for (int i = 31; i >= 0; i--) {
        rem = (rem << 1) | ((v >> i) & 1u);
        if (rem >= 10u) {
            rem -= 10u;
            q |= (1u << i);
        }
    }
    *rem_out = rem;
    return q;
}

static void uart_putu(uint32_t v)
{
    char buf[11];
    int  i = 0;
    if (v == 0) {
        uart_putc('0');
        return;
    }
    while (v > 0 && i < (int)sizeof(buf)) {
        uint32_t rem;
        v = div10(v, &rem);
        buf[i++] = (char)('0' + rem);
    }
    while (i-- > 0) {
        uart_putc(buf[i]);
    }
}

static inline void hub75_set(uint32_t row, uint32_t col, uint8_t color)
{
    HUB75_VRAM[row * PANEL_WIDTH + col] = (uint8_t)(color & 0x7u);
}

static void hub75_clear(uint8_t color)
{
    for (uint32_t i = 0; i < (uint32_t)PANEL_WIDTH * PANEL_HEIGHT; i++) {
        HUB75_VRAM[i] = (uint8_t)(color & 0x7u);
    }
}

// Paint the 8-stripe color-bar across all rows in [row_lo, row_hi).
static void draw_color_bars(uint32_t row_lo, uint32_t row_hi)
{
    for (uint32_t row = row_lo; row < row_hi; row++) {
        for (uint32_t col = 0; col < PANEL_WIDTH; col++) {
            // Each stripe = PANEL_WIDTH / 8 = 8 cols wide.
            uint8_t color = (uint8_t)(col >> 3);
            hub75_set(row, col, color);
        }
    }
}

void __attribute__((noreturn)) main(void);

extern uint32_t _bss_start;
extern uint32_t _bss_end;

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
    uart_puts("\r\nuser_hub75: 64x32 HUB75 demo @ 0xA0005000\r\n");
    uart_puts("  Top half:    8-stripe color bar (BLACK..WHITE)\r\n");
    uart_puts("  Bottom half: SW3 cycles mode, SW0..2 pick dot color, SW7 = pause\r\n");

    hub75_clear(HC_BLACK);
    draw_color_bars(0, PANEL_HEIGHT / 2);

    const uint32_t one_sec_cycles = *REG_SYSINFO_FREQ; // ~27 MHz on TN9K
    uint32_t status_next = *REG_SYSINFO_CYCLE + one_sec_cycles;
    uint32_t frame_count = 0;

    // Mode-0 bouncing dot state.
    int32_t dot_x = 0, dot_y = (int32_t)(PANEL_HEIGHT / 2);
    int32_t dx = 1,    dy = 1;
    uint8_t prev_dot_color = HC_BLACK;
    int32_t prev_dot_x = -1, prev_dot_y = -1;

    // Mode-1 scanline state.
    uint32_t scan_col = 0;

    // Mode-2 checkerboard state.
    uint32_t checker_phase = 0;

    // SW edge detection for mode switch.
    uint8_t sw_prev = 0xff; // all "released" (active-low → 1 = released)
    uint8_t mode    = 0;

    // Frame pacing target: ~32 fps. Use a power-of-two divider so we
    // avoid pulling in __udivsi3 (libgcc isn't linked).
    const uint32_t frame_cycles = *REG_SYSINFO_FREQ >> 5;
    uint32_t frame_next = *REG_SYSINFO_CYCLE + frame_cycles;

    for (;;) {
        // Wait for the next frame slot (busy-loop on the cycle counter).
        while ((int32_t)(*REG_SYSINFO_CYCLE - frame_next) < 0) { }
        frame_next += frame_cycles;
        frame_count++;

        const uint8_t sw_now = (uint8_t)(*REG_GPIO_IN & 0xffu);
        // Switches are active-low when pressed; invert into a "pressed" mask.
        const uint8_t pressed = (uint8_t)(~sw_now);

        // SW3 falling edge → next mode.
        const uint8_t sw3_was = (uint8_t)(~sw_prev) & (1u << 3);
        const uint8_t sw3_now = pressed & (1u << 3);
        if (sw3_now && !sw3_was) {
            mode = (uint8_t)(mode + 1u);
            if (mode >= NUM_MODES) {
                mode = 0;
            }
            // Wipe the bottom half on mode change so we don't leave debris.
            for (uint32_t row = PANEL_HEIGHT / 2; row < PANEL_HEIGHT; row++) {
                for (uint32_t col = 0; col < PANEL_WIDTH; col++) {
                    hub75_set(row, col, HC_BLACK);
                }
            }
            prev_dot_x = -1; // force-redraw on mode 0 re-entry
        }
        sw_prev = sw_now;

        // SW7 pressed → pause animations (still paints SW-derived state).
        const int paused = (pressed & (1u << 7)) != 0;

        // SW0..SW2 → R/G/B bits for the active "user color".
        const uint8_t user_color = (uint8_t)(pressed & 0x07u);
        // Treat "all released" as white for visibility.
        const uint8_t dot_color  = user_color ? user_color : HC_WHITE;

        switch (mode) {
        case 0:
            // Bouncing dot. Erase the previous position, draw the new one.
            if (prev_dot_x >= 0) {
                hub75_set((uint32_t)prev_dot_y, (uint32_t)prev_dot_x, HC_BLACK);
            }
            if (!paused) {
                dot_x += dx;
                dot_y += dy;
                if (dot_x <= 0)                            { dot_x = 0;                            dx =  1; }
                if (dot_x >= PANEL_WIDTH - 1)              { dot_x = PANEL_WIDTH - 1;              dx = -1; }
                if (dot_y <= (int32_t)(PANEL_HEIGHT / 2))  { dot_y = (int32_t)(PANEL_HEIGHT / 2);  dy =  1; }
                if (dot_y >= PANEL_HEIGHT - 1)             { dot_y = PANEL_HEIGHT - 1;             dy = -1; }
            }
            hub75_set((uint32_t)dot_y, (uint32_t)dot_x, dot_color);
            prev_dot_x      = dot_x;
            prev_dot_y      = dot_y;
            prev_dot_color  = dot_color;
            (void)prev_dot_color;
            break;

        case 1: {
            // Scan-line: a single column slowly sweeps across, painting the
            // user color, while the previously-painted columns fade back
            // to black at a slower rate.
            // Erase old scan-line column.
            uint32_t prev_col = (scan_col + PANEL_WIDTH - 1) % PANEL_WIDTH;
            for (uint32_t row = PANEL_HEIGHT / 2; row < PANEL_HEIGHT; row++) {
                hub75_set(row, prev_col, HC_BLACK);
            }
            for (uint32_t row = PANEL_HEIGHT / 2; row < PANEL_HEIGHT; row++) {
                hub75_set(row, scan_col, dot_color);
            }
            if (!paused) {
                scan_col = (scan_col + 1u) % PANEL_WIDTH;
            }
            break;
        }

        case 2: {
            // Checkerboard fade: two interleaved 4x4 tile patterns swap
            // every ~8 frames between dot_color and BLACK.
            const uint32_t period = 16;
            const uint32_t phase  = checker_phase / (period / 2);
            for (uint32_t row = PANEL_HEIGHT / 2; row < PANEL_HEIGHT; row++) {
                for (uint32_t col = 0; col < PANEL_WIDTH; col++) {
                    const uint32_t tile = (((row - PANEL_HEIGHT / 2) >> 2) +
                                            (col >> 2) + phase) & 1u;
                    hub75_set(row, col, tile ? dot_color : HC_BLACK);
                }
            }
            if (!paused) {
                checker_phase = (checker_phase + 1u) % period;
            }
            break;
        }

        default:
            break;
        }

        // ~1 Hz status line on UART.
        if ((int32_t)(*REG_SYSINFO_CYCLE - status_next) >= 0) {
            status_next += one_sec_cycles;
            uart_puts("[user_hub75] mode=");
            uart_putu(mode);
            uart_puts(" frames=");
            uart_putu(frame_count);
            uart_puts(" sw=0x");
            // hex print of switch byte (low nibble + high nibble).
            const char *hex = "0123456789abcdef";
            uart_putc(hex[(sw_now >> 4) & 0xfu]);
            uart_putc(hex[sw_now & 0xfu]);
            uart_puts("\r\n");
        }
    }
}
