// Stack-chan-style face on the new 128×64 HUB75 display (4 panels of
// 64×32 chained linearly as 256×32 cells, folded as a 2×2 grid by the
// user). VRAM is 4-bit-per-pixel packed (2 pixels per byte, ~4 KiB).
//
// Switch controls (active-low pmod switches)
//   SW0 — freeze blink (eyes always open)
//   SW1 — freeze mouth (mouth stays closed)
//   SW2 — cycle the foreground (eyes + mouth) colour
//   SW3 — freeze gaze (no saccade; eyes stay centred)
//   SW4 — cycle the background colour
//   SW7 — pause time entirely (freeze whatever frame is on screen)

#include <stdint.h>

static volatile uint32_t * const REG_GPIO_IN       = (volatile uint32_t *)0xA0000004;
static volatile uint32_t * const REG_UART_DATA     = (volatile uint32_t *)0xA0001000;
static volatile uint32_t * const REG_UART_STATUS   = (volatile uint32_t *)0xA0001004;
static volatile uint32_t * const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000;
static volatile uint32_t * const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004;
static volatile uint8_t  * const HUB75_VRAM        = (volatile uint8_t  *)0xA0005000;
static volatile uint32_t * const HUB75_FLIP        = (volatile uint32_t *)0xA0006000;

#define UART_STATUS_TX_READY (1u << 0)

#define PANEL_W          128
#define PANEL_H          64
#define CHAIN_BYTES_PER_ROW 128   // 256-pixel chain × 4-bit/pixel / 8
#define CHAIN_ROWS          32    // SCAN_DIV (16) × 2 halves

// HUB75 pixel byte: bit2=R / bit1=G / bit0=B.
#define HC_BLACK   0x0
#define HC_BLUE    0x1
#define HC_GREEN   0x2
#define HC_CYAN    0x3
#define HC_RED     0x4
#define HC_MAGENTA 0x5
#define HC_YELLOW  0x6
#define HC_WHITE   0x7

static const uint8_t fg_palette[] = {
    HC_WHITE, HC_YELLOW, HC_CYAN, HC_GREEN, HC_MAGENTA, HC_RED, HC_BLUE, HC_BLACK,
};
#define NUM_FG (sizeof(fg_palette) / sizeof(fg_palette[0]))

static const uint8_t bg_palette[] = {
    HC_BLACK, HC_BLUE, HC_GREEN, HC_RED, HC_MAGENTA, HC_CYAN, HC_YELLOW, HC_WHITE,
};
#define NUM_BG (sizeof(bg_palette) / sizeof(bg_palette[0]))

// --- Face layout (128x64) — eyes upper-third, mouth lower-third ---
#define EYE_RADIUS      5     // 11-px diameter filled circle
#define EYE_LEFT_CX     40
#define EYE_LEFT_CY     24
#define EYE_RIGHT_CX    87    // right eye 1 px lower for a subtle tilt
#define EYE_RIGHT_CY    25
#define MAX_GAZE        6     // pixels the eye can shift from its base centre

#define MOUTH_CX        63
#define MOUTH_CY        46

// Mouth morph: 5 states going horizontal-long → square → vertical-long.
static const uint8_t mouth_shapes[][2] = {
//    w,   h
    { 40,  4 },   // 0 — closed (横長)
    { 32, 10 },   // 1
    { 24, 20 },   // 2 — near-square
    { 16, 28 },   // 3
    { 12, 36 },   // 4 — open (縦長)
};
#define NUM_MOUTH_STATES ((int32_t)(sizeof(mouth_shapes) / sizeof(mouth_shapes[0])))

// --- UART helpers ---
static void uart_putc(char c)
{
    while ((*REG_UART_STATUS & UART_STATUS_TX_READY) == 0) { }
    *REG_UART_DATA = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s) { uart_putc(*s++); }
}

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

// --- |v|² lookup (RV32I has no hardware multiply) ---
static const uint16_t sq_lut[] = {
    0, 1, 4, 9, 16, 25, 36, 49, 64, 81, 100, 121, 144, 169, 196, 225,
};
#define SQ_LUT_LEN ((int32_t)(sizeof(sq_lut) / sizeof(sq_lut[0])))

