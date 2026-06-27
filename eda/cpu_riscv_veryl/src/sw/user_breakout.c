// Simple breakout / brick-breaker on the 64x64 HUB75 panel (double-
// buffered VRAM at 0xA000_5000, FLIP register at 0xA000_6000).
//
// Layout
//   rows  0..15  : 4 rows × 8 cols of bricks (each 8 px wide × 4 tall)
//   rows 16..59  : playfield
//   rows 60..61  : paddle (12 px wide × 2 tall)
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

#define PANEL_W 64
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
#define BRICK_COLS 8
#define BRICK_W    8     // px per brick (column stride)
#define BRICK_H    4     // px per brick (row stride)
// Visible brick body is (BRICK_W-1) × (BRICK_H-1); the spare pixel is a
// 1-px gap so individual blocks read clearly on the panel.
#define BRICK_GAP  1

#define PADDLE_Y      60
#define PADDLE_W      12
#define PADDLE_H      2
#define BALL_SIZE     2  // 2×2 px

#define INIT_LIVES    3

static const uint8_t brick_row_color[BRICK_ROWS] = {
    HC_RED, HC_YELLOW, HC_GREEN, HC_BLUE,
};

// One bit per brick, 8 columns per row. 0xFF = full row alive.
static uint8_t bricks[BRICK_ROWS];

static int32_t  paddle_x;
static int32_t  ball_x;
static int32_t  ball_y;
static int32_t  ball_dx;
static int32_t  ball_dy;
static uint32_t lives;
static uint8_t  ball_stuck;     // 1 when ball is parked on the paddle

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

// Shift-subtract divide-by-10 (RV32IC / -nostdlib path can't pull libgcc).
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

// --- Drawing primitives ---
static inline void put_px(int32_t x, int32_t y, uint8_t color)
{
    if (x < 0 || x >= PANEL_W || y < 0 || y >= PANEL_H) { return; }
    HUB75_VRAM[(uint32_t)y * PANEL_W + (uint32_t)x] = (uint8_t)(color & 0x7u);
}

static void fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t color)
{
    if (w <= 0 || h <= 0) { return; }
    int32_t x0 = x        < 0       ? 0       : x;
    int32_t y0 = y        < 0       ? 0       : y;
    int32_t x1 = (x + w) > PANEL_W  ? PANEL_W : x + w;
    int32_t y1 = (y + h) > PANEL_H  ? PANEL_H : y + h;
    for (int32_t yy = y0; yy < y1; yy++) {
        for (int32_t xx = x0; xx < x1; xx++) {
            HUB75_VRAM[(uint32_t)yy * PANEL_W + (uint32_t)xx] = color;
        }
    }
}

static void clear_panel(uint8_t color)
{
    for (uint32_t i = 0; i < (uint32_t)PANEL_W * PANEL_H; i++) {
        HUB75_VRAM[i] = color;
    }
}

