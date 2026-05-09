// Mandelbrot set viewer on the 40x22 colored DVI text console.
// Loaded over UART by the bootrom; entered at 0x0000.
//
// All math is Q5.27 signed fixed-point (range ±16, precision ~7.5e-9).
// RV32I has no M-extension and we link without libgcc, so 32x32 → 64-bit
// multiplication is built from four 16x16 splits using __mulsi3.
//
// Layout:
//   row 0       : status (zoom, max_iter, render time in ms)
//   rows 1..21  : 40 x 21 Mandelbrot render (one cell per pixel,
//                 background colour = escape-iteration palette index)
//
// Escape strategy:
//   The standard test |z|² > 4 needs zr²+zi², which would overflow our
//   format whenever |zr| or |zi| grew past ~4. We add a coarse pre-check
//   `|zr| > 2 || |zi| > 2` *before* squaring; once we get past it we
//   know |zr|, |zi| ≤ 2 and the squares safely fit. That keeps the
//   inner squarings within Q5.27's range without ever hand-clamping.
//
// Controls (SW7..SW0, active-low; ~20 ms debounce, edge-triggered):
//   SW0 : zoom in   (step ÷= 2)
//   SW1 : zoom out  (step ×= 2)
//   SW2 : pan left
//   SW3 : pan right
//   SW4 : pan up
//   SW5 : pan down
//   SW6 : reset to default view (cx = -0.5, cy = 0, step = 0.1)
//   SW7 : cycle max_iter (32 → 64 → 128 → 32)

#include <stdint.h>

// ---------------------------------------------------------------------------
// Memory-mapped IO.
// ---------------------------------------------------------------------------
static volatile uint32_t * const REG_GPIO_OUT      = (volatile uint32_t *)0xA0000000;
static volatile uint32_t * const REG_GPIO_IN       = (volatile uint32_t *)0xA0000004;
static volatile uint32_t * const REG_UART_DATA     = (volatile uint32_t *)0xA0001000;
static volatile uint32_t * const REG_UART_STATUS   = (volatile uint32_t *)0xA0001004;
static volatile uint32_t * const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000;
static volatile uint32_t * const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004;
static volatile uint8_t  * const TEXT_VRAM         = (volatile uint8_t  *)0xA0004000;

#define UART_STATUS_TX_READY  (1u << 0)
#define UART_DATA_RX_VALID    (1u << 16)

#define COLS 40
#define ROWS 22
#define GRID_W 40
#define GRID_H 21
#define GRID_TOP 1
#define CELL_STRIDE_LOG2 7

// IRGB palette indices.
#define COL_BLACK        0x0
#define COL_BLUE         0x1
#define COL_GREEN        0x2
#define COL_CYAN         0x3
#define COL_RED          0x4
#define COL_MAGENTA      0x5
#define COL_YELLOW       0x6
#define COL_LIGHT_GRAY   0x7
#define COL_DARK_GRAY    0x8
#define COL_BR_BLUE      0x9
#define COL_BR_GREEN     0xA
#define COL_BR_CYAN      0xB
#define COL_BR_RED       0xC
#define COL_BR_MAGENTA   0xD
#define COL_BR_YELLOW    0xE
#define COL_WHITE        0xF

#define ATTR(fg, bg)     ((uint8_t)(((bg) << 4) | (fg)))
#define ATTR_DEFAULT     ATTR(COL_WHITE, COL_BLACK)

// ---------------------------------------------------------------------------
// libgcc soft routines (RV32I, no M-extension, no libgcc linked).
// ---------------------------------------------------------------------------
unsigned int __mulsi3(unsigned int a, unsigned int b)
{
    unsigned int r = 0;
    while (b) { if (b & 1u) r += a; a <<= 1; b >>= 1; }
    return r;
}
unsigned int __udivsi3(unsigned int a, unsigned int b)
{
    unsigned int q = 0, r = 0;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((a >> i) & 1u);
        if (r >= b) { r -= b; q |= (1u << i); }
    }
    return q;
}
unsigned int __umodsi3(unsigned int a, unsigned int b)
{
    unsigned int r = 0;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((a >> i) & 1u);
        if (r >= b) r -= b;
    }
    return r;
}

