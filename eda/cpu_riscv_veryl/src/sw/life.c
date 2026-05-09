// Conway's Game of Life on the 40x22 colored DVI text console.
// Loaded over UART by the bootrom; entered at 0x0000.
//
// Layout (mirror of CLAUDE.md attr-byte format: {bg[7:4], fg[3:0]}):
//   row 0       : title + current pattern name + [P] when paused
//   rows 1..20  : 40 x 20 toroidal Life grid (B3/S23)
//   row 21      : status (generation / alive count / SW hint)
//
// Each grid byte stores {age[7:1], alive[0]}. The alive bit drives the
// neighbour count; the age field drives the cell colour ramp:
//     age=1 (newborn) → bright yellow
//     age=2..6        → green
//     age=7..14       → bright cyan
//     age=15..30      → bright blue
//     age>=31         → blue (long-lived stable cell)
//
// Controls (SW7..SW0 on the Pmod baseboard, active-low; edge-triggered):
//   SW0 : pause / resume
//   SW1 : single step (only meaningful while paused)
//   SW2 : new random pattern (seed = current cycle counter)
//   SW3 : cycle through preset patterns
//
// Two grids are toggled between with pointer swap so updates don't
// clobber the cells still being read by the same generation.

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
#define GRID_H 20
#define GRID_TOP 1
#define CELL_STRIDE_LOG2 7  // 1 << 7 = 128 bytes per row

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
// UART / VRAM helpers.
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

// Plain shift-subtract long division (32 iterations).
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
    while (n < (int)width && n < (int)sizeof(buf)) buf[n++] = '0';
    while (n-- > 0 && col < COLS) vram_put(row, col++, buf[n], attr);
}

// ---------------------------------------------------------------------------
// Game state.
// ---------------------------------------------------------------------------
#define ALIVE_MASK 0x01u
#define AGE_SHIFT  1

static uint8_t grid_a[GRID_H][GRID_W];
static uint8_t grid_b[GRID_H][GRID_W];
static uint8_t (*grid_cur)[GRID_W]  = grid_a;
static uint8_t (*grid_next)[GRID_W] = grid_b;