static inline uint32_t sq(int32_t v)
{
    int32_t a = v < 0 ? -v : v;
    if (a >= SQ_LUT_LEN) { a = SQ_LUT_LEN - 1; }
    return sq_lut[a];
}

// --- Per-pixel hit tests ---

// Returns 1 if (x, y) is inside the (vertically-clipped) eye disc.
// `aperture` is the eyelid half-opening (0 = closed → 1-px line).
static inline int eye_hit(int32_t base_cx, int32_t base_cy, int32_t aperture,
                          int32_t gaze_dx, int32_t gaze_dy,
                          int32_t x, int32_t y)
{
    int32_t cx = base_cx + gaze_dx;
    int32_t cy = base_cy + gaze_dy;
    int32_t dy = y - cy;
    int32_t dx = x - cx;
    if (aperture <= 0) {
        // Closed → horizontal line spanning the eye width.
        return (dy == 0) && (dx >= -EYE_RADIUS) && (dx <= EYE_RADIUS);
    }
    if (aperture > EYE_RADIUS) { aperture = EYE_RADIUS; }
    if (dy < -aperture || dy > aperture) { return 0; }
    return (int)(sq(dx) + sq(dy) <= sq(EYE_RADIUS));
}

// Returns 1 if (x, y) is inside the mouth shape for the given state.
static inline int mouth_hit(int32_t open_state, int32_t x, int32_t y)
{
    if (open_state <  0)                  { open_state = 0; }
    if (open_state >= NUM_MOUTH_STATES)   { open_state = NUM_MOUTH_STATES - 1; }
    int32_t w  = (int32_t)mouth_shapes[open_state][0];
    int32_t h  = (int32_t)mouth_shapes[open_state][1];
    int32_t x0 = MOUTH_CX - (w / 2);
    int32_t y0 = MOUTH_CY - (h / 2);
    return (x >= x0) && (x < x0 + w) && (y >= y0) && (y < y0 + h);
}

// Top-level pixel query — returns fg_color if (x, y) is part of any
// face feature, else bg_color.
static inline uint8_t face_pixel(int32_t x, int32_t y,
                                 int32_t aperture, int32_t gaze_dx, int32_t gaze_dy,
                                 int32_t mouth_state, uint8_t fg, uint8_t bg)
{
    if (eye_hit(EYE_LEFT_CX,  EYE_LEFT_CY,  aperture, gaze_dx, gaze_dy, x, y)) { return fg; }
    if (eye_hit(EYE_RIGHT_CX, EYE_RIGHT_CY, aperture, gaze_dx, gaze_dy, x, y)) { return fg; }
    if (mouth_hit(mouth_state, x, y)) { return fg; }
    return bg;
}

// --- Chain mapping + packed renderer ---

// Render a full back-buffer frame. Iterates the 256×32 chain in
// 128-byte rows (= 2 pixels per byte) and packs the colour query.
static void render_frame(int32_t aperture, int32_t gaze_dx, int32_t gaze_dy,
                         int32_t mouth_state, uint8_t fg, uint8_t bg)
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
            uint8_t left  = face_pixel(dx,     dy, aperture, gaze_dx, gaze_dy, mouth_state, fg, bg);
            uint8_t right = face_pixel(dx + 1, dy, aperture, gaze_dx, gaze_dy, mouth_state, fg, bg);
            HUB75_VRAM[row_base + pair] = (uint8_t)((left & 7u) | ((right & 7u) << 4));
        }
    }
}

// --- 32-bit xorshift PRNG (for saccade timing) ---
static uint32_t prng_state;
static uint32_t prng_next(void)
{
    uint32_t s = prng_state;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    prng_state = s;
    return s;
}

static int32_t prng_gaze(void)
{
    uint32_t r = prng_next() & 0xfu;     // 0..15
    int32_t  v = (int32_t)r - 8;          // -8..+7 → clamp to [-MAX_GAZE, +MAX_GAZE]
    if (v >  MAX_GAZE) { v =  MAX_GAZE; }
    if (v < -MAX_GAZE) { v = -MAX_GAZE; }
    return v;
}