// ---------------------------------------------------------------------------
// UART / VRAM / text helpers.
// ---------------------------------------------------------------------------
static void uart_putc(char c)
{
    while ((*REG_UART_STATUS & UART_STATUS_TX_READY) == 0) { }
    *REG_UART_DATA = (uint32_t)(uint8_t)c;
}
static void uart_puts(const char *s) { while (*s) uart_putc(*s++); }

static inline void vram_put(uint32_t row, uint32_t col, char c, uint8_t attr)
{
    uint32_t off = (row << CELL_STRIDE_LOG2) | (col << 1);
    TEXT_VRAM[off + 0] = (uint8_t)c;
    TEXT_VRAM[off + 1] = attr;
}

static void console_clear(char fill, uint8_t attr)
{
    for (uint32_t r = 0; r < ROWS; r++)
        for (uint32_t c = 0; c < 64u; c++)
            vram_put(r, c, fill, attr);
}

static void console_write(uint32_t row, uint32_t col, const char *s, uint8_t attr)
{
    while (*s && col < COLS) vram_put(row, col++, *s++, attr);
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

static void console_write_u32(uint32_t row, uint32_t col, uint32_t v,
                              uint32_t width, uint8_t attr)
{
    char buf[11];
    int n = 0;
    do {
        uint32_t r;
        v = div10(v, &r);
        buf[n++] = (char)('0' + r);
    } while (v && n < (int)sizeof(buf));
    while (n < (int)width && n < (int)sizeof(buf)) buf[n++] = ' ';
    while (n-- > 0 && col < COLS) vram_put(row, col++, buf[n], attr);
}

// ---------------------------------------------------------------------------
// Q5.27 fixed-point and 32x32 → 64 bit signed multiplication.
// ---------------------------------------------------------------------------
typedef int32_t fx_t;
#define FRAC_BITS  27
#define FX_ONE     (1 << FRAC_BITS)        // 1.0 = 0x08000000
#define FX_TWO     (2 << FRAC_BITS)        // 2.0 = 0x10000000
#define FX_FOUR    (4 << FRAC_BITS)        // 4.0 = 0x20000000

// (a * b) >> 27, both signed.
//
// 32x32 → 64 done as four 16x16 partial products. The four pieces
// (ll, lh, hl, hh) sum into a 64-bit value (hi:lo) which we then
// shift right by 27. The carry tracking on `mid` and `lo` matters:
// `lh + hl` and `ll + (mid << 16)` can both overflow 32 bits, and
// dropping that carry would silently lose ~half a bit of precision
// near the high end of the fixed-point range.
static fx_t fix_mul(fx_t a, fx_t b)
{
    int neg = (a ^ b) < 0;
    uint32_t ua = (a < 0) ? (uint32_t)(-a) : (uint32_t)a;
    uint32_t ub = (b < 0) ? (uint32_t)(-b) : (uint32_t)b;

    uint32_t ah = ua >> 16, al = ua & 0xFFFFu;
    uint32_t bh = ub >> 16, bl = ub & 0xFFFFu;

    uint32_t ll = al * bl;   // 16x16 → ≤ 32 bits, no overflow
    uint32_t lh = al * bh;
    uint32_t hl = ah * bl;
    uint32_t hh = ah * bh;

    uint32_t mid       = lh + hl;
    uint32_t mid_carry = (mid < lh) ? 1u : 0u;
    uint32_t lo        = ll + (mid << 16);
    uint32_t lo_carry  = (lo < ll) ? 1u : 0u;
    uint32_t hi        = hh + (mid >> 16) + (mid_carry << 16) + lo_carry;

    // 64-bit (hi:lo) >> 27 = (hi << 5) | (lo >> 27).
    uint32_t r = (hi << (32 - FRAC_BITS)) | (lo >> FRAC_BITS);
    return neg ? -(fx_t)r : (fx_t)r;
}

// ---------------------------------------------------------------------------
// Mandelbrot kernel.
// ---------------------------------------------------------------------------
static int mandel_iter(fx_t cr, fx_t ci, int max_iter)
{
    fx_t zr = 0, zi = 0;
    for (int i = 0; i < max_iter; i++) {
        // Coarse bailout: if |zr|>2 or |zi|>2 we already escaped.
        // This also guards the squarings below from overflowing Q5.27
        // (zr² up to 4 fits, but say zr=4 → zr²=16 wouldn't).
        if (zr >  FX_TWO || zr < -FX_TWO ||
            zi >  FX_TWO || zi < -FX_TWO)
            return i;
        fx_t zr2 = fix_mul(zr, zr);
        fx_t zi2 = fix_mul(zi, zi);
        if (zr2 + zi2 > FX_FOUR) return i;
        fx_t zrzi = fix_mul(zr, zi);
        zi = (zrzi << 1) + ci;
        zr = zr2 - zi2 + cr;
    }
    return max_iter;
}

// 16-color escape-time palette. Black is reserved for "in the set"
// (iter >= max_iter), so this table never includes it.
static const uint8_t PALETTE[16] = {
    COL_BLUE,        COL_BR_BLUE,    COL_CYAN,         COL_BR_CYAN,
    COL_GREEN,       COL_BR_GREEN,   COL_BR_YELLOW,    COL_YELLOW,
    COL_BR_RED,      COL_RED,        COL_BR_MAGENTA,   COL_MAGENTA,
    COL_WHITE,       COL_LIGHT_GRAY, COL_DARK_GRAY,    COL_BR_BLUE,
};

// ---------------------------------------------------------------------------
// View state.
// ---------------------------------------------------------------------------
// 0.1 in Q5.27 = round(0.1 * 2^27) = 13421773 = 0x00CCCCCD.
#define DEFAULT_STEP_FX  ((fx_t)0x00CCCCCD)
// -0.5 in Q5.27 = -(1 << 26) = -0x04000000.
#define DEFAULT_CX_FX    ((fx_t)-0x04000000)
#define DEFAULT_CY_FX    ((fx_t)0)
#define DEFAULT_MAX_ITER 32

#define ZOOM_MAX_LOG2    14   // step  >> 14 still carries useful precision
#define ZOOM_MIN_LOG2    -3   // step  << 3  is wider than the whole set

static fx_t      view_cx;
static fx_t      view_cy;
static fx_t      view_step;
static int       view_zoom_log2;   // 0 = default; +N = zoomed in by 2^N
static int       view_max_iter;
static uint32_t  last_render_cycles;

static void reset_view(void)
{
    view_cx        = DEFAULT_CX_FX;
    view_cy        = DEFAULT_CY_FX;
    view_step      = DEFAULT_STEP_FX;
    view_zoom_log2 = 0;
    view_max_iter  = DEFAULT_MAX_ITER;
}

// ---------------------------------------------------------------------------
// Render.
// ---------------------------------------------------------------------------
static void render(void)
{
    uint32_t t0 = *REG_SYSINFO_CYCLE;

    // ci_top corresponds to row=0 (top of the screen, highest imaginary part).
    // Image-space y grows downward, but we negate `step` so the math y axis
    // is conventionally pointing up.
    fx_t ci = view_cy + view_step * (GRID_H / 2);

    for (int row = 0; row < GRID_H; row++) {
        fx_t cr = view_cx - view_step * (GRID_W / 2);
        for (int col = 0; col < GRID_W; col++) {
            int      iter  = mandel_iter(cr, ci, view_max_iter);
            uint8_t  color = (iter >= view_max_iter) ? COL_BLACK
                                                     : PALETTE[iter & 0xF];
            vram_put(GRID_TOP + row, col, ' ', ATTR(COL_BLACK, color));
            cr += view_step;
        }
        ci -= view_step;
    }

    last_render_cycles = *REG_SYSINFO_CYCLE - t0;
}

static void paint_status(void)
{
    const uint8_t BANNER = ATTR(COL_BR_YELLOW, COL_BLUE);
    const uint8_t LBL    = ATTR(COL_BR_CYAN,   COL_BLUE);
    const uint8_t VAL    = ATTR(COL_WHITE,     COL_BLUE);

    for (uint32_t c = 0; c < COLS; c++) vram_put(0, c, ' ', BANNER);
    console_write    (0,  0, "Mandelbrot",        BANNER);
    console_write    (0, 12, "zm=",               LBL);
    // zoom factor = 2^view_zoom_log2; clamp to 1 if zoomed out.
    uint32_t zoom_disp = (view_zoom_log2 >= 0)
        ? (1u << view_zoom_log2)
        : 0u;  // 0 = "wider than default" indicator
    console_write_u32(0, 15, zoom_disp, 4, VAL);
    console_write    (0, 20, "it=",               LBL);
    console_write_u32(0, 23, view_max_iter, 3,    VAL);
    console_write    (0, 27, "t=",                LBL);

    uint32_t freq_per_ms = *REG_SYSINFO_FREQ / 1000u;
    if (freq_per_ms == 0) freq_per_ms = 1;
    uint32_t ms = __udivsi3(last_render_cycles, freq_per_ms);
    console_write_u32(0, 29, ms, 5, VAL);
    console_write    (0, 34, "ms",                LBL);
}

// ---------------------------------------------------------------------------
// Entry stub.
// ---------------------------------------------------------------------------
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
    uart_puts("\r\nuser_mandelbrot: Q5.27 Mandelbrot viewer @ 0x0000\r\n");

    console_clear(' ', ATTR_DEFAULT);
    reset_view();
    render();
    paint_status();

    // Switch debounce: same approach as life.c — sample on a 20 ms gate
    // (well past mechanical bounce) and seed prev_sw from the live state
    // so a held button at boot does not phantom-fire on the first sample.
    uint32_t prev_sw = *REG_GPIO_IN & 0xFFu;
    const uint32_t sw_period = *REG_SYSINFO_FREQ / 50u;  // ~20 ms
    uint32_t next_sw = *REG_SYSINFO_CYCLE + sw_period;

    static const int MAX_ITER_CYCLE[3] = { 32, 64, 128 };
    int iter_idx = 0;

    for (;;) {
        // Edge-triggered switch decode.
        uint32_t edge = 0;
        if ((int32_t)(*REG_SYSINFO_CYCLE - next_sw) >= 0) {
            uint32_t sw = *REG_GPIO_IN & 0xFFu;
            edge = (~sw) & prev_sw;
            prev_sw = sw;
            next_sw += sw_period;
        }

        int dirty = 0;

        if (edge & 0x01u) {  // SW0: zoom in
            if (view_zoom_log2 < ZOOM_MAX_LOG2) {
                view_step >>= 1;
                view_zoom_log2++;
                dirty = 1;
            }
        }
        if (edge & 0x02u) {  // SW1: zoom out
            if (view_zoom_log2 > ZOOM_MIN_LOG2) {
                view_step <<= 1;
                view_zoom_log2--;
                dirty = 1;
            }
        }
        if (edge & 0x04u) { view_cx -= (view_step << 3); dirty = 1; }  // SW2: pan left
        if (edge & 0x08u) { view_cx += (view_step << 3); dirty = 1; }  // SW3: pan right
        if (edge & 0x10u) { view_cy += (view_step << 3); dirty = 1; }  // SW4: pan up
        if (edge & 0x20u) { view_cy -= (view_step << 3); dirty = 1; }  // SW5: pan down
        if (edge & 0x40u) { reset_view(); iter_idx = 0; dirty = 1; }   // SW6: reset
        if (edge & 0x80u) {                                             // SW7: cycle iter
            iter_idx++;
            if (iter_idx >= 3) iter_idx = 0;
            view_max_iter = MAX_ITER_CYCLE[iter_idx];
            dirty = 1;
        }

        // UART loopback for debug.
        uint32_t rx = *REG_UART_DATA;
        if (rx & UART_DATA_RX_VALID) uart_putc((char)(rx & 0xffu));

        if (dirty) {
            render();
            paint_status();
        }
    }
}
