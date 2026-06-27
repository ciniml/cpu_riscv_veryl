// Sample user program — draws a simple "Stack-chan"-style face on the
// 64x32 HUB75 panel (0xA000_5000). No DSL / no avatar_vm: just two
// rectangular eyes and a line mouth, hand-drawn with blink + talking
// animation.
//
// Inspired by stackchan-idf's avatar component (eye_open_ratio /
// mouth_open_ratio drive simple primitives); this is the minimum that
// reads as a face on an 8-color LED matrix.
//
// Switch controls (active-low when pressed):
//   SW0 — pause blink (eyes always open)
//   SW1 — pause talking (mouth stays closed)
//   SW2 — cycle face accent colour (WHITE → YELLOW → CYAN → ...)
//   SW7 — pause time entirely (freeze whatever frame is on screen)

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

// HUB75 pixel byte: bit2=R / bit1=G / bit0=B.
#define HC_BLACK   0x0
#define HC_BLUE    0x1
#define HC_GREEN   0x2
#define HC_CYAN    0x3
#define HC_RED     0x4
#define HC_MAGENTA 0x5
#define HC_YELLOW  0x6
#define HC_WHITE   0x7

static const uint8_t accent_palette[] = {
    HC_WHITE, HC_YELLOW, HC_CYAN, HC_GREEN, HC_MAGENTA, HC_RED, HC_BLUE,
};
#define NUM_ACCENTS (sizeof(accent_palette) / sizeof(accent_palette[0]))

static void uart_putc(char c)
{
    while ((*REG_UART_STATUS & UART_STATUS_TX_READY) == 0) { }
    *REG_UART_DATA = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s) { uart_putc(*s++); }
}

static inline void hub75_set(uint32_t row, uint32_t col, uint8_t color)
{
    HUB75_VRAM[row * PANEL_WIDTH + col] = (uint8_t)(color & 0x7u);
}

static void fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t color)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    int32_t x0 = x        < 0                 ? 0                 : x;
    int32_t y0 = y        < 0                 ? 0                 : y;
    int32_t x1 = (x + w) > PANEL_WIDTH        ? PANEL_WIDTH       : x + w;
    int32_t y1 = (y + h) > PANEL_HEIGHT       ? PANEL_HEIGHT      : y + h;
    for (int32_t yy = y0; yy < y1; yy++) {
        for (int32_t xx = x0; xx < x1; xx++) {
            hub75_set((uint32_t)yy, (uint32_t)xx, color);
        }
    }
}

// Draws an "eye" centred at (cx, cy). `open_h` is the eye's vertical
// half-aperture in pixels (0 = fully closed line; >= EYE_RADIUS_Y = fully
// open). Width is fixed (EYE_RADIUS_X).
#define EYE_RADIUS_X 5   // eye is (2*RX) px wide (=10)
#define EYE_RADIUS_Y 5   // eye is (2*RY) px tall (=10) at max aperture
#define EYE_LEFT_CX  18
#define EYE_RIGHT_CX 45
#define EYE_CY       26

static void draw_eye(int32_t cx, int32_t cy, int32_t open_h, uint8_t color)
{
    // Fully closed → a single horizontal line at cy.
    if (open_h <= 0) {
        fill_rect(cx - EYE_RADIUS_X, cy, 2 * EYE_RADIUS_X, 1, color);
        return;
    }
    if (open_h > EYE_RADIUS_Y) {
        open_h = EYE_RADIUS_Y;
    }
    fill_rect(cx - EYE_RADIUS_X, cy - open_h,
              2 * EYE_RADIUS_X, 2 * open_h, color);
}

// Mouth: 20 px wide, centred at MOUTH_CX. `open` = 0 → flat line.
//   open = 1 → 2 px tall slot. open = 2 → 4 px tall ellipse-ish shape.
#define MOUTH_CX 31
#define MOUTH_CY 46
#define MOUTH_W  20

static void draw_mouth(int32_t open, uint8_t color)
{
    int32_t x0 = MOUTH_CX - (MOUTH_W / 2);
    if (open <= 0) {
        fill_rect(x0, MOUTH_CY, MOUTH_W, 1, color);
        return;
    }
    if (open == 1) {
        // Small oval: top/bottom row trimmed by 2 px on each side.
        fill_rect(x0 + 2, MOUTH_CY,     MOUTH_W - 4, 1, color);
        fill_rect(x0,     MOUTH_CY + 1, MOUTH_W,     1, color);
        fill_rect(x0 + 2, MOUTH_CY + 2, MOUTH_W - 4, 1, color);
        return;
    }
    // open >= 2 — fully open
    fill_rect(x0 + 2, MOUTH_CY,     MOUTH_W - 4, 1, color);
    fill_rect(x0,     MOUTH_CY + 1, MOUTH_W,     1, color);
    fill_rect(x0,     MOUTH_CY + 2, MOUTH_W,     1, color);
    fill_rect(x0 + 2, MOUTH_CY + 3, MOUTH_W - 4, 1, color);
}

