// Sample user program — uploaded over UART by the bootrom and entered
// at 0x0000. Drives the 40x22 DVI text console with per-cell color:
// clears the screen, paints a colored banner, prints the printable ASCII
// range, draws a 16-color palette bar, and animates a running counter.
//
// Address map (mirror of CLAUDE.md / src/dmem_decoder.veryl):
//   Each cell is 2 bytes:
//     0xA000_4000 + (row << 7) + (col << 1) + 0  →  ASCII char byte
//     0xA000_4000 + (row << 7) + (col << 1) + 1  →  attr byte ({bg, fg})
//   row in [0..21], col in [0..39]; bytes outside the visible region are
//   silently dropped.
//
// Attribute byte format: bits[7:4]=bg, bits[3:0]=fg. Each nibble is a
// 4-bit IRGB index (bit3=intensity, bit2=R, bit1=G, bit0=B) → 16 colors.

#include <stdint.h>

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
#define CELL_STRIDE_LOG2 7   // 1 << 7 = 128 bytes per row

// 16-color palette indices (CGA / VGA-style IRGB).
#define COL_BLACK        0x0
#define COL_BLUE         0x1
#define COL_GREEN        0x2
#define COL_CYAN         0x3
#define COL_RED          0x4
#define COL_MAGENTA      0x5
#define COL_YELLOW       0x6   // dark yellow / brown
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

// Write a (char, attr) pair to console cell (row, col). Two SBs: the HW
// is wired byte-at-a-time, so we don't need to issue a half-word store.
static inline void vram_put(uint32_t row, uint32_t col, char c, uint8_t attr)
{
    uint32_t off = (row << CELL_STRIDE_LOG2) | (col << 1);
    TEXT_VRAM[off + 0] = (uint8_t)c;
    TEXT_VRAM[off + 1] = attr;
}

// Update only the attr byte of a cell (leaves the char untouched).
static inline void vram_set_attr(uint32_t row, uint32_t col, uint8_t attr)
{
    uint32_t off = (row << CELL_STRIDE_LOG2) | (col << 1);
    TEXT_VRAM[off + 1] = attr;
}

// Touch the full stride (64 cells × 22 rows) so latent garbage in the
// unused stride padding never bleeds into a future visible run, and so
// the attr byte gets a sane default before any glyph appears.
static void console_clear(char fill, uint8_t attr)
{
    for (uint32_t r = 0; r < ROWS; r++) {
        for (uint32_t c = 0; c < 64u; c++) {
            vram_put(r, c, fill, attr);
        }
    }
}

static void console_write(uint32_t row, uint32_t col, const char *s, uint8_t attr)
{
    while (*s && col < COLS) {
        vram_put(row, col++, *s++, attr);
    }
}

// Divide-by-10 without invoking libgcc — RV32I has no hardware divide
// and we link with -nostdlib (which also excludes libgcc soft routines).
// Plain shift-subtract long division: 32 iterations of cmp/sub.
static uint32_t div10(uint32_t v, uint32_t *r)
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
    *r = rem;
    return q;
}

// Render an unsigned decimal at (row, col), zero-padded to `width`.
static void console_write_u32(uint32_t row, uint32_t col, uint32_t v,
                              uint32_t width, uint8_t attr)
{
    char buf[11];  // up to 10 digits + nul
    int n = 0;
    do {
        uint32_t rem;
        v = div10(v, &rem);
        buf[n++] = (char)('0' + rem);
    } while (v && n < (int)sizeof(buf));
    while (n < (int)width && n < (int)sizeof(buf)) {
        buf[n++] = '0';
    }
    while (n-- > 0 && col < COLS) {
        vram_put(row, col++, buf[n], attr);
    }
}

void __attribute__((noreturn)) main(void);

extern uint32_t _bss_start;
extern uint32_t _bss_end;

