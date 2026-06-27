// Sample user program — draws a Stack-chan-style face on the 64x64
// HUB75 panel (0xA000_5000). Round eyes with pupils that saccade, blink
// occasionally, and a square mouth that opens / closes.
//
// Inspired by stackchan-idf's avatar component primitives — but with no
// DSL / no VM, just hand-coded primitives. The face is rendered into
// the 4 KiB linear VRAM (1 byte/pixel, bit2=R bit1=G bit0=B).
//
// Switch controls (active-low when pressed):
//   SW0 — freeze blink (eyes always open)
//   SW1 — freeze mouth (mouth stays closed)
//   SW2 — cycle the foreground (eyes + mouth) colour
//   SW3 — freeze gaze (no saccade; pupils stay centred)
//   SW4 — cycle the background colour
//   SW7 — pause time entirely (freeze whatever frame is on screen)

#include <stdint.h>

static volatile uint32_t * const REG_GPIO_IN       = (volatile uint32_t *)0xA0000004;
static volatile uint32_t * const REG_UART_DATA     = (volatile uint32_t *)0xA0001000;
static volatile uint32_t * const REG_UART_STATUS   = (volatile uint32_t *)0xA0001004;
static volatile uint32_t * const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000;
static volatile uint32_t * const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004;
static volatile uint8_t  * const HUB75_VRAM        = (volatile uint8_t  *)0xA0005000;
// Write 1 to schedule a front/back swap at the next frame boundary;
// reads as 1 while a swap is pending, 0 once consumed (= v-sync ack).
static volatile uint32_t * const HUB75_FLIP        = (volatile uint32_t *)0xA0006000;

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

// Foreground (eyes + mouth) palette — all 8 HUB75 colours. The face
// starts on white; cycling lands on black at index 7, which makes the
// face match the default black background (= invisible).
static const uint8_t fg_palette[] = {
    HC_WHITE, HC_YELLOW, HC_CYAN, HC_GREEN, HC_MAGENTA, HC_RED, HC_BLUE, HC_BLACK,
};
#define NUM_FG (sizeof(fg_palette) / sizeof(fg_palette[0]))

// Background palette — all 8 colours, starting at black.
static const uint8_t bg_palette[] = {
    HC_BLACK, HC_BLUE, HC_GREEN, HC_RED, HC_MAGENTA, HC_CYAN, HC_YELLOW, HC_WHITE,
};
#define NUM_BG (sizeof(bg_palette) / sizeof(bg_palette[0]))

static void uart_putc(char c)
{
    while ((*REG_UART_STATUS & UART_STATUS_TX_READY) == 0) { }
    *REG_UART_DATA = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s) { uart_putc(*s++); }
}

static inline void hub75_set(int32_t x, int32_t y, uint8_t color)
{
    if (x < 0 || x >= PANEL_WIDTH || y < 0 || y >= PANEL_HEIGHT) {
        return;
    }
    HUB75_VRAM[(uint32_t)y * PANEL_WIDTH + (uint32_t)x] = (uint8_t)(color & 0x7u);
}

static void fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t color)
{
    if (w <= 0 || h <= 0) { return; }
    int32_t x0 = x        < 0           ? 0           : x;
    int32_t y0 = y        < 0           ? 0           : y;
    int32_t x1 = (x + w) > PANEL_WIDTH  ? PANEL_WIDTH : x + w;
    int32_t y1 = (y + h) > PANEL_HEIGHT ? PANEL_HEIGHT: y + h;
    for (int32_t yy = y0; yy < y1; yy++) {
        for (int32_t xx = x0; xx < x1; xx++) {
            HUB75_VRAM[(uint32_t)yy * PANEL_WIDTH + (uint32_t)xx] = color;
        }
    }
}

// RV32I has no hardware multiply and we link with -nostdlib (no libgcc
// either), so we side-step the implicit `dx*dx` codegen by using a
// small lookup table for v² where |v| ≤ EYE_RADIUS (= 6).
static const uint16_t sq_lut[] = {
    0, 1, 4, 9, 16, 25, 36, 49, 64, 81, 100, 121, 144,
};
static inline uint32_t sq(int32_t v)
{
    uint32_t a = (v < 0) ? (uint32_t)(-v) : (uint32_t)v;
    if (a >= sizeof(sq_lut) / sizeof(sq_lut[0])) {
        // Out of LUT range — clamp; shouldn't happen for our radii.
        a = (sizeof(sq_lut) / sizeof(sq_lut[0])) - 1;
    }
    return sq_lut[a];
}

