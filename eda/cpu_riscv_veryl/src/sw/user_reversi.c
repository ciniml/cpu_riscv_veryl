// Sample user program — uploaded over UART by the bootrom and entered
// at 0x0000. Plays Reversi (Othello) against a random-move CPU on the
// 40x22 colored DVI text console. Player is Black ('#'), CPU is White ('O').
//
// Each console cell is 2 bytes (char + attr); see user_console.c for the
// VRAM layout and attribute encoding (bits[7:4]=bg, bits[3:0]=fg, IRGB).
//
// Switch mapping (Pmod baseboard, active-low):
//   SW1 = cursor left      SW0 = cursor right   (SW0 sits to the right
//                                                of SW1 on the board)
//   SW2 = cursor up        SW3 = cursor down
//   SW4 = play piece at cursor (legal moves only; illegal → "Illegal!")
//   SW6 = hold to highlight legal moves
//   SW7 = reset / new game
//
// Pass handling is automatic: a side with no legal move loses the turn.
// Two consecutive passes end the game; piece counts decide the winner.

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
#define CELL_STRIDE_LOG2 7   // 1 << 7 = 128 bytes per row (2 B/cell × 64 stride)

#define BOARD_TOP_ROW   3
#define BOARD_LEFT_COL  2

#define EMPTY 0
#define BLACK 1
#define WHITE 2

// 16-color IRGB palette indices (subset used here).
#define COL_BLACK        0x0
#define COL_GREEN        0x2
#define COL_BLUE         0x1
#define COL_LIGHT_GRAY   0x7
#define COL_BR_RED       0xC
#define COL_BR_GREEN     0xA
#define COL_BR_CYAN      0xB
#define COL_BR_YELLOW    0xE
#define COL_WHITE        0xF

#define ATTR(fg, bg)    ((uint8_t)(((bg) << 4) | (fg)))
#define ATTR_DEFAULT    ATTR(COL_WHITE,      COL_BLACK)
#define ATTR_TITLE      ATTR(COL_BR_YELLOW,  COL_BLUE)
#define ATTR_BOARD      ATTR(COL_LIGHT_GRAY, COL_GREEN)
#define ATTR_PIECE_K    ATTR(COL_BLACK,      COL_GREEN)
#define ATTR_PIECE_W    ATTR(COL_WHITE,      COL_GREEN)
#define ATTR_CURSOR     ATTR(COL_BR_YELLOW,  COL_GREEN)
#define ATTR_HINT       ATTR(COL_BR_YELLOW,  COL_GREEN)
#define ATTR_LABEL      ATTR(COL_BR_GREEN,   COL_BLACK)
#define ATTR_ERROR      ATTR(COL_BR_RED,     COL_BLACK)
#define ATTR_INFO       ATTR(COL_BR_CYAN,    COL_BLACK)

// 8 surrounding directions (dr, dc).
static const int8_t DIRS[8][2] = {
    {-1,-1}, {-1, 0}, {-1, 1},
    { 0,-1},          { 0, 1},
    { 1,-1}, { 1, 0}, { 1, 1},
};

// ---------------------------------------------------------------------
// Console / VRAM helpers
// ---------------------------------------------------------------------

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

// MUST be force-inlined. With this CPU's pipeline implementation,
// out-of-line vram_put produces a sequence in draw_cell_at where 6
// consecutive `lw` (saved-reg restore) follow `jal vram_put` and
// precede `ret`; that pattern hangs the core (some kind of load /
// branch hazard not handled correctly). Inlining sidesteps it.
static inline __attribute__((always_inline)) void vram_put(uint32_t row, uint32_t col, char c, uint8_t attr)
{
    uint32_t off = (row << CELL_STRIDE_LOG2) | (col << 1);
    TEXT_VRAM[off + 0] = (uint8_t)c;
    TEXT_VRAM[off + 1] = attr;
}

