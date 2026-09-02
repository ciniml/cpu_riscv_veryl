// 128×64 HUB75 demo on the chained 4-panel display. Paints an
// 8-stripe color bar on the top half + a switch-controlled animation
// (bouncing dot / scan-line / checkerboard) on the bottom half.
// Full-frame redraws into the double-buffered packed VRAM each frame.
//
// Switch controls
//   SW0..SW2  pick the R/G/B bits of the "user color"
//   SW3       cycle the bottom-half animation mode
//   SW7       pause animation (state freezes but is still rendered)

#include <stdint.h>

static volatile uint32_t * const REG_GPIO_IN       = (volatile uint32_t *)0xA0000004;
static volatile uint32_t * const REG_UART_DATA     = (volatile uint32_t *)0xA0001000;
static volatile uint32_t * const REG_UART_STATUS   = (volatile uint32_t *)0xA0001004;
static volatile uint32_t * const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000;
static volatile uint32_t * const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004;
static volatile uint8_t  * const HUB75_VRAM        = (volatile uint8_t  *)0xA0005000;
static volatile uint32_t * const HUB75_FLIP        = (volatile uint32_t *)0xA0006000;

#define UART_STATUS_TX_READY (1u << 0)

#define PANEL_W             128
#define PANEL_H             64
#define CHAIN_BYTES_PER_ROW 128
#define CHAIN_ROWS          32

#define HC_BLACK   0x0
#define HC_BLUE    0x1
#define HC_GREEN   0x2
#define HC_CYAN    0x3
#define HC_RED     0x4
#define HC_MAGENTA 0x5
#define HC_YELLOW  0x6
#define HC_WHITE   0x7

#define NUM_MODES 3

static int32_t  dot_x, dot_y;
static int32_t  dot_dx, dot_dy;
static uint32_t scan_col;
static uint32_t checker_phase;
static uint8_t  mode;
static int      paused;
static uint8_t  user_color;

static void uart_putc(char c)
{
    while ((*REG_UART_STATUS & UART_STATUS_TX_READY) == 0) { }
    *REG_UART_DATA = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s) { while (*s) { uart_putc(*s++); } }

static uint32_t div10(uint32_t v, uint32_t *rem_out)
{
    uint32_t q = 0, rem = 0;
    for (int i = 31; i >= 0; i--) {
        rem = (rem << 1) | ((v >> i) & 1u);
        if (rem >= 10u) { rem -= 10u; q |= (1u << i); }
    }
    *rem_out = rem;
    return q;
}

static void uart_putu(uint32_t v)
{
    char buf[11];
    int i = 0;
    if (v == 0) { uart_putc('0'); return; }
    while (v > 0 && i < (int)sizeof(buf)) {
        uint32_t rem;
        v = div10(v, &rem);
        buf[i++] = (char)('0' + rem);
    }
    while (i-- > 0) { uart_putc(buf[i]); }
}

// Per-pixel color for the demo content.
//   top half (y < 32) = 8-stripe colour bar (16 cols per stripe @ 128 wide)
//   bottom half (y ≥ 32) = mode-specific animation
static inline uint8_t demo_pixel(int32_t x, int32_t y)
{
    if (y < PANEL_H / 2) {
        // x in [0,128), 8 stripes × 16 px each → stripe = x >> 4.
        return (uint8_t)((x >> 4) & 7);
    }
    // Bottom half — switch on mode.
    switch (mode) {
    case 0: {
        // Bouncing dot (2×2 hardcoded for visibility).
        if (x >= dot_x && x < dot_x + 2 && y >= dot_y && y < dot_y + 2) {
            return user_color;
        }
        return HC_BLACK;
    }
    case 1: {
        // Single column sweep in `user_color`.
        if ((uint32_t)x == scan_col) {
            return user_color;
        }
        return HC_BLACK;
    }
    case 2: {
        // 4×4 tile checkerboard, two-phase swap.
        uint32_t tile = (((uint32_t)(y - PANEL_H / 2) >> 2) +
                         ((uint32_t)x >> 2) + (checker_phase >> 3)) & 1u;
        return tile ? user_color : HC_BLACK;
    }
    default:
        return HC_BLACK;
    }
}