// Vertically-clipped filled circle. `clip_top` / `clip_bot` are the eye-
// lid edges in pixel-space relative to (cx, cy); anything outside is
// suppressed (used for blinking). With clip_top = -r and clip_bot = +r
// it's a full circle.
static void fill_circle_clipped(int32_t cx, int32_t cy, int32_t r,
                                int32_t clip_top, int32_t clip_bot, uint8_t color)
{
    uint32_t r2 = sq(r);
    for (int32_t dy = -r; dy <= r; dy++) {
        if (dy < clip_top || dy > clip_bot) { continue; }
        uint32_t dy2 = sq(dy);
        for (int32_t dx = -r; dx <= r; dx++) {
            if (sq(dx) + dy2 <= r2) {
                hub75_set(cx + dx, cy + dy, color);
            }
        }
    }
}

// --- Face layout (64x64) ---
#define EYE_RADIUS      3     // 7-px-diameter filled circle (no pupil)
#define EYE_LEFT_CX     16    // base eye centre — sums with the gaze
#define EYE_LEFT_CY     22    // offset to produce the actual draw position
#define EYE_RIGHT_CX    47    // right eye is 1 px lower than left for
#define EYE_RIGHT_CY    23    // a subtle "head tilt" cue
#define MAX_GAZE        4     // pixels the eye can shift from its base centre

#define MOUTH_CX        31
#define MOUTH_CY        46
// Maximum mouth bounding box (the largest width × largest height across
// all states) — used by erase_face_region so animation doesn't leave
// debris. We size it to envelope every state defined in mouth_shapes
// below: max W=22, max H=22.
#define MOUTH_BBOX_W    22
#define MOUTH_BBOX_H    22

// Mouth shape table — 5 states forming a smooth open-and-shut cycle.
// State 0 = closed: wide+short horizontal rectangle.
// State 2 = mid : roughly square (transition).
// State 4 = open: narrow+tall vertical rectangle.
static const uint8_t mouth_shapes[][2] = {
//    w,   h
    { 22,  2 },   // 0 — closed (横長)
    { 18,  6 },   // 1
    { 14, 12 },   // 2 — near-square
    { 10, 18 },   // 3
    {  8, 22 },   // 4 — open (縦長)
};
#define NUM_MOUTH_STATES ((int32_t)(sizeof(mouth_shapes) / sizeof(mouth_shapes[0])))

// Half-aperture of the eye in pixels. Full open = EYE_RADIUS; closed = 0.
// The entire eye (a small filled circle) moves by (gaze_dx, gaze_dy);
// there is no separate pupil — the circle itself is the visible eye.
static void draw_eye(int32_t base_cx, int32_t base_cy, int32_t aperture,
                     int32_t gaze_dx, int32_t gaze_dy, uint8_t color)
{
    int32_t cx = base_cx + gaze_dx;
    int32_t cy = base_cy + gaze_dy;
    if (aperture <= 0) {
        // Fully closed → a horizontal line spanning the eye width at
        // the current gaze position.
        fill_rect(cx - EYE_RADIUS, cy, 2 * EYE_RADIUS + 1, 1, color);
        return;
    }
    if (aperture > EYE_RADIUS) { aperture = EYE_RADIUS; }
    fill_circle_clipped(cx, cy, EYE_RADIUS, -aperture, aperture, color);
}

// Mouth: one of NUM_MOUTH_STATES table entries. Always a centred filled
// rectangle whose width / height come from `mouth_shapes`.
static void draw_mouth(int32_t open_state, uint8_t color)
{
    if (open_state <  0)                     { open_state = 0; }
    if (open_state >= NUM_MOUTH_STATES)      { open_state = NUM_MOUTH_STATES - 1; }
    int32_t w = (int32_t)mouth_shapes[open_state][0];
    int32_t h = (int32_t)mouth_shapes[open_state][1];
    fill_rect(MOUTH_CX - (w / 2), MOUTH_CY - (h / 2), w, h, color);
}

