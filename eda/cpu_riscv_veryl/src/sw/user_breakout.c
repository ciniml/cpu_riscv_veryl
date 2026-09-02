// Simple breakout / brick-breaker on a 128x64 HUB75 display
// (4 panels of 64x32 chained as a single 256x32 strip, folded as 2x2).
//
// Display coordinates (display_y, display_x), y in [0,64), x in [0,128):
//   y < 32 :  physical top  row of the 2x2 panel grid
//   y ≥ 32 :  physical bottom row of the 2x2 panel grid
//
// Chain mapping (the controller sees pixels laid out linearly along the
// shift register, 256 cells per scan-row, SCAN_DIV=16 rows):
//   chain_y = display_y mod 32
//   chain_x = display_x + (display_y < 32 ? 0 : 128)
//
// VRAM is 4-bit-per-pixel packed (2 pixels per byte, low nibble = even
// chain_x, high nibble = odd). 4 KiB region at 0xA000_5000. FLIP reg
// at 0xA000_6000 (same as before, ctl region starts at byte offset
// 0x1000).
//
// Layout
//   rows  0..23  : 4 rows × 16 cols of bricks (each 8 px wide × 6 tall)
//   rows 24..59  : playfield
//   rows 60..61  : paddle (24 px wide × 2 tall)
//   rows 62..63  : status — 3 dots in the lower-right show lives left
//
// Switch controls (active-low pmod switches)
//   SW7 — paddle left   (continuous while held)
//   SW0 — paddle right  (continuous while held)
//   SW5 — launch ball   (when ball is sitting on the paddle)
//   SW3 — soft reset    (rebuild brick wall, reset lives, restick)

#include <stdint.h>

static volatile uint32_t * const REG_GPIO_IN       = (volatile uint32_t *)0xA0000004;
static volatile uint32_t * const REG_UART_DATA     = (volatile uint32_t *)0xA0001000;
static volatile uint32_t * const REG_UART_STATUS   = (volatile uint32_t *)0xA0001004;
static volatile uint32_t * const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000;
static volatile uint32_t * const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004;
static volatile uint8_t  * const HUB75_VRAM        = (volatile uint8_t  *)0xA0005000;
static volatile uint32_t * const HUB75_FLIP        = (volatile uint32_t *)0xA0006000;

#define UART_STATUS_TX_READY (1u << 0)

#define PANEL_W 128
#define PANEL_H 64

// HUB75 pixel byte: bit2=R bit1=G bit0=B → 8 colours.
#define HC_BLACK   0x0
#define HC_BLUE    0x1
#define HC_GREEN   0x2
#define HC_CYAN    0x3
#define HC_RED     0x4
#define HC_MAGENTA 0x5
#define HC_YELLOW  0x6
#define HC_WHITE   0x7

#define BRICK_ROWS 4
#define BRICK_COLS 16
#define BRICK_W    8     // px per brick (column stride, power-of-2 so /,% lower to shifts)
#define BRICK_H    8     // px per brick (row stride, power-of-2)
#define BRICK_GAP  1     // 1-px gap between bricks for readability
#define LOG2_BRICK_W 3
#define LOG2_BRICK_H 3

#define PADDLE_Y      60
#define PADDLE_W      24
#define PADDLE_H      2
#define BALL_SIZE     2  // 2×2 px

#define INIT_LIVES    3

// Packed VRAM dimensions: 128*64/2 = 4096 bytes. The 4-panel chain is
// 256 cols × 32 rows; one VRAM row = 128 bytes (pair count).
#define CHAIN_BYTES_PER_ROW 128
#define VRAM_BYTES          (CHAIN_BYTES_PER_ROW * 32)

static const uint8_t brick_row_color[BRICK_ROWS] = {
    HC_RED, HC_YELLOW, HC_GREEN, HC_BLUE,
};

// One bit per brick, 16 columns per row. 0xFFFF = full row alive.
static uint16_t bricks[BRICK_ROWS];

static int32_t  paddle_x;
static int32_t  ball_x;
static int32_t  ball_y;
static int32_t  ball_dx;
static int32_t  ball_dy;
static uint32_t lives;
static uint8_t  ball_stuck;

// --- UART helpers (debug only) ---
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

// --- Game-state helpers ---
static void reset_bricks(void)
{
    for (int r = 0; r < BRICK_ROWS; r++) {
        bricks[r] = 0xffffu;
    }
}

static int bricks_remain(void)
{
    return (bricks[0] | bricks[1] | bricks[2] | bricks[3]) != 0;
}