static void console_clear(char fill, uint8_t attr)
{
    // Touch the full stride (64 cells × ROWS) so latent garbage in the
    // unused stride padding never bleeds into a future visible run.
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

// v mod n via shift-subtract long division (RV32I has no HW divide and
// libgcc isn't linked). Used to map a 32-bit RNG output into [0, n).
static uint32_t mod_n(uint32_t v, uint32_t n)
{
    uint32_t rem = 0;
    for (int i = 31; i >= 0; i--) {
        rem = (rem << 1) | ((v >> i) & 1u);
        if (rem >= n) rem -= n;
    }
    return rem;
}

// Print a 2-digit decimal in [0,99]. Linear divmod-by-10 (max 9 subs).
static void put_2dig(uint32_t row, uint32_t col, uint32_t v, uint8_t attr)
{
    uint32_t tens = 0;
    while (v >= 10u) { v -= 10u; tens++; }
    vram_put(row, col,     (char)('0' + tens), attr);
    vram_put(row, col + 1, (char)('0' + v),    attr);
}

// ---------------------------------------------------------------------
// Board / game logic
// ---------------------------------------------------------------------

static uint8_t board[8][8];

static inline uint8_t opp_color(uint8_t c)
{
    return (c == BLACK) ? WHITE : BLACK;
}

// Walk one direction from (r, c). If we cross a non-empty run of
// opponent stones terminated by our own colour, return the run length;
// otherwise return 0.
static int count_flips_dir(int r, int c, int dr, int dc, uint8_t color)
{
    uint8_t opp = opp_color(color);
    int count = 0;
    int rr = r + dr;
    int cc = c + dc;
    while (rr >= 0 && rr < 8 && cc >= 0 && cc < 8 && board[rr][cc] == opp) {
        count++;
        rr += dr;
        cc += dc;
    }
    if (count == 0) return 0;
    if (rr < 0 || rr >= 8 || cc < 0 || cc >= 8) return 0;
    if (board[rr][cc] != color) return 0;
    return count;
}

static int count_flips(int r, int c, uint8_t color)
{
    int total = 0;
    for (int i = 0; i < 8; i++) {
        total += count_flips_dir(r, c, DIRS[i][0], DIRS[i][1], color);
    }
    return total;
}

static int is_legal(int r, int c, uint8_t color)
{
    if (board[r][c] != EMPTY) return 0;
    return count_flips(r, c, color) > 0;
}

static void apply_move(int r, int c, uint8_t color)
{
    board[r][c] = color;
    for (int i = 0; i < 8; i++) {
        int dr = DIRS[i][0];
        int dc = DIRS[i][1];
        int n = count_flips_dir(r, c, dr, dc, color);
        int rr = r + dr;
        int cc = c + dc;
        for (int k = 0; k < n; k++) {
            board[rr][cc] = color;
            rr += dr;
            cc += dc;
        }
    }
}

static int has_any_legal(uint8_t color)
{
    for (int r = 0; r < 8; r++) {
        for (int c = 0; c < 8; c++) {
            if (board[r][c] == EMPTY && count_flips(r, c, color) > 0) {
                return 1;
            }
        }
    }
    return 0;
}

static int collect_legal(uint8_t color, uint8_t moves[64])
{
    int n = 0;
    for (int r = 0; r < 8; r++) {
        for (int c = 0; c < 8; c++) {
            if (board[r][c] == EMPTY && count_flips(r, c, color) > 0) {
                moves[n++] = (uint8_t)((r << 3) | c);
            }
        }
    }
    return n;
}

static void board_reset(void)
{
    for (uint32_t r = 0; r < 8u; r++) {
        for (uint32_t c = 0; c < 8u; c++) {
            board[r][c] = EMPTY;
        }
    }
    board[3][3] = WHITE;
    board[3][4] = BLACK;
    board[4][3] = BLACK;
    board[4][4] = WHITE;
}

static void count_pieces(uint32_t *black, uint32_t *white, uint32_t *empty)
{
    uint32_t b = 0, w = 0, e = 0;
    for (uint32_t r = 0; r < 8u; r++) {
        for (uint32_t c = 0; c < 8u; c++) {
            if      (board[r][c] == BLACK) b++;
            else if (board[r][c] == WHITE) w++;
            else                            e++;
        }
    }
    *black = b; *white = w; *empty = e;
}

// ---------------------------------------------------------------------
// RNG (xorshift32)
// ---------------------------------------------------------------------

static uint32_t rng_state = 0x12345678u;

// Caller is responsible for keeping rng_state non-zero (xorshift on
// zero stays zero). main() seeds it with a |1 mask, and rng_stir XORs
// in the cycle counter (very rarely zero in practice).
static uint32_t xorshift32(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static void rng_stir(void)
{
    rng_state ^= *REG_SYSINFO_CYCLE | 1u;
}

// ---------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------

static char piece_glyph(uint8_t p)
{
    switch (p) {
        case BLACK: return '#';
        case WHITE: return 'O';
        default:    return ' ';
    }
}

static uint8_t piece_attr(uint8_t p)
{
    switch (p) {
        case BLACK: return ATTR_PIECE_K;
        case WHITE: return ATTR_PIECE_W;
        default:    return ATTR_BOARD;
    }
}

// Paint a single cell (3 chars wide × 1 row tall). Cursor mode wraps
// the body in '[' ']' and applies ATTR_CURSOR to the whole cell.
static void draw_cell_at(uint32_t r, uint32_t c, char body, uint8_t attr, int cursor)
{
    uint32_t row = BOARD_TOP_ROW + 1 + 2u * r;
    uint32_t col = BOARD_LEFT_COL + 1 + 4u * c;
    if (cursor) {
        vram_put(row, col + 0, '[',  ATTR_CURSOR);
        vram_put(row, col + 1, body, ATTR_CURSOR);
        vram_put(row, col + 2, ']',  ATTR_CURSOR);
    } else {
        vram_put(row, col + 0, ' ',  ATTR_BOARD);
        vram_put(row, col + 1, body, attr);
        vram_put(row, col + 2, ' ',  ATTR_BOARD);
    }
}

static void draw_grid(void)
{
    // Column header (a..h) above the board — outside the green felt area.
    console_write(BOARD_TOP_ROW - 1, 0, "    a   b   c   d   e   f   g   h", ATTR_LABEL);

    // 9 horizontal separator rows interleaved with 8 cell rows. The
    // entire grid (inner cells + separators + '|' bars) gets the green
    // ATTR_BOARD background so the whole 8×8 area looks like felt.
    for (uint32_t i = 0; i <= 8u; i++) {
        uint32_t row = BOARD_TOP_ROW + 2u * i;
        for (uint32_t c = 0; c <= 8u; c++) {
            vram_put(row, BOARD_LEFT_COL + 4u * c, '+', ATTR_BOARD);
        }
        for (uint32_t c = 0; c < 8u; c++) {
            vram_put(row, BOARD_LEFT_COL + 1 + 4u * c, '-', ATTR_BOARD);
            vram_put(row, BOARD_LEFT_COL + 2 + 4u * c, '-', ATTR_BOARD);
            vram_put(row, BOARD_LEFT_COL + 3 + 4u * c, '-', ATTR_BOARD);
        }
    }

    // Row labels '1'..'8' on the leftmost column (outside the felt).
    for (uint32_t r = 0; r < 8u; r++) {
        uint32_t row = BOARD_TOP_ROW + 1 + 2u * r;
        vram_put(row, 0, (char)('1' + r), ATTR_LABEL);
        vram_put(row, 1, ' ', ATTR_DEFAULT);
        for (uint32_t c = 0; c <= 8u; c++) {
            vram_put(row, BOARD_LEFT_COL + 4u * c, '|', ATTR_BOARD);
        }
    }
}

// hint_color: BLACK/WHITE to overlay legal-move dots, EMPTY to disable.
static void redraw_board(uint32_t cur_r, uint32_t cur_c, uint8_t hint_color)
{
    for (uint32_t r = 0; r < 8u; r++) {
        for (uint32_t c = 0; c < 8u; c++) {
            uint8_t p = board[r][c];
            char body = piece_glyph(p);
            uint8_t attr = piece_attr(p);
            if (hint_color != EMPTY && p == EMPTY &&
                count_flips((int)r, (int)c, hint_color) > 0) {
                body = '.';
                attr = ATTR_HINT;
            }
            int is_cursor = (r == cur_r && c == cur_c);
            draw_cell_at(r, c, body, attr, is_cursor);
        }
    }
}

// ---------------------------------------------------------------------
// Game state
// ---------------------------------------------------------------------

typedef enum {
    PHASE_PLAYER,
    PHASE_CPU_WAIT,
    PHASE_GAME_OVER,
} phase_t;

static phase_t  phase;
static uint32_t consecutive_passes;
static uint32_t cpu_deadline;
static uint32_t cpu_delay_cycles;       // ~0.5 s in cycles
static const char *status_msg;          // transient single-line message

static void status_clear_line(uint32_t row)
{
    for (uint32_t c = 0; c < COLS; c++) {
        vram_put(row, c, ' ', ATTR_DEFAULT);
    }
}

static void redraw_status(uint32_t cur_r, uint32_t cur_c)
{
    uint32_t b, w, e;
    count_pieces(&b, &w, &e);

    status_clear_line(20);
    status_clear_line(21);

    if (phase == PHASE_GAME_OVER) {
        char who; uint8_t wattr;
        if      (b > w) { who = '#'; wattr = ATTR_PIECE_K; }
        else if (w > b) { who = 'O'; wattr = ATTR_PIECE_W; }
        else            { who = '='; wattr = ATTR_INFO;   }
        // Template with single-char winner slot at col 10.
        console_write(20, 0,  "Win:_   B:__  W:__", ATTR_DEFAULT);
        vram_put     (20, 4,  who, wattr);
        put_2dig     (20, 10, b,   ATTR_INFO);
        put_2dig     (20, 16, w,   ATTR_INFO);
        console_write(21, 0,  "SW7=new game", ATTR_INFO);
        (void)cur_r; (void)cur_c;
        return;
    }

    // Template + selective overlays — fewer call sites than per-field
    // console_writes, smaller compiled code. Cursor coords aren't shown
    // textually because the bracketed cell on the board makes that
    // obvious, and dropping the field saved ~10 bytes of rodata.
    console_write(20, 0, "Turn:_  B:__  W:__  E:__", ATTR_DEFAULT);
    vram_put(20, 5, (phase == PHASE_PLAYER) ? '#' : 'O',
             (phase == PHASE_PLAYER) ? ATTR_PIECE_K : ATTR_PIECE_W);
    put_2dig(20, 10, b, ATTR_INFO);
    put_2dig(20, 16, w, ATTR_INFO);
    put_2dig(20, 22, e, ATTR_INFO);
    (void)cur_r; (void)cur_c;

    if (status_msg) {
        console_write(21, 0, status_msg, ATTR_ERROR);
    }
}

static void advance_to(uint8_t color)
{
    if (has_any_legal(color)) {
        if (color == BLACK) {
            phase = PHASE_PLAYER;
        } else {
            cpu_deadline = *REG_SYSINFO_CYCLE + cpu_delay_cycles;
            phase = PHASE_CPU_WAIT;
        }
        return;
    }
    consecutive_passes++;
    status_msg = (color == BLACK) ? "# pass" : "O pass";
    if (consecutive_passes >= 2u) {
        phase = PHASE_GAME_OVER;
        return;
    }
    advance_to(opp_color(color));
}

static void game_reset(void)
{
    board_reset();
    consecutive_passes = 0;
    status_msg = 0;
    phase = PHASE_PLAYER;  // overwritten by advance_to if BLACK has no moves
    advance_to(BLACK);
}

// ---------------------------------------------------------------------
// Entry stub
// ---------------------------------------------------------------------

void __attribute__((noreturn)) main(void);

extern uint32_t _bss_start;
extern uint32_t _bss_end;

void __attribute__((naked, noreturn, section(".text.init"))) start(void)
{
    asm volatile (
        "li   sp, 0x2000\n"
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

// ---------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------

void __attribute__((noreturn)) main(void)
{
    // Disable machine-mode interrupts. The bootrom enables MEIP for
    // UART RX, and its mtvec points into 0x1000-0x1FFF which the user
    // image now overlays — a stray UART byte would trap into garbage.
    asm volatile ("csrci mstatus, 0x8");

    cpu_delay_cycles = *REG_SYSINFO_FREQ / 2u;
    rng_state ^= *REG_SYSINFO_CYCLE | 1u;

    console_clear(' ', ATTR_DEFAULT);
    console_write(0, 0, "Reversi", ATTR_TITLE);
    draw_grid();

    uint32_t cur_r = 3, cur_c = 3;
    game_reset();
    redraw_board(cur_r, cur_c, EMPTY);
    redraw_status(cur_r, cur_c);

    uint32_t prev_sw = 0xFFu;
    uint32_t hint_state = 0;

    const uint32_t LED_BITS = 6;
    uint32_t led_out = 1u;
    *REG_GPIO_OUT = led_out;
    const uint32_t led_period = *REG_SYSINFO_FREQ / 4u;
    uint32_t next_led = *REG_SYSINFO_CYCLE + led_period;

    for (;;) {
        uint32_t sw = *REG_GPIO_IN & 0xFFu;
        uint32_t pressed = prev_sw & ~sw;
        prev_sw = sw;

        // SW6 held: hint overlay (only meaningful on the player's turn).
        uint32_t want_hint = ((sw & (1u << 6)) == 0) ? 1u : 0u;
        if (phase != PHASE_PLAYER) want_hint = 0u;
        if (want_hint != hint_state) {
            hint_state = want_hint;
            redraw_board(cur_r, cur_c, hint_state ? BLACK : EMPTY);
        }

        if (pressed) {
            rng_stir();

            if (pressed & (1u << 7)) {
                game_reset();
                cur_r = 3;
                cur_c = 3;
                hint_state = 0;
                redraw_board(cur_r, cur_c, EMPTY);
                redraw_status(cur_r, cur_c);
                goto skip_input;
            }

            if (phase == PHASE_PLAYER) {
                uint32_t new_r = cur_r;
                uint32_t new_c = cur_c;

                // SW1 = left, SW0 = right (SW0 sits to the right of SW1).
                if ((pressed & (1u << 1)) && cur_c > 0u) new_c = cur_c - 1u;
                if ((pressed & (1u << 0)) && cur_c < 7u) new_c = cur_c + 1u;
                if ((pressed & (1u << 2)) && cur_r > 0u) new_r = cur_r - 1u;
                if ((pressed & (1u << 3)) && cur_r < 7u) new_r = cur_r + 1u;

                if (new_r != cur_r || new_c != cur_c) {
                    uint32_t old_r = cur_r, old_c = cur_c;
                    cur_r = new_r;
                    cur_c = new_c;
                    if (hint_state) {
                        redraw_board(cur_r, cur_c, BLACK);
                    } else {
                        uint8_t op = board[old_r][old_c];
                        uint8_t np = board[cur_r][cur_c];
                        draw_cell_at(old_r, old_c, piece_glyph(op), piece_attr(op), 0);
                        draw_cell_at(cur_r, cur_c, piece_glyph(np), piece_attr(np), 1);
                    }
                    status_msg = 0;
                    redraw_status(cur_r, cur_c);
                }

                if (pressed & (1u << 4)) {
                    if (is_legal((int)cur_r, (int)cur_c, BLACK)) {
                        apply_move((int)cur_r, (int)cur_c, BLACK);
                        consecutive_passes = 0;
                        status_msg = 0;
                        hint_state = 0;
                        advance_to(WHITE);
                        redraw_board(cur_r, cur_c, EMPTY);
                        redraw_status(cur_r, cur_c);
                    } else {
                        status_msg = "Illegal!";
                        redraw_status(cur_r, cur_c);
                    }
                }
            }
        }

skip_input:

        if (phase == PHASE_CPU_WAIT) {
            if ((int32_t)(*REG_SYSINFO_CYCLE - cpu_deadline) >= 0) {
                uint8_t moves[64];
                int n = collect_legal(WHITE, moves);
                if (n > 0) {
                    uint32_t pick = mod_n(xorshift32(), (uint32_t)n);
                    int idx = moves[pick];
                    apply_move(idx >> 3, idx & 7, WHITE);
                    consecutive_passes = 0;
                    status_msg = 0;
                    advance_to(BLACK);
                } else {
                    consecutive_passes++;
                    status_msg = "O pass";
                    if (consecutive_passes >= 2u) {
                        phase = PHASE_GAME_OVER;
                    } else {
                        advance_to(BLACK);
                    }
                }
                redraw_board(cur_r, cur_c, EMPTY);
                redraw_status(cur_r, cur_c);
            }
        }

        if ((int32_t)(*REG_SYSINFO_CYCLE - next_led) >= 0) {
            led_out = (led_out << 1) | (led_out >> (LED_BITS - 1));
            led_out &= (1u << LED_BITS) - 1u;
            *REG_GPIO_OUT = led_out;
            next_led += led_period;
        }
    }
}