// Paint the full panel with the current background colour. Cheaper than
// tracking dirty rects when we're already running double-buffered, and
// this is the only way SW4's background swap can affect parts of the
// panel the face never touches.
static void fill_background(uint8_t bg_color)
{
    for (uint32_t i = 0; i < (uint32_t)PANEL_WIDTH * PANEL_HEIGHT; i++) {
        HUB75_VRAM[i] = bg_color;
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

// 32-bit xorshift PRNG — small / fast / nonzero seed required.
static uint32_t prng_state;
static uint32_t prng_next(void)
{
    uint32_t s = prng_state;
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    prng_state = s;
    return s;
}

// Signed gaze step in [-MAX_GAZE, +MAX_GAZE]. We use the low 3 bits of a
// PRNG word as an unsigned value 0..7 and re-map.
static int32_t prng_gaze(void)
{
    uint32_t r = prng_next() & 0x7u;     // 0..7
    int32_t  v = (int32_t)r - 4;          // -4..+3 → clamp to [-MAX_GAZE, +MAX_GAZE]
    if (v >  MAX_GAZE) { v =  MAX_GAZE; }
    if (v < -MAX_GAZE) { v = -MAX_GAZE; }
    return v;
}

void __attribute__((noreturn)) main(void)
{
    uart_puts("\r\nuser_hub75_face: 64x64 stack-chan-ish face\r\n");
    uart_puts("  SW0=freeze blink  SW1=freeze mouth  SW2=cycle fg colour\r\n");
    uart_puts("  SW3=freeze gaze   SW4=cycle bg colour  SW7=pause time\r\n");

    // Black-fill the whole panel once at startup.
    for (uint32_t i = 0; i < (uint32_t)PANEL_WIDTH * PANEL_HEIGHT; i++) {
        HUB75_VRAM[i] = HC_BLACK;
    }

    // Frame tick: ~32 fps via a power-of-2 divider (avoids __udivsi3).
    const uint32_t freq_hz   = *REG_SYSINFO_FREQ;
    const uint32_t frame_cyc = freq_hz >> 5;   // ~32 Hz
    uint32_t next_frame_at   = *REG_SYSINFO_CYCLE + frame_cyc;

    // Seed PRNG from the free-running cycle counter so two power-ups
    // (or repeated UART loads) diverge.
    prng_state = *REG_SYSINFO_CYCLE | 0x1u;

    uint32_t ticks            = 0;
    uint32_t sw_prev          = 0xff;
    uint8_t  fg_idx           = 0;   // index into fg_palette
    uint8_t  bg_idx           = 0;   // index into bg_palette (starts at black)
    uint32_t status_next_tick = 32;

    // Saccade state: current gaze offset and dwell counter. dwell counts
    // down each non-paused tick; when it reaches 0 we pick a new gaze
    // direction and dwell time. Real human saccades are sub-100 ms but
    // we keep things readable with a couple of frames of "snap".
    int32_t  gaze_dx = 0;
    int32_t  gaze_dy = 0;
    uint32_t saccade_dwell = 0;

    for (;;) {
        while ((int32_t)(*REG_SYSINFO_CYCLE - next_frame_at) < 0) { }
        next_frame_at += frame_cyc;

        const uint8_t sw_now  = (uint8_t)(*REG_GPIO_IN & 0xffu);
        const uint8_t pressed = (uint8_t)(~sw_now);

        // SW2 falling edge → cycle foreground colour.
        const uint8_t sw2_was = (uint8_t)(~sw_prev) & (1u << 2);
        const uint8_t sw2_now = pressed & (1u << 2);
        if (sw2_now && !sw2_was) {
            fg_idx++;
            if (fg_idx >= NUM_FG) fg_idx = 0;
        }
        // SW4 falling edge → cycle background colour.
        const uint8_t sw4_was = (uint8_t)(~sw_prev) & (1u << 4);
        const uint8_t sw4_now = pressed & (1u << 4);
        if (sw4_now && !sw4_was) {
            bg_idx++;
            if (bg_idx >= NUM_BG) bg_idx = 0;
        }
        sw_prev = sw_now;

        const int paused_time  = (pressed & (1u << 7)) != 0;
        const int freeze_blink = (pressed & (1u << 0)) != 0;
        const int freeze_mouth = (pressed & (1u << 1)) != 0;
        const int freeze_gaze  = (pressed & (1u << 3)) != 0;

        if (!paused_time) { ticks++; }

        // --- Saccade: pick a new gaze direction every ~0.5..2 s.
        if (freeze_gaze) {
            gaze_dx = 0;
            gaze_dy = 0;
            saccade_dwell = 0;
        } else if (!paused_time) {
            if (saccade_dwell == 0) {
                gaze_dx = prng_gaze();
                gaze_dy = prng_gaze();
                // Dwell 16..79 frames (~0.5..2.5 s @ 32 fps).
                saccade_dwell = 16u + (prng_next() & 0x3fu);
            } else {
                saccade_dwell--;
            }
        }

        // --- Blink: a 5-frame closure (~150 ms) every ~128 ticks (~4 s).
        // Aperture sequence: 6 (open) → 4 → 2 → 0 → 0 → 2 → 4 → 6.
        int32_t aperture;
        if (freeze_blink) {
            aperture = EYE_RADIUS;
        } else {
            uint32_t bp = ticks & 0x7fu;     // 128-frame blink period
            if      (bp < 120u) aperture = EYE_RADIUS;
            else if (bp < 121u) aperture = 4;
            else if (bp < 122u) aperture = 2;
            else if (bp < 124u) aperture = 0;       // fully closed
            else if (bp < 125u) aperture = 2;
            else if (bp < 126u) aperture = 4;
            else                aperture = EYE_RADIUS;
        }

        // --- Mouth: cycle 0→1→2→3→4→3→2→1→0 (closed → square-ish →
        // open → square-ish → closed). 64-frame period (~2 s @ 32 fps),
        // 8 frames per state for a leisurely lip-flap.
        int32_t mouth_state;
        if (freeze_mouth) {
            mouth_state = 0;
        } else {
            uint32_t mp = (ticks >> 3) & 0x7u; // 8-frame step, 8 steps total
            if (mp <= 4u) {
                mouth_state = (int32_t)mp;     // 0,1,2,3,4
            } else {
                mouth_state = (int32_t)(8u - mp); // 3,2,1 (mp=5,6,7)
            }
        }

        const uint8_t fg_color = fg_palette[fg_idx];
        const uint8_t bg_color = bg_palette[bg_idx];

        // --- Repaint the whole back buffer.
        // Full-panel bg fill is cheap (4 KiB stores @ 27 MHz) and is
        // the only way an SW4 background swap reaches the areas the
        // face primitives never touch.
        fill_background(bg_color);
        draw_eye(EYE_LEFT_CX,  EYE_LEFT_CY,  aperture, gaze_dx, gaze_dy, fg_color);
        draw_eye(EYE_RIGHT_CX, EYE_RIGHT_CY, aperture, gaze_dx, gaze_dy, fg_color);
        draw_mouth(mouth_state, fg_color);

        // --- Page-flip: tell the controller to swap front/back at the
        // next ST_START_FRAME boundary, then poll until the swap is
        // consumed so we don't race the next frame's writes.
        *HUB75_FLIP = 1u;
        while ((*HUB75_FLIP & 1u) != 0u) { }

        // --- ~1 Hz status line on UART.
        if (ticks >= status_next_tick) {
            status_next_tick += 32;
            uart_puts("[user_hub75_face] ticks=");
            uart_putu(ticks);
            uart_puts(" fg=");
            uart_putu(fg_idx);
            uart_puts(" bg=");
            uart_putu(bg_idx);
            uart_puts(" eye_ap=");
            uart_putu((uint32_t)aperture);
            uart_puts(" mouth=");
            uart_putu((uint32_t)mouth_state);
            uart_puts(" gaze=(");
            // Print signed gaze components in a compact form.
            uart_putc((char)((gaze_dx >= 0) ? '+' : '-'));
            uart_putu((uint32_t)((gaze_dx >= 0) ? gaze_dx : -gaze_dx));
            uart_putc(',');
            uart_putc((char)((gaze_dy >= 0) ? '+' : '-'));
            uart_putu((uint32_t)((gaze_dy >= 0) ? gaze_dy : -gaze_dy));
            uart_puts(") sw=0x");
            const char *hex = "0123456789abcdef";
            uart_putc(hex[(sw_now >> 4) & 0xfu]);
            uart_putc(hex[sw_now & 0xfu]);
            uart_puts("\r\n");
        }
    }
}