static void stick_ball(void)
{
    ball_x     = paddle_x + (PADDLE_W / 2);
    ball_y     = PADDLE_Y - BALL_SIZE;
    ball_dx    = 0;
    ball_dy    = 0;
    ball_stuck = 1u;
}

static void full_reset(void)
{
    paddle_x = (PANEL_W - PADDLE_W) / 2;
    reset_bricks();
    lives = INIT_LIVES;
    stick_ball();
}

// Returns 1 if the proposed (nx, ny) ball position hits a still-alive
// brick. Clears the brick and the caller is expected to bounce.
static int try_break_brick(int32_t nx, int32_t ny)
{
    if (ny < 0 || ny >= BRICK_ROWS * BRICK_H) { return 0; }
    if (nx < 0 || nx >= BRICK_COLS * BRICK_W) { return 0; }
    // Don't bounce off the 1-px gaps (they're visually empty).
    if ((nx & (BRICK_W - 1)) >= (BRICK_W - BRICK_GAP)) { return 0; }
    if ((ny & (BRICK_H - 1)) >= (BRICK_H - BRICK_GAP)) { return 0; }
    int32_t br = ny >> LOG2_BRICK_H;
    int32_t bc = nx >> LOG2_BRICK_W;
    uint16_t bit = (uint16_t)(1u << (uint32_t)bc);
    if (bricks[br] & bit) {
        bricks[br] = (uint16_t)(bricks[br] & ~bit);
        return 1;
    }
    return 0;
}

// --- Rendering helpers (single-pixel queries; no per-pixel writes) ---
// Returns the colour of display-pixel (x, y) given the current game
// state. Called twice per VRAM byte (one even + one odd chain_x pixel)
// during the full-frame redraw below.
static uint8_t pixel_at(int32_t x, int32_t y)
{
    // Brick wall (top region).
    if (y < BRICK_ROWS * BRICK_H && x < BRICK_COLS * BRICK_W) {
        if ((y & (BRICK_H - 1)) < (BRICK_H - BRICK_GAP) &&
            (x & (BRICK_W - 1)) < (BRICK_W - BRICK_GAP)) {
            int32_t br = y >> LOG2_BRICK_H;
            int32_t bc = x >> LOG2_BRICK_W;
            if (bricks[br] & (uint16_t)(1u << (uint32_t)bc)) {
                return brick_row_color[br];
            }
        }
    }
    // Paddle.
    if (y >= PADDLE_Y && y < PADDLE_Y + PADDLE_H &&
        x >= paddle_x && x < paddle_x + PADDLE_W) {
        return HC_WHITE;
    }
    // Ball.
    if (y >= ball_y && y < ball_y + BALL_SIZE &&
        x >= ball_x && x < ball_x + BALL_SIZE) {
        return HC_WHITE;
    }
    // Lives indicator (lower-right corner).
    if (y >= PANEL_H - 2 && y < PANEL_H) {
        for (uint32_t i = 0; i < lives; i++) {
            int32_t lx = PANEL_W - 2 - (int32_t)(i * 3);
            if (x >= lx && x < lx + 2) {
                return HC_WHITE;
            }
        }
    }
    return HC_BLACK;
}

// Full-frame redraw into the back buffer. Iterates the chain (32 rows ×
// 128 pair-bytes) and packs two pixels per byte. Display coords are
// mapped from chain coords via the 2x2 fold.
static void render_frame(void)
{
    for (uint32_t chain_y = 0; chain_y < 32; chain_y++) {
        uint32_t row_base = chain_y * CHAIN_BYTES_PER_ROW;
        for (uint32_t pair = 0; pair < CHAIN_BYTES_PER_ROW; pair++) {
            uint32_t chain_x_even = pair << 1;
            // Chain → display fold.
            int32_t display_y;
            int32_t display_x;
            if (chain_x_even < 128) {
                display_y = (int32_t)chain_y;
                display_x = (int32_t)chain_x_even;
            } else {
                display_y = (int32_t)(chain_y + 32);
                display_x = (int32_t)(chain_x_even - 128);
            }
            uint8_t left  = pixel_at(display_x,     display_y);
            uint8_t right = pixel_at(display_x + 1, display_y);
            HUB75_VRAM[row_base + pair] =
                (uint8_t)((left & 7) | ((right & 7) << 4));
        }
    }
}