// Entry stub — must be the very first byte of the image so that the
// bootrom's `((void(*)(void))0x0000)()` call lands here. Sets up the
// stack at the top of the BSRAM (0x2000), zero-fills .bss (the linker
// places it in the upper half — stale bootrom bytes after UART load),
// then jumps to main.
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
    uart_puts("\r\nuser_console: 40x22 colored DVI console demo @ 0x0000\r\n");

    // 1) Wipe the whole VRAM (including stride padding) with default attrs.
    console_clear(' ', ATTR_DEFAULT);

    // 2) Banner — bright yellow on blue.
    console_write(0, 0, "RISC-V Veryl Core - DVI Text Console",
                  ATTR(COL_BR_YELLOW, COL_BLUE));
    console_write(1, 0, "----------------------------------------",
                  ATTR(COL_BR_YELLOW, COL_BLUE));

    console_write(3, 0, "Hello from user_console.c (loaded @0x0000)",
                  ATTR(COL_BR_GREEN, COL_BLACK));

    // 3) Printable ASCII chart. 0x20..0x7E = 95 chars laid out across
    //    three rows of 32 cells starting at column 4. Light gray on black.
    console_write(5, 2, "Printable ASCII (0x20 .. 0x7E):",
                  ATTR(COL_BR_CYAN, COL_BLACK));
    for (uint32_t i = 0; i < 95u; i++) {
        char c = (char)(0x20 + i);
        vram_put(6 + (i / 32u), 2 + (i % 32u), c,
                 ATTR(COL_LIGHT_GRAY, COL_BLACK));
    }

    // 4) 16-color palette bar — one cell per palette index showing the
    //    hex digit on the matching background. Foreground auto-flips so
    //    the digit is always legible (white on dark indices, black on
    //    bright indices).
    console_write(10, 2, "Palette (bg = 0..F):",
                  ATTR(COL_BR_CYAN, COL_BLACK));
    static const char HEX[16] = {
        '0','1','2','3','4','5','6','7','8','9','A','B','C','D','E','F'
    };
    for (uint32_t bg = 0; bg < 16u; bg++) {
        // Use white text on dark backgrounds (0..7) and black text on
        // bright backgrounds (8..15) for legibility.
        uint8_t fg = (bg & 0x8u) ? COL_BLACK : COL_WHITE;
        vram_put(11, 2 + bg, HEX[bg], ATTR(fg, bg));
    }

    // 5) Static info line.
    console_write(13, 2, "CPU clock (Hz):", ATTR_DEFAULT);
    console_write_u32(13, 19, *REG_SYSINFO_FREQ, 8, ATTR(COL_BR_GREEN, COL_BLACK));

    // 6) Switch state (live; raw bits — pressed = 0 because the Pmod
    //    pull-ups hold each line high when the switch is open).
    console_write(15, 2, "SW7..SW0: ........", ATTR_DEFAULT);

    // 7) Animation: counter + LED rotation.
    console_write(20, 2, "Tick:",  ATTR_DEFAULT);
    console_write(21, 2, "Cycle:", ATTR_DEFAULT);

    const uint32_t LED_BITS = 6;
    uint32_t led_out = 1u;
    *REG_GPIO_OUT = led_out;

    const uint32_t tick_cycles = *REG_SYSINFO_FREQ / 4u;  // 250 ms
    uint32_t next_tick = *REG_SYSINFO_CYCLE + tick_cycles;
    uint32_t tick = 0;

    uint32_t prev_sw = 0xFFFFFFFFu;  // force first paint

    for (;;) {
        // UART loopback — keep the link useful while the demo runs.
        uint32_t rx = *REG_UART_DATA;
        if (rx & UART_DATA_RX_VALID) {
            uart_putc((char)(rx & 0xffu));
        }

        // Repaint switch state on every change. SW7..SW0 displayed
        // left-to-right; pressed bits get a bright-red '*' for emphasis.
        uint32_t sw = *REG_GPIO_IN & 0xFFu;
        if (sw != prev_sw) {
            for (int bit = 7; bit >= 0; bit--) {
                int pressed = !((sw >> bit) & 1u);
                vram_put(15, 12 + (7 - bit),
                         pressed ? '*' : '.',
                         pressed ? ATTR(COL_BR_RED,  COL_BLACK)
                                 : ATTR(COL_DARK_GRAY, COL_BLACK));
            }
            prev_sw = sw;
        }

        if ((int32_t)(*REG_SYSINFO_CYCLE - next_tick) >= 0) {
            tick++;
            led_out = (led_out << 1) | (led_out >> (LED_BITS - 1));
            led_out &= (1u << LED_BITS) - 1u;
            *REG_GPIO_OUT = led_out;

            // Repaint counter fields. Pad with spaces so previous wider
            // values don't leave residue.
            console_write(20, 9, "          ", ATTR_DEFAULT);
            console_write_u32(20, 9, tick, 1, ATTR(COL_BR_YELLOW, COL_BLACK));
            console_write(21, 9, "          ", ATTR_DEFAULT);
            console_write_u32(21, 9, *REG_SYSINFO_CYCLE, 1,
                              ATTR(COL_BR_CYAN, COL_BLACK));

            next_tick += tick_cycles;
        }
    }
}