// xorshift32 — non-zero state required.
static uint32_t rng_state = 0x12345678u;
static uint32_t rng(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static uint8_t age_color(uint32_t age)
{
    if (age <= 1)  return COL_BR_YELLOW;
    if (age <= 6)  return COL_BR_GREEN;
    if (age <= 14) return COL_BR_CYAN;
    if (age <= 30) return COL_BR_BLUE;
    return COL_BLUE;
}

static void render_grid(void)
{
    for (uint32_t r = 0; r < GRID_H; r++) {
        for (uint32_t c = 0; c < GRID_W; c++) {
            uint8_t cell = grid_cur[r][c];
            if (cell & ALIVE_MASK) {
                uint8_t bg = age_color(cell >> AGE_SHIFT);
                vram_put(GRID_TOP + r, c, ' ', ATTR(COL_BLACK, bg));
            } else {
                vram_put(GRID_TOP + r, c, ' ', ATTR(COL_BLACK, COL_BLACK));
            }
        }
    }
}

// Wrap helpers for the toroidal topology.
static inline uint32_t wrap_x(int32_t x) {
    if (x < 0) return GRID_W - 1;
    if (x >= GRID_W) return 0;
    return (uint32_t)x;
}
static inline uint32_t wrap_y(int32_t y) {
    if (y < 0) return GRID_H - 1;
    if (y >= GRID_H) return 0;
    return (uint32_t)y;
}

static uint32_t step(void)
{
    uint32_t alive_total = 0;
    for (int32_t r = 0; r < GRID_H; r++) {
        uint32_t rm = wrap_y(r - 1);
        uint32_t rp = wrap_y(r + 1);
        for (int32_t c = 0; c < GRID_W; c++) {
            uint32_t cm = wrap_x(c - 1);
            uint32_t cp = wrap_x(c + 1);
            int n =
                (grid_cur[rm][cm] & 1) + (grid_cur[rm][c] & 1) + (grid_cur[rm][cp] & 1) +
                (grid_cur[r ][cm] & 1) +                          (grid_cur[r ][cp] & 1) +
                (grid_cur[rp][cm] & 1) + (grid_cur[rp][c] & 1) + (grid_cur[rp][cp] & 1);
            uint8_t cur       = grid_cur[r][c];
            uint8_t was_alive = cur & 1;
            uint8_t age       = cur >> 1;
            uint8_t next_alive = was_alive ? ((n == 2 || n == 3) ? 1 : 0)
                                           : ((n == 3) ? 1 : 0);
            uint8_t next_age;
            if (next_alive) {
                next_age = (was_alive && age < 127) ? (age + 1) : 1;
                alive_total++;
            } else {
                next_age = 0;
            }
            grid_next[r][c] = (next_age << AGE_SHIFT) | next_alive;
        }
    }
    uint8_t (*tmp)[GRID_W] = grid_cur;
    grid_cur  = grid_next;
    grid_next = tmp;
    return alive_total;
}

// ---------------------------------------------------------------------------
// Patterns. Cells are stored as plain ASCII rows (' ' = dead, '#' = alive).
// `rows` and `cols` are <= 20 / <= 40 so fit in unsigned char.
// ---------------------------------------------------------------------------
typedef struct {
    const char    *name;
    unsigned char  rows, cols;
    unsigned char  origin_r, origin_c;
    const char    *cells;
} Pattern;

static const Pattern PAT_GLIDER_GUN = {
    "Glider Gun", 9, 36, 5, 2,
    "........................#..........."
    "......................#.#..........."
    "............##......##............##"
    "...........#...#....##............##"
    "##........#.....#...##.............."
    "##........#...#.##....#.#..........."
    "..........#.....#.......#..........."
    "...........#...#...................."
    "............##......................"
};

static const Pattern PAT_R_PENTO = {
    "R-pentomino", 3, 3, 9, 18,
    ".##"
    "##."
    ".#."
};

static const Pattern PAT_ACORN = {
    "Acorn", 3, 7, 9, 16,
    ".#....."
    "...#..."
    "##..###"
};

static const Pattern PAT_PULSAR = {
    "Pulsar", 13, 13, 3, 13,
    "..###...###.."
    "............."
    "#....#.#....#"
    "#....#.#....#"
    "#....#.#....#"
    "..###...###.."
    "............."
    "..###...###.."
    "#....#.#....#"
    "#....#.#....#"
    "#....#.#....#"
    "............."
    "..###...###.."
};

static const Pattern *const PRESETS[] = {
    &PAT_GLIDER_GUN, &PAT_R_PENTO, &PAT_ACORN, &PAT_PULSAR,
};
#define NUM_PRESETS ((int)(sizeof(PRESETS) / sizeof(PRESETS[0])))

static void grid_clear(void)
{
    for (uint32_t r = 0; r < GRID_H; r++)
        for (uint32_t c = 0; c < GRID_W; c++)
            grid_cur[r][c] = 0;
}

static void load_random(void)
{
    grid_clear();
    // ~25% density gives lively-but-not-saturated soup.
    for (uint32_t r = 0; r < GRID_H; r++)
        for (uint32_t c = 0; c < GRID_W; c++)
            grid_cur[r][c] = ((rng() & 0x3u) == 0) ? ((1u << AGE_SHIFT) | 1u) : 0;
}

static void load_pattern(const Pattern *p)
{
    grid_clear();
    const char *s = p->cells;
    for (int r = 0; r < p->rows; r++) {
        for (int c = 0; c < p->cols; c++) {
            char ch = *s++;
            int gr = p->origin_r + r;
            int gc = p->origin_c + c;
            if (gr < 0 || gr >= GRID_H || gc < 0 || gc >= GRID_W) continue;
            if (ch == '#') grid_cur[gr][gc] = (1u << AGE_SHIFT) | 1u;
        }
    }
}

// ---------------------------------------------------------------------------
// Status bar paint.
// ---------------------------------------------------------------------------
static void paint_title(const char *name, int paused)
{
    const uint8_t TBANNER = ATTR(COL_BR_YELLOW, COL_BLUE);
    // Repaint the whole title row so the previous (longer) name doesn't
    // leave residue behind.
    for (uint32_t c = 0; c < COLS; c++) vram_put(0, c, ' ', TBANNER);
    console_write(0, 0, "Conway: ", TBANNER);
    console_write(0, 8, name, ATTR(COL_WHITE, COL_BLUE));
    console_write(0, 36,
                  paused ? "[P] " : "    ",
                  paused ? ATTR(COL_BR_RED, COL_BLUE) : TBANNER);
}

static void paint_status(uint32_t gen, uint32_t alive)
{
    const uint8_t LBL = ATTR(COL_BR_CYAN, COL_BLACK);
    const uint8_t VAL = ATTR(COL_BR_GREEN, COL_BLACK);
    for (uint32_t c = 0; c < COLS; c++) vram_put(21, c, ' ', LBL);
    console_write     (21,  0, "Gen:",       LBL);
    console_write_u32 (21,  4, gen,    1,    VAL);
    console_write     (21, 13, "Alive:",     LBL);
    console_write_u32 (21, 19, alive,  1,    ATTR(COL_BR_YELLOW, COL_BLACK));
    console_write     (21, 25, "0p 1s 2r 3n",
                       ATTR(COL_DARK_GRAY, COL_BLACK));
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
    uart_puts("\r\nlife: Conway's Game of Life on a 40x20 toroidal grid\r\n");

    console_clear(' ', ATTR_DEFAULT);

    rng_state = *REG_SYSINFO_CYCLE | 0x1u;

    int         preset_idx = -1;  // -1 = random soup
    const char *cur_name   = "Random";
    load_random();
    render_grid();

    uint32_t gen   = 0;
    uint32_t alive = 0;
    int      paused = 0;
    int      status_dirty = 1;
    int      title_dirty  = 1;

    const uint32_t step_cycles = *REG_SYSINFO_FREQ / 8u;  // ~125 ms
    uint32_t next_step = *REG_SYSINFO_CYCLE + step_cycles;

    // Switches are bare mechanical with only a 2-stage metastability
    // synchroniser in front of them — no debouncing. A single press
    // can produce 1-10 ms of bounce, which the main loop (sub-µs/iter
    // when paused) would otherwise read as dozens of edges. Sample on
    // a ~20 ms gate well past the bounce window, and seed prev_sw from
    // the live state so any switch already held at boot does not fire
    // a phantom edge on the first sample.
    uint32_t prev_sw = *REG_GPIO_IN & 0xFFu;
    const uint32_t sw_sample_period = *REG_SYSINFO_FREQ / 50u;  // ~20 ms
    uint32_t next_sw_sample = *REG_SYSINFO_CYCLE + sw_sample_period;

    for (;;) {
        uint32_t edge = 0;
        if ((int32_t)(*REG_SYSINFO_CYCLE - next_sw_sample) >= 0) {
            uint32_t sw = *REG_GPIO_IN & 0xFFu;
            edge = (~sw) & prev_sw;  // 1→0 transitions = press
            prev_sw = sw;
            next_sw_sample += sw_sample_period;
        }

        int do_step_once = 0;
        if (edge & 0x01u) { paused = !paused; title_dirty = 1; }
        if (edge & 0x02u) { do_step_once = 1; }
        if (edge & 0x04u) {
            rng_state = *REG_SYSINFO_CYCLE | 0x1u;
            load_random();
            preset_idx = -1;
            cur_name   = "Random";
            gen = 0; alive = 0;
            render_grid();
            title_dirty = status_dirty = 1;
        }
        if (edge & 0x08u) {
            // Advance to next preset, wrapping at the end of PRESETS[].
            // preset_idx may be -1 (random soup); pre-increment lifts it
            // to 0 which already points at PRESETS[0].
            preset_idx++;
            if (preset_idx >= NUM_PRESETS) preset_idx = 0;
            const Pattern *p = PRESETS[preset_idx];
            load_pattern(p);
            cur_name = p->name;
            gen = 0; alive = 0;
            render_grid();
            title_dirty = status_dirty = 1;
        }

        // Keep the UART link alive (echo for sanity-checking).
        uint32_t rx = *REG_UART_DATA;
        if (rx & UART_DATA_RX_VALID) uart_putc((char)(rx & 0xffu));

        int will_step = 0;
        if (do_step_once) will_step = 1;
        if (!paused && (int32_t)(*REG_SYSINFO_CYCLE - next_step) >= 0) {
            will_step = 1;
            next_step += step_cycles;
        }
        if (will_step) {
            alive = step();
            gen++;
            render_grid();
            status_dirty = 1;
        }

        if (title_dirty) {
            paint_title(cur_name, paused);
            title_dirty = 0;
        }
        if (status_dirty) {
            paint_status(gen, alive);
            status_dirty = 0;
        }
    }
}