// Erase everything that any face element could have touched. Bounded so
// we don't repaint the whole 2 KiB every frame.
static void erase_face_region(void)
{
    fill_rect(EYE_LEFT_CX  - EYE_RADIUS_X, EYE_CY - EYE_RADIUS_Y,
              2 * EYE_RADIUS_X,            2 * EYE_RADIUS_Y, HC_BLACK);
    fill_rect(EYE_RIGHT_CX - EYE_RADIUS_X, EYE_CY - EYE_RADIUS_Y,
              2 * EYE_RADIUS_X,            2 * EYE_RADIUS_Y, HC_BLACK);
    fill_rect(MOUTH_CX - MOUTH_W / 2, MOUTH_CY, MOUTH_W, 4, HC_BLACK);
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

// Shift-subtract divide-by-10 — RV32I/-nostdlib path can't pull libgcc.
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
    int  i = 0;
    if (v == 0) { uart_putc('0'); return; }
    while (v > 0 && i < (int)sizeof(buf)) {
        uint32_t rem;
        v = div10(v, &rem);
        buf[i++] = (char)('0' + rem);
    }
    while (i-- > 0) { uart_putc(buf[i]); }
}

void __attribute__((noreturn)) main(void)
{
    uart_puts("\r\nuser_hub75_face: 64x32 stack-chan-ish face\r\n");
    uart_puts("  SW0=freeze blink  SW1=freeze mouth  SW2=cycle accent  SW7=pause time\r\n");

    // Black-fill the whole panel once at startup.
    for (uint32_t i = 0; i < (uint32_t)PANEL_WIDTH * PANEL_HEIGHT; i++) {
        HUB75_VRAM[i] = HC_BLACK;
    }

    // Frame tick: ~32 fps via a power-of-2 divider (avoids __udivsi3).
    const uint32_t freq_hz     = *REG_SYSINFO_FREQ;
    const uint32_t frame_cyc   = freq_hz >> 5;   // ~32 Hz
    uint32_t next_frame_at     = *REG_SYSINFO_CYCLE + frame_cyc;

    // 1-second / 100-ms timers in ticks. We accumulate "logical ticks"
    // (gated by SW7) so pausing time freezes the face mid-animation.
    uint32_t ticks             = 0;       // logical frame counter
    uint32_t sw_prev           = 0xff;    // all released
    uint8_t  accent_idx        = 0;
    uint32_t status_next_tick  = 32;      // print first status at ~1 s

    for (;;) {
        while ((int32_t)(*REG_SYSINFO_CYCLE - next_frame_at) < 0) { }
        next_frame_at += frame_cyc;

        const uint8_t sw_now  = (uint8_t)(*REG_GPIO_IN & 0xffu);
        const uint8_t pressed = (uint8_t)(~sw_now);

        // SW2 falling edge → cycle accent colour.
        const uint8_t sw2_was = (uint8_t)(~sw_prev) & (1u << 2);
        const uint8_t sw2_now = pressed & (1u << 2);
        if (sw2_now && !sw2_was) {
            accent_idx++;
            if (accent_idx >= NUM_ACCENTS) accent_idx = 0;
        }
        sw_prev = sw_now;

        const int paused_time  = (pressed & (1u << 7)) != 0;
        const int freeze_blink = (pressed & (1u << 0)) != 0;
        const int freeze_mouth = (pressed & (1u << 1)) != 0;

        if (!paused_time) {
            ticks++;
        }

        // --- Blink: closed for ~5 ticks (~150 ms) every ~96 ticks (~3 s).
        // Phase 0..90 = open; 91..95 = closing; 96-> wraps.
        const uint32_t blink_phase = ticks & 0x7fu; // 128-tick period
        int32_t eye_open_h;
        if (freeze_blink || blink_phase < 120u) {
            eye_open_h = EYE_RADIUS_Y;
        } else if (blink_phase < 122u) {
            eye_open_h = 2;
        } else if (blink_phase < 124u) {
            eye_open_h = 1;
        } else {
            eye_open_h = 0;                  // closed
        }

        // --- Mouth: talking pattern, oscillates every ~6 ticks (~200 ms).
        // 0..2 = closed, 3..5 = open(1), 6..8 = open(2), then back.
        int32_t mouth_open;
        if (freeze_mouth) {
            mouth_open = 0;
        } else {
            uint32_t mphase = ticks & 0x1fu; // 32-tick period
            if      (mphase < 6u)  mouth_open = 0;
            else if (mphase < 10u) mouth_open = 1;
            else if (mphase < 14u) mouth_open = 2;
            else if (mphase < 18u) mouth_open = 1;
            else                   mouth_open = 0;
        }

        const uint8_t color = accent_palette[accent_idx];

        // --- Repaint just the face region (eyes + mouth bounding boxes).
        erase_face_region();
        draw_eye(EYE_LEFT_CX,  EYE_CY, eye_open_h, color);
        draw_eye(EYE_RIGHT_CX, EYE_CY, eye_open_h, color);
        draw_mouth(mouth_open, color);

        // --- ~1 Hz status line on UART.
        if (ticks >= status_next_tick) {
            status_next_tick += 32;
            uart_puts("[user_hub75_face] ticks=");
            uart_putu(ticks);
            uart_puts(" accent=");
            uart_putu(accent_idx);
            uart_puts(" eye=");
            uart_putu((uint32_t)eye_open_h);
            uart_puts(" mouth=");
            uart_putu((uint32_t)mouth_open);
            uart_puts(" sw=0x");
            const char *hex = "0123456789abcdef";
            uart_putc(hex[(sw_now >> 4) & 0xfu]);
            uart_putc(hex[sw_now & 0xfu]);
            uart_puts("\r\n");
        }
    }
}