// --- Entry stub (linked to .text.init) ---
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
    uart_puts("\r\nuser_breakout: 128x64 (4-panel chain) HUB75 brick-breaker\r\n");
    uart_puts("  SW7=left  SW0=right  SW5=launch  SW3=reset\r\n");

    full_reset();

    const uint32_t freq_hz   = *REG_SYSINFO_FREQ;
    const uint32_t frame_cyc = freq_hz >> 5; // ~32 fps
    uint32_t next_frame_at   = *REG_SYSINFO_CYCLE + frame_cyc;
    uint32_t status_next_tick = 32;
    uint32_t ticks           = 0;

    uint8_t sw_prev = 0xffu;

    for (;;) {
        while ((int32_t)(*REG_SYSINFO_CYCLE - next_frame_at) < 0) { }
        next_frame_at += frame_cyc;
        ticks++;

        const uint8_t sw_now       = (uint8_t)(*REG_GPIO_IN & 0xffu);
        const uint8_t pressed      = (uint8_t)(~sw_now);
        const uint8_t pressed_prev = (uint8_t)(~sw_prev);
        const uint8_t edge_press   = (uint8_t)(pressed & ~pressed_prev);
        sw_prev = sw_now;

        if (edge_press & (1u << 3)) {
            full_reset();
        }

        if (pressed & (1u << 7)) {
            paddle_x--;
            if (paddle_x < 0) { paddle_x = 0; }
        }
        if (pressed & (1u << 0)) {
            paddle_x++;
            if (paddle_x > PANEL_W - PADDLE_W) { paddle_x = PANEL_W - PADDLE_W; }
        }

        if (ball_stuck) {
            ball_x = paddle_x + (PADDLE_W / 2);
            ball_y = PADDLE_Y - BALL_SIZE;
            if (edge_press & (1u << 5)) {
                ball_dx     = +1;
                ball_dy     = -1;
                ball_stuck  = 0u;
            }
        } else {
            // Ball physics — X axis first.
            int32_t nx = ball_x + ball_dx;
            int32_t ny = ball_y;
            if (nx < 0) {
                nx = 0; ball_dx = -ball_dx;
            } else if (nx > PANEL_W - BALL_SIZE) {
                nx = PANEL_W - BALL_SIZE; ball_dx = -ball_dx;
            }
            int32_t probe_x = (ball_dx > 0) ? (nx + BALL_SIZE - 1) : nx;
            if (try_break_brick(probe_x, ny) ||
                try_break_brick(probe_x, ny + BALL_SIZE - 1)) {
                ball_dx = -ball_dx;
                nx = ball_x;
            }
            ball_x = nx;

            // Y axis.
            ny = ball_y + ball_dy;
            if (ny < 0) {
                ny = 0; ball_dy = -ball_dy;
            }
            int32_t probe_y = (ball_dy > 0) ? (ny + BALL_SIZE - 1) : ny;
            if (try_break_brick(ball_x, probe_y) ||
                try_break_brick(ball_x + BALL_SIZE - 1, probe_y)) {
                ball_dy = -ball_dy;
                ny = ball_y;
            }

            // Paddle.
            if (ball_dy > 0) {
                int32_t ball_bot = ny + BALL_SIZE - 1;
                if (ball_bot >= PADDLE_Y && ball_bot < PADDLE_Y + PADDLE_H) {
                    int32_t bx_l = ball_x;
                    int32_t bx_r = ball_x + BALL_SIZE - 1;
                    if (bx_r >= paddle_x && bx_l < paddle_x + PADDLE_W) {
                        ball_dy = -1;
                        int32_t hit  = (ball_x + (BALL_SIZE / 2)) - paddle_x;
                        if      (hit < PADDLE_W / 3)            { ball_dx = -1; }
                        else if (hit >= 2 * PADDLE_W / 3)       { ball_dx = +1; }
                        if (ball_dx == 0) { ball_dx = +1; }
                        ny = PADDLE_Y - BALL_SIZE;
                    }
                }
            }

            if (ny > PANEL_H - BALL_SIZE) {
                if (lives > 0u) { lives--; }
                if (lives == 0u) {
                    reset_bricks();
                    lives = INIT_LIVES;
                }
                stick_ball();
            } else {
                ball_y = ny;
            }

            if (!bricks_remain()) {
                reset_bricks();
            }
        }

        // --- Render into the back buffer + v-sync flip ---
        render_frame();
        *HUB75_FLIP = 1u;
        while ((*HUB75_FLIP & 1u) != 0u) { }

        if (ticks >= status_next_tick) {
            status_next_tick += 32;
            uart_puts("[breakout] paddle=");
            uart_putu((uint32_t)paddle_x);
            uart_puts(" ball=(");
            uart_putu((uint32_t)ball_x);
            uart_putc(',');
            uart_putu((uint32_t)ball_y);
            uart_puts(") lives=");
            uart_putu(lives);
            uart_puts(" stuck=");
            uart_putu((uint32_t)ball_stuck);
            uart_puts("\r\n");
        }
    }
}