static void render_frame(void)
{
    for (uint32_t cy = 0; cy < CHAIN_ROWS; cy++) {
        uint32_t row_base = cy * CHAIN_BYTES_PER_ROW;
        for (uint32_t pair = 0; pair < CHAIN_BYTES_PER_ROW; pair++) {
            uint32_t chain_x_even = pair << 1;
            int32_t dy, dx;
            if (chain_x_even < 128) {
                dy = (int32_t)cy;
                dx = (int32_t)chain_x_even;
            } else {
                dy = (int32_t)(cy + 32);
                dx = (int32_t)(chain_x_even - 128);
            }
            uint8_t left  = demo_pixel(dx,     dy);
            uint8_t right = demo_pixel(dx + 1, dy);
            HUB75_VRAM[row_base + pair] =
                (uint8_t)((left & 7u) | ((right & 7u) << 4));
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
    uart_puts("\r\nuser_hub75: 128x64 HUB75 demo\r\n");
    uart_puts("  Top half: 8-stripe colour bar (BLACK..WHITE)\r\n");
    uart_puts("  Bottom half: SW3 cycles mode, SW0..2 pick dot colour, SW7=pause\r\n");

    dot_x  = 0;
    dot_y  = PANEL_H / 2;
    dot_dx = 1;
    dot_dy = 1;

    const uint32_t one_sec_cycles = *REG_SYSINFO_FREQ;
    uint32_t status_next = *REG_SYSINFO_CYCLE + one_sec_cycles;
    uint32_t frame_count = 0;
    uint8_t  sw_prev = 0xffu;

    const uint32_t frame_cycles = *REG_SYSINFO_FREQ >> 5;
    uint32_t frame_next = *REG_SYSINFO_CYCLE + frame_cycles;

    for (;;) {
        while ((int32_t)(*REG_SYSINFO_CYCLE - frame_next) < 0) { }
        frame_next += frame_cycles;
        frame_count++;

        const uint8_t sw_now       = (uint8_t)(*REG_GPIO_IN & 0xffu);
        const uint8_t pressed      = (uint8_t)(~sw_now);
        const uint8_t pressed_prev = (uint8_t)(~sw_prev);
        const uint8_t edge_press   = (uint8_t)(pressed & ~pressed_prev);
        sw_prev = sw_now;

        if (edge_press & (1u << 3)) {
            mode++;
            if (mode >= NUM_MODES) { mode = 0; }
        }

        paused = (pressed & (1u << 7)) != 0;

        const uint8_t pcol = (uint8_t)(pressed & 0x07u);
        user_color = pcol ? pcol : HC_WHITE;

        if (!paused) {
            // Update animation state for this frame.
            if (mode == 0) {
                dot_x += dot_dx;
                dot_y += dot_dy;
                if (dot_x <= 0)                          { dot_x = 0;                          dot_dx =  1; }
                if (dot_x >= PANEL_W - 2)                { dot_x = PANEL_W - 2;                dot_dx = -1; }
                if (dot_y <= PANEL_H / 2)                { dot_y = PANEL_H / 2;                dot_dy =  1; }
                if (dot_y >= PANEL_H - 2)                { dot_y = PANEL_H - 2;                dot_dy = -1; }
            } else if (mode == 1) {
                scan_col = (scan_col + 1u) & (uint32_t)(PANEL_W - 1);
            } else if (mode == 2) {
                checker_phase = (checker_phase + 1u) & 0x0fu;
            }
        }

        render_frame();
        *HUB75_FLIP = 1u;
        while ((*HUB75_FLIP & 1u) != 0u) { }

        if ((int32_t)(*REG_SYSINFO_CYCLE - status_next) >= 0) {
            status_next += one_sec_cycles;
            uart_puts("[hub75] mode=");
            uart_putu(mode);
            uart_puts(" frames=");
            uart_putu(frame_count);
            uart_puts(" sw=0x");
            const char *hex = "0123456789abcdef";
            uart_putc(hex[(sw_now >> 4) & 0xfu]);
            uart_putc(hex[sw_now & 0xfu]);
            uart_puts("\r\n");
        }
    }
}