// --- Game-state helpers ---
static void reset_bricks(void)
{
    for (int r = 0; r < BRICK_ROWS; r++) {
        bricks[r] = 0xffu;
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
    int32_t br = ny >> 2;            // / BRICK_H, BRICK_H = 4
    int32_t bc = nx >> 3;            // / BRICK_W, BRICK_W = 8
    uint8_t bit = (uint8_t)(1u << (uint32_t)bc);
    if (bricks[br] & bit) {
        bricks[br] = (uint8_t)(bricks[br] & ~bit);
        return 1;
    }
    return 0;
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
    uart_puts("\r\nuser_breakout: 64x64 HUB75 brick-breaker\r\n");
    uart_puts("  SW7=left  SW0=right  SW5=launch  SW3=reset\r\n");

    full_reset();

    const uint32_t freq_hz   = *REG_SYSINFO_FREQ;
    const uint32_t frame_cyc = freq_hz >> 5; // ~32 fps
    uint32_t next_frame_at   = *REG_SYSINFO_CYCLE + frame_cyc;
    uint32_t status_next_tick = 32;
    uint32_t ticks           = 0;

    uint8_t sw_prev = 0xffu; // all released

    for (;;) {
        // --- Frame pacing ---
        while ((int32_t)(*REG_SYSINFO_CYCLE - next_frame_at) < 0) { }
        next_frame_at += frame_cyc;
        ticks++;

        const uint8_t sw_now   = (uint8_t)(*REG_GPIO_IN & 0xffu);
        const uint8_t pressed  = (uint8_t)(~sw_now);
        const uint8_t pressed_prev = (uint8_t)(~sw_prev);
        const uint8_t edge_press   = (uint8_t)(pressed & ~pressed_prev);
        sw_prev = sw_now;

        // --- SW3 soft reset (on press edge to avoid retriggering) ---
        if (edge_press & (1u << 3)) {
            full_reset();
        }

        // --- Paddle movement (continuous while held) ---
        if (pressed & (1u << 7)) {
            paddle_x--;
            if (paddle_x < 0) { paddle_x = 0; }
        }
        if (pressed & (1u << 0)) {
            paddle_x++;
            if (paddle_x > PANEL_W - PADDLE_W) { paddle_x = PANEL_W - PADDLE_W; }
        }

        if (ball_stuck) {
            // Ball follows the paddle until launched.
            ball_x = paddle_x + (PADDLE_W / 2);
            ball_y = PADDLE_Y - BALL_SIZE;
            if (edge_press & (1u << 5)) {
                ball_dx     = +1;
                ball_dy     = -1;
                ball_stuck  = 0u;
            }
        } else {
            // --- Ball physics ---
            // Move X first, then Y. Splitting the axes lets us bounce
            // independently when the ball hits a corner.
            int32_t nx = ball_x + ball_dx;
            int32_t ny = ball_y;

            // Wall — x axis
            if (nx < 0) {
                nx = 0;
                ball_dx = -ball_dx;
            } else if (nx > PANEL_W - BALL_SIZE) {
                nx = PANEL_W - BALL_SIZE;
                ball_dx = -ball_dx;
            }

            // Brick — x axis. Check the ball's leading edge.
            int32_t probe_x = (ball_dx > 0) ? (nx + BALL_SIZE - 1) : nx;
            int32_t probe_y_top = ny;
            int32_t probe_y_bot = ny + BALL_SIZE - 1;
            if (try_break_brick(probe_x, probe_y_top) ||
                try_break_brick(probe_x, probe_y_bot)) {
                ball_dx = -ball_dx;
                nx = ball_x; // stay put on this axis
            }

            ball_x = nx;

            // Now Y axis
            ny = ball_y + ball_dy;

            // Wall — top
            if (ny < 0) {
                ny = 0;
                ball_dy = -ball_dy;
            }

            // Brick — y axis
            int32_t probe_y = (ball_dy > 0) ? (ny + BALL_SIZE - 1) : ny;
            int32_t probe_x_l = ball_x;
            int32_t probe_x_r = ball_x + BALL_SIZE - 1;
            if (try_break_brick(probe_x_l, probe_y) ||
                try_break_brick(probe_x_r, probe_y)) {
                ball_dy = -ball_dy;
                ny = ball_y;
            }

            // Paddle bounce (only when descending)
            if (ball_dy > 0) {
                int32_t ball_bot = ny + BALL_SIZE - 1;
                if (ball_bot >= PADDLE_Y && ball_bot < PADDLE_Y + PADDLE_H) {
                    int32_t bx_l = ball_x;
                    int32_t bx_r = ball_x + BALL_SIZE - 1;
                    if (bx_r >= paddle_x && bx_l < paddle_x + PADDLE_W) {
                        ball_dy = -1;
                        // Steer dx based on where on the paddle we hit:
                        // left third → leftward, right third → rightward.
                        int32_t hit  = (ball_x + (BALL_SIZE / 2)) - paddle_x;
                        if      (hit < PADDLE_W / 3)            { ball_dx = -1; }
                        else if (hit >= 2 * PADDLE_W / 3)       { ball_dx = +1; }
                        // middle: keep existing dx (or coerce to non-zero)
                        if (ball_dx == 0) { ball_dx = +1; }
                        ny = PADDLE_Y - BALL_SIZE;
                    }
                }
            }

            // Floor — lose a life and re-park, or restart if out of lives.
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

            // Wall clear → rebuild.
            if (!bricks_remain()) {
                reset_bricks();
            }
        }

        // --- Render the frame into the back buffer ---
        clear_panel(HC_BLACK);

        // Bricks
        for (int r = 0; r < BRICK_ROWS; r++) {
            uint8_t row = bricks[r];
            if (row == 0) { continue; }
            int32_t y = r * BRICK_H;
            for (int c = 0; c < BRICK_COLS; c++) {
                if (row & (uint8_t)(1u << c)) {
                    fill_rect(c * BRICK_W, y,
                              BRICK_W - BRICK_GAP, BRICK_H - BRICK_GAP,
                              brick_row_color[r]);
                }
            }
        }

        // Paddle
        fill_rect(paddle_x, PADDLE_Y, PADDLE_W, PADDLE_H, HC_WHITE);

        // Ball
        fill_rect(ball_x, ball_y, BALL_SIZE, BALL_SIZE, HC_WHITE);

        // Lives indicator — 2-px dots, lower-right corner.
        for (uint32_t i = 0; i < lives; i++) {
            int32_t lx = PANEL_W - 2 - (int32_t)(i * 3);
            int32_t ly = PANEL_H - 2;
            fill_rect(lx, ly, 2, 2, HC_WHITE);
        }

        // --- Page-flip + v-sync wait ---
        *HUB75_FLIP = 1u;
        while ((*HUB75_FLIP & 1u) != 0u) { }

        // --- ~1 Hz UART status ---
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
