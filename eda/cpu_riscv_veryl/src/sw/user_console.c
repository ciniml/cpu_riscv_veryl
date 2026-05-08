// Sample user program — uploaded over UART by the bootrom and entered
// at 0x1000. Drives the 40x22 DVI text console: clears the screen,
// paints a banner, prints the printable ASCII range, and animates a
// running counter at the bottom.
//
// Address map (mirror of CLAUDE.md / src/dmem_decoder.veryl):
//   0xA000_4000 + (row << 6) + col  →  ASCII byte for that cell
//   row in [0..21], col in [0..39]; bytes outside the visible region
//   are silently dropped.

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
#define VRAM_STRIDE 64  // address stride (next power of 2 >= COLS)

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

// Write byte `c` to console cell (row, col). No bounds check —
// out-of-range coordinates land in unused VRAM and are not displayed.
static inline void vram_put(uint32_t row, uint32_t col, char c)
{
    TEXT_VRAM[(row << 6) | col] = (uint8_t)c;
}

static void console_clear(char fill)
{
    // Touch the full stride (64 cells × 22 rows) so latent garbage in
    // the unused stride padding never bleeds into a future visible run.
    for (uint32_t r = 0; r < ROWS; r++) {
        for (uint32_t c = 0; c < VRAM_STRIDE; c++) {
            vram_put(r, c, fill);
        }
    }
}

static void console_write(uint32_t row, uint32_t col, const char *s)
{
    while (*s && col < COLS) {
        vram_put(row, col++, *s++);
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
static void console_write_u32(uint32_t row, uint32_t col, uint32_t v, uint32_t width)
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
        vram_put(row, col++, buf[n]);
    }
}

void __attribute__((noreturn)) main(void);

// Entry stub — must be the very first byte of the image so that the
// bootrom's `((void(*)(void))0x1000)()` call lands here. Sets up a
// stack at the top of the BSRAM (0x2000) and jumps to main.
void __attribute__((naked, noreturn, section(".text.init"))) start(void)
{
    asm volatile (
        "li sp, 0x2000\n"
        "addi sp, sp, -4\n"
        "j main\n"
    );
}

void __attribute__((noreturn)) main(void)
{
    uart_puts("\r\nuser_console: 40x22 DVI text console demo @ 0x1000\r\n");

    // 1) Wipe the whole VRAM (including stride padding) with spaces.
    console_clear(' ');

    // 2) Banner.
    console_write(0,  0, "RISC-V Veryl Core - DVI Text Console");
    console_write(1,  0, "----------------------------------------");
    console_write(3,  0, "Hello from user_console.c (loaded @0x1000)");

    // 3) Printable ASCII chart. 0x20..0x7E = 95 chars; lay them out as
    //    three rows of 32 cells starting at column 4.
    console_write(5, 2, "Printable ASCII (0x20 .. 0x7E):");
    for (uint32_t i = 0; i < 95u; i++) {
        char c = (char)(0x20 + i);
        vram_put(6 + (i / 32u), 2 + (i % 32u), c);
    }

    // 4) A few framing characters.
    console_write(10, 2, "Box: +----+----+----+----+");
    console_write(11, 2, "     |    |    |    |    |");
    console_write(12, 2, "     +----+----+----+----+");

    // 5) Static info line.
    console_write(14, 2, "CPU clock (Hz):");
    console_write_u32(14, 19, *REG_SYSINFO_FREQ, 8);

    // 6) Switch state (live; raw bits — pressed = 0 because the Pmod
    //    pull-ups hold each line high when the switch is open).
    console_write(16, 2, "SW7..SW0: ........");

    // 7) Animation: counter + LED rotation.
    console_write(20, 2, "Tick:");
    console_write(21, 2, "Cycle:");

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

        // Repaint switch state on every change (cheap, and snappier than
        // waiting for the 250 ms tick).
        uint32_t sw = *REG_GPIO_IN & 0xFFu;
        if (sw != prev_sw) {
            // SW7..SW0 displayed left-to-right. '*' = pressed (line low),
            // '.' = released (line high).
            for (int bit = 7; bit >= 0; bit--) {
                char glyph = ((sw >> bit) & 1u) ? '.' : '*';
                vram_put(16, 12 + (7 - bit), glyph);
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
            console_write(20, 9, "          ");
            console_write_u32(20, 9, tick, 1);
            console_write(21, 9, "          ");
            console_write_u32(21, 9, *REG_SYSINFO_CYCLE, 1);

            next_tick += tick_cycles;
        }
    }
}