// --- Entry stub ---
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
    uart_puts("\r\nuser_hub75_face: 128x64 stack-chan-ish face\r\n");
    uart_puts("  SW0=freeze blink  SW1=freeze mouth  SW2=cycle fg colour\r\n");
    uart_puts("  SW3=freeze gaze   SW4=cycle bg colour  SW7=pause time\r\n");

    const uint32_t freq_hz   = *REG_SYSINFO_FREQ;
    const uint32_t frame_cyc = freq_hz >> 5;   // ~32 fps
    uint32_t next_frame_at   = *REG_SYSINFO_CYCLE + frame_cyc;

    prng_state = *REG_SYSINFO_CYCLE | 0x1u;

    uint32_t ticks            = 0;
    uint8_t  sw_prev          = 0xff;
    uint8_t  fg_idx           = 0;
    uint8_t  bg_idx           = 0;
    uint32_t status_next_tick = 32;

    int32_t  gaze_dx = 0, gaze_dy = 0;
    uint32_t saccade_dwell = 0;

    for (;;) {
        while ((int32_t)(*REG_SYSINFO_CYCLE - next_frame_at) < 0) { }
        next_frame_at += frame_cyc;

        const uint8_t sw_now       = (uint8_t)(*REG_GPIO_IN & 0xffu);
        const uint8_t pressed      = (uint8_t)(~sw_now);
        const uint8_t pressed_prev = (uint8_t)(~sw_prev);
        const uint8_t edge_press   = (uint8_t)(pressed & ~pressed_prev);
        sw_prev = sw_now;

        if (edge_press & (1u << 2)) {
            fg_idx++; if (fg_idx >= NUM_FG) fg_idx = 0;
        }
        if (edge_press & (1u << 4)) {
            bg_idx++; if (bg_idx >= NUM_BG) bg_idx = 0;
        }

        const int paused_time  = (pressed & (1u << 7)) != 0;
        const int freeze_blink = (pressed & (1u << 0)) != 0;
        const int freeze_mouth = (pressed & (1u << 1)) != 0;
        const int freeze_gaze  = (pressed & (1u << 3)) != 0;

        if (!paused_time) { ticks++; }

        // Saccade.
        if (freeze_gaze) {
            gaze_dx = 0; gaze_dy = 0; saccade_dwell = 0;
        } else if (!paused_time) {
            if (saccade_dwell == 0) {
                gaze_dx = prng_gaze();
                gaze_dy = prng_gaze();
                saccade_dwell = 16u + (prng_next() & 0x3fu);
            } else {
                saccade_dwell--;
            }
        }

        // Blink (~4-s period, 5-frame closure).
        int32_t aperture;
        if (freeze_blink) {
            aperture = EYE_RADIUS;
        } else {
            uint32_t bp = ticks & 0x7fu;
            if      (bp < 120u) aperture = EYE_RADIUS;
            else if (bp < 121u) aperture = 4;
            else if (bp < 122u) aperture = 2;
            else if (bp < 124u) aperture = 0;
            else if (bp < 125u) aperture = 2;
            else if (bp < 126u) aperture = 4;
            else                aperture = EYE_RADIUS;
        }

        // Mouth morph cycle 0→1→2→3→4→3→2→1→0.
        int32_t mouth_state;
        if (freeze_mouth) {
            mouth_state = 0;
        } else {
            uint32_t mp = (ticks >> 3) & 0x7u;
            mouth_state = (mp <= 4u) ? (int32_t)mp : (int32_t)(8u - mp);
        }

        const uint8_t fg_color = fg_palette[fg_idx];
        const uint8_t bg_color = bg_palette[bg_idx];

        render_frame(aperture, gaze_dx, gaze_dy, mouth_state, fg_color, bg_color);

        *HUB75_FLIP = 1u;
        while ((*HUB75_FLIP & 1u) != 0u) { }

        if (ticks >= status_next_tick) {
            status_next_tick += 32;
            uart_puts("[face] ticks=");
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
            uart_putc((gaze_dx >= 0) ? '+' : '-');
            uart_putu((uint32_t)((gaze_dx >= 0) ? gaze_dx : -gaze_dx));
            uart_putc(',');
            uart_putc((gaze_dy >= 0) ? '+' : '-');
            uart_putu((uint32_t)((gaze_dy >= 0) ? gaze_dy : -gaze_dy));
            uart_puts(")\r\n");
        }
    }
}
