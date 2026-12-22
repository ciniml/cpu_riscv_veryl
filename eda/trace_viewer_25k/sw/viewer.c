// riscv-veryl CPU trace viewer (Tang Primer 25K, src/top_viewer.veryl).
// Every 0.5 s: take an RvtView snapshot (statistics of the traced CPU since
// the previous one) and redraw the 160 x 45 console:
//   title / link status, 60 s graph of decoded MIPS + current numbers,
//   instruction mix by privilege, trap causes, hotspot bins, the last
//   instructions (disassembled) and the last traps. Marker traps from the traced
//   Linux (eda/trace_viewer_25k/linux/mark.S: which workload runs) are shown as a
//   task band under the graph and the current task in the "now" panel.
// With the pipeline trace (20K built with TRACE_PIPE=1, doc/pipeline_trace.md) a
// CPI breakdown by stall reason goes under the instruction mix, each of the last
// instructions shows the stall cycles in front of it, and the bottom half shows a
// Konata-like pipeline view instead (toggle: H11 button, 'p' on the UART, 'P' on USB).
#include <stdint.h>
#include "hw.h"
#include "disasm.h"

// colours: {bg, fg}, IRGB
#define A_TITLE 0x1F
#define A_NORM  0x07
#define A_DIM   0x08
#define A_HEAD  0x0E
#define A_VAL   0x0F
#define A_GRAPH 0x0A
#define A_BAR   0x0B
#define A_TRAP  0x0C
#define A_PRIVU 0x0A
#define A_PRIVS 0x0B
#define A_PRIVM 0x0D

#define HIST 120

// The snapshot stays readable in RvtView until the next request, so it is
// read in place (no copy: the program RAM is 16 KiB).
#define w(i) RVT_W(i)
static uint32_t hist[HIST];      // decoded instructions per second (x100 = 10 kIPS units)
static int      hn;
static uint32_t t_icnt, t_cyc;   // last TIME seen
static int      t_valid;
static uint32_t dec_since;       // instructions decoded since that TIME
static uint32_t ipc_milli, cpu_mips100, dec_pct10;
static uint32_t seconds_x2;
static uint32_t total_traps;
// Linux task markers (linux/mark.S, linux/demo.sh)
#define TASK_NONE 0xFFu
static uint8_t  htask[HIST];      // task per graph column
static uint32_t mk_n = 0xFFFFFFFFu, mk_task = TASK_NONE, mk_t0;
static const char *const TASK_NAME[] = {"idle", "coremark", "dhrystone", "whetstone", "mbw (memcpy)", "md5sum urandom", "gzip"};
static const int TASK_ATTR[] = {A_DIM, 0x0E, 0x0B, 0x0D, 0x0A, 0x0C, 0x09};
#define NTASK (int)(sizeof TASK_NAME / sizeof TASK_NAME[0])

// pipeline trace: stall reasons (riscv_pkg::PIPE_*), index 8 = retire
static const char *const STALL_NAME[9] = {"fetch", "straddle", "RAW", "branch", "redirect", "load", "store", "divide", "retire"};
static const char *const STALL_SHORT[8] = {"FTCH", "STRD", "RAW", "BRCH", "RDIR", "LOAD", "STOR", "DIV"};
static const int STALL_ATTR[9] = {0x0C, 0x04, 0x0E, 0x0D, 0x05, 0x0B, 0x09, 0x0F, 0x0A};
static uint32_t cpi_milli;          // of the last interval, 0 = no pipeline trace

// ---- console ----
static inline void put(int r, int c, int ch, int at)
{
    if (r < 0 || r >= ROWS || c < 0 || c >= COLS) return;
    *(volatile uint16_t *)(CON_BASE + 2u * (uint32_t)(r * COLS + c)) = (uint16_t)((at << 8) | (ch & 0xFF));
}
static int str(int r, int c, const char *s, int at)
{
    while (*s) put(r, c++, *s++, at);
    return c;
}
static void fill(int r, int c, int n, int ch, int at)
{
    while (n-- > 0) put(r, c++, ch, at);
}
static void clear(void)
{
    for (uint32_t i = 0; i < COLS * ROWS / 2; i++) *(volatile uint32_t *)(CON_BASE + 4u * i) = 0x07200720u;
}

// ---- formatting ----
static char *u2s(char *o, uint32_t v, int width)
{
    char b[12];
    int i = 0;
    do { b[i++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (width-- > i) *o++ = ' ';
    while (i) *o++ = b[--i];
    *o = 0;
    return o;
}
static char *fix(char *o, uint32_t v, int dec, int width)   // v / 10^dec
{
    uint32_t p = dec == 1 ? 10 : dec == 2 ? 100 : 1000;
    o = u2s(o, v / p, width - dec - 1);
    *o++ = '.';
    uint32_t f = v % p;
    for (uint32_t d = p / 10; d; d /= 10) { *o++ = (char)('0' + f / d % 10); }
    *o = 0;
    return o;
}
static char *hex(char *o, uint32_t v, int n)
{
    for (int i = n - 1; i >= 0; i--) { uint32_t d = (v >> (4 * i)) & 15u; *o++ = (char)(d < 10 ? '0' + d : 'a' + d - 10); }
    *o = 0;
    return o;
}
// a * m / d with the 64-bit product (restoring division: libgcc's __udivdi3 takes 1.3 KB);
// the quotient must fit in 32 bits
static uint32_t muldiv(uint32_t a, uint32_t m, uint32_t d)
{
    uint64_t n = (uint64_t)a * m, r = 0;
    uint32_t q = 0;
    for (int i = 63; i >= 0; i--) {
        r = r << 1 | (uint32_t)(n >> i & 1u);
        q <<= 1;
        if (r >= d) { r -= d; q |= 1u; }
    }
    return q;
}
static uint32_t pct10(uint32_t a, uint32_t b) { return b ? muldiv(a, 1000u, b) : 0; }

static const char *const CLS[8] = {"alu", "load", "store", "branch", "jump", "muldiv", "amo", "system"};
static const char PRIV[4] = {'U', 'S', 'H', 'M'};
static int priv_attr(int p) { return p == 0 ? A_PRIVU : p == 1 ? A_PRIVS : A_PRIVM; }

static const char *cause_name(uint32_t c)
{
    if (c & 32) {
        switch (c & 31) {
        case 1: return "S soft irq"; case 3: return "M soft irq"; case 5: return "S timer irq";
        case 7: return "M timer irq"; case 9: return "S ext irq"; case 11: return "M ext irq"; default: return "irq ?";
        }
    }
    switch (c & 31) {
    case 0: return "insn misaligned"; case 1: return "insn access"; case 2: return "illegal insn";
    case 3: return "breakpoint"; case 4: return "load misaligned"; case 5: return "load access";
    case 6: return "store misaligned"; case 7: return "store access"; case 8: return "ecall from U";
    case 9: return "ecall from S"; case 11: return "ecall from M"; case 12: return "insn page fault";
    case 13: return "load page fault"; case 15: return "store page fault"; default: return "exception ?";
    }
}

// horizontal bar of n/8 cells
static void hbar(int r, int c, uint32_t eighths, int maxcells, int at)
{
    int full = (int)(eighths / 8u);
    if (full > maxcells) { full = maxcells; eighths = (uint32_t)maxcells * 8u; }
    fill(r, c, full, 0x8F, at);
    if (full < maxcells && eighths % 8u) put(r, c + full, 0x88 + (int)(eighths % 8u) - 1, at);
}

// ---- UART status line (115200 8N1, 16550) ----
static void uputs(const char *p)
{
    while (*p) {
        while (!(UART_LSR & 0x20u)) { }
        UART_THR = (uint8_t)*p++;
    }
}
static void status_line(void)
{
    char b[128], *o = b;
    uint32_t st = RVT_CTRL;
    o = u2s(o, seconds_x2 / 2u, 1); *o++ = 's'; *o++ = ' ';
    *o++ = st & 4u ? 'A' : '-'; *o++ = st & 2u ? 'S' : '-';
    o = u2s(o, hn ? hist[hn - 1] / 100u : 0, 4); *o++ = '.'; o = u2s(o, hn ? hist[hn - 1] % 100u / 10u : 0, 1);
    *o++ = 'M'; *o++ = ' ';
    o = u2s(o, w(W_INST), 9); *o++ = 'i';
    o = u2s(o, w(W_TRAP), 6); *o++ = 't';
    o = u2s(o, w(W_ERR), 4); *o++ = 'e';
    o = u2s(o, RVT_LINK_ERRS, 7); *o++ = 'l'; *o++ = ' ';
    o = hex(o, w(W_RECENT + 4 * 63), 8);
    if (cpi_milli) { *o++ = ' '; *o++ = 'C'; *o++ = 'P'; *o++ = 'I'; o = fix(o, cpi_milli, 3, 6); }
    *o++ = '\r'; *o++ = '\n'; *o = 0;
    uputs(b);
}

// ---- USB EP1 commands (the rvt_stats.py protocol, replies padded to words) ----
//   'V'                         -> word 'v' | NWORDS << 8, then the last snapshot (NWORDS words)
//   'H' base:u32 shift:u8 mask:u8 -> word 'h' (sets the hotspot window from the next interval)
static void toggle_view(void);
static uint8_t cmd[8];
static int     cmd_n;
static uint32_t usb_tx_drop;

static int usb_put(uint32_t v)
{
    uint32_t t = SYS_CYCLE;
    while (!(USB_ST & 0xFFFFu)) {
        if (!(USB_ST & 0x10000u) || SYS_CYCLE - t > SYS_FREQ / 10u) { usb_tx_drop++; return 0; }
    }
    USB_TX = v;
    return 1;
}

static uint32_t btn_t;
static int btn_prev;
static void usb_poll(void)
{
    // view toggle: the H11 button (GPIO_IN[0], a long press resets) or 'p' on the UART / USB
    int bt = (int)(GPIO_IN & 1u);
    if (bt != btn_prev && SYS_CYCLE - btn_t > SYS_FREQ / 20u) {
        btn_prev = bt;
        btn_t = SYS_CYCLE;
        if (bt) toggle_view();
    }
    if (UART_LSR & 1u) {
        uint8_t ch = UART_RBR;
        if ((ch | 0x20) == 'p') toggle_view();
    }
    for (;;) {
        uint32_t r = USB_RX;
        if (!(r & 0x100u)) return;
        uint8_t b = (uint8_t)r;
        if (cmd_n == 0 && b == 'P') { toggle_view(); continue; }
        if (cmd_n == 0 && b != 'V' && b != 'H') continue;   // resync on a command byte
        cmd[cmd_n++] = b;
        if (cmd[0] == 'V') {
            cmd_n = 0;
            if (!usb_put('v' | (uint32_t)NWORDS << 8)) return;
            for (int i = 0; i < NWORDS; i++) if (!usb_put(RVT_W(i))) return;
        } else if (cmd_n == 7) {                             // 'H' + 6 bytes
            cmd_n = 0;
            RVT_HOT_BASE = cmd[1] | (uint32_t)cmd[2] << 8 | (uint32_t)cmd[3] << 16 | (uint32_t)cmd[4] << 24;
            RVT_HOT_CFG  = (cmd[5] & 31u) | (uint32_t)(cmd[6] & 15u) << 8;
            usb_put('h');
        }
    }
}

// ---- snapshot ----
static void snapshot(void)
{
    RVT_CTRL = 1;
    for (uint32_t t = 0; t < 1000000u && !(RVT_CTRL & 1u); t++) { }
}

static void account(void)
{
    uint32_t ivl = w(W_IVL) ? w(W_IVL) : 1;
    // decoded instructions per second in units of 10 k (MIPS x 100)
    uint32_t r = muldiv(w(W_INST), (RX_HZ / 10000u), ivl);
    uint32_t n = w(W_MARKN);
    if (n != mk_n) {                                    // a new marker (or the first snapshot)
        uint32_t t = n ? (w(W_MARK) >> 12) & 0xFFFu : TASK_NONE;
        if (t != mk_task) { mk_task = t; mk_t0 = seconds_x2; }
        mk_n = n;
    }
    if (hn < HIST) { htask[hn] = (uint8_t)(mk_task > 0xFEu ? TASK_NONE : mk_task); hist[hn++] = r; }
    else {
        for (int i = 1; i < HIST; i++) { hist[i - 1] = hist[i]; htask[i - 1] = htask[i]; }
        hist[HIST - 1] = r; htask[HIST - 1] = (uint8_t)(mk_task > 0xFEu ? TASK_NONE : mk_task);
    }
    dec_since += w(W_INST);
    total_traps += w(W_TRAP);
    if (w(W_TIME)) {
        if (t_valid) {
            uint32_t di = w(W_TICNT) - t_icnt, dc = w(W_TCYC) - t_cyc;
            if (dc) {
                ipc_milli = muldiv(di, 1000u, dc);
                cpu_mips100 = ipc_milli * 27u / 10u;     // CPU clock 27 MHz
                dec_pct10 = pct10(dec_since, di);
                if (dec_pct10 > 1000) dec_pct10 = 1000;
            }
        }
        t_icnt = w(W_TICNT);
        t_cyc = w(W_TCYC);
        t_valid = 1;
        dec_since = 0;
    }
}

// ---- drawing ----
static void draw_title(void)
{
    char b[80], *o;
    uint32_t st = RVT_CTRL;
    fill(0, 0, COLS, ' ', A_TITLE);
    str(0, 1, "riscv-veryl CPU trace viewer", A_TITLE);
    str(0, 34, st & 4u ? "link: aligned" : "link: --     ", st & 4u ? A_TITLE : 0x4F);
    str(0, 50, st & 2u ? "decoder: synced" : "decoder: --    ", st & 2u ? A_TITLE : 0x4F);
    o = u2s(b, RVT_LINK_ERRS, 1);
    int c = str(0, 68, "8b10b errors: ", A_TITLE); str(0, c, b, A_TITLE);
    o = u2s(b, seconds_x2 / 2u, 1);
    c = str(0, 92, "t=", A_TITLE); c = str(0, c, b, A_TITLE); str(0, c, " s", A_TITLE);
    str(0, 130, "Tang Primer 20K -> EasyCDR -> 25K", A_TITLE);
    (void)o;
}

static void draw_graph(void)
{
    char b[32];
    uint32_t mx = 100;                                // at least 1 MIPS full scale
    for (int i = 0; i < hn; i++) if (hist[i] > mx) mx = hist[i];
    mx = (mx + 99u) / 100u * 100u;                    // round up to a whole MIPS
    str(2, 0, "decoded MIPS, last 60 s", A_HEAD);
    const int R0 = 3, NR = 10;
    for (int r = 0; r < NR; r++) fill(R0 + r, 0, HIST, ' ', A_NORM);
    for (int i = 0; i < hn; i++) {
        int col = HIST - hn + i;
        uint32_t lv = muldiv(hist[i], (NR * 8u), mx);   // eighths of a row
        for (int r = 0; r < NR; r++) {
            int row = R0 + NR - 1 - r;
            uint32_t base = (uint32_t)r * 8u;
            if (lv >= base + 8u) put(row, col, 0x87, A_GRAPH);
            else if (lv > base) put(row, col, 0x80 + (int)(lv - base) - 1, A_GRAPH);
        }
    }
    // task band (row 13): which Linux workload ran in each half second
    fill(R0 + NR, 0, HIST, ' ', A_NORM);
    for (int i = 0; i < hn; i++) {
        int col = HIST - hn + i, t = htask[i];
        if (t == TASK_NONE) continue;
        if (t == 0) put(R0 + NR, col, '.', A_DIM);
        else if (t < NTASK) put(R0 + NR, col, TASK_NAME[t][0] - 32, TASK_ATTR[t] << 4);   // capital, coloured block
        else put(R0 + NR, col, '?', A_NORM);
    }
    str(R0 + NR, HIST + 1, "Linux", A_DIM);
    fix(b, mx, 2, 6); str(R0, HIST + 1, b, A_DIM);
    fix(b, mx / 2u, 2, 6); str(R0 + NR / 2, HIST + 1, b, A_DIM);
    str(R0 + NR - 1, HIST + 1, "  0.00", A_DIM);
    // numbers
    int c0 = 132;
    uint32_t cur = hn ? hist[hn - 1] : 0;
    str(2, c0, "now", A_HEAD);
    str(3, c0, "decoded MIPS", A_NORM); fix(b, cur, 2, 8); str(3, c0 + 18, b, A_VAL);
    str(4, c0, "CPU IPC", A_NORM); fix(b, ipc_milli, 3, 8); str(4, c0 + 18, b, A_VAL);
    str(5, c0, "CPU MIPS @27MHz", A_NORM); fix(b, cpu_mips100, 2, 8); str(5, c0 + 18, b, A_VAL);
    str(6, c0, "decoded / retired", A_NORM); fix(b, dec_pct10, 1, 7); str(6, c0 + 18, b, A_VAL); put(6, c0 + 25, '%', A_VAL);
    uint32_t ivl = w(W_IVL) ? w(W_IVL) : 1;
    str(7, c0, "traps / s", A_NORM);
    u2s(b, muldiv(w(W_TRAP), RX_HZ, ivl), 8); str(7, c0 + 18, b, A_VAL);
    str(8, c0, "SYNC / s", A_NORM);
    u2s(b, muldiv(w(W_SYNC), RX_HZ, ivl), 8); str(8, c0 + 18, b, A_VAL);
    str(9, c0, "decode errors", A_NORM); u2s(b, w(W_ERR), 8); str(9, c0 + 18, b, w(W_ERR) ? A_TRAP : A_VAL);
    str(10, c0, "lost records", A_NORM); u2s(b, w(W_LOST), 8); str(10, c0 + 18, b, w(W_LOST) ? A_TRAP : A_VAL);
    str(11, c0, "traps total", A_NORM); u2s(b, total_traps, 8); str(11, c0 + 18, b, A_VAL);
    fill(12, c0, COLS - c0, ' ', A_NORM);
    int c = str(12, c0, "Linux: ", A_HEAD);
    if (mk_task == TASK_NONE) str(12, c, "(no marker)", A_DIM);
    else {
        if (mk_task < (uint32_t)NTASK) c = str(12, c, TASK_NAME[mk_task], TASK_ATTR[mk_task] == A_DIM ? A_NORM : TASK_ATTR[mk_task]);
        else { u2s(b, mk_task, 1); c = str(12, c, "task ", A_NORM); c = str(12, c, b, A_NORM); }
        fix(b, (seconds_x2 - mk_t0) * 5u, 1, 6); c = str(12, c + 1, b, A_VAL); str(12, c, " s", A_VAL);
    }
}

static void draw_mix(void)
{
    char b[16];
    uint32_t tot = 0;
    for (int i = 0; i < 64; i++) tot += w(W_MIX + i);
    str(14, 0, "instruction mix (this interval)", A_HEAD);
    str(15, 0, "priv", A_DIM);
    for (int k = 0; k < 8; k++) { int n = 0; while (CLS[k][n]) n++; str(15, 6 + k * 8 + 7 - n, CLS[k], A_DIM); }
    str(15, 72, "  total  16-bit  share", A_DIM);
    int row = 16;
    for (int p = 0; p < 4; p++) {
        uint32_t s = 0, s16 = 0, cl[8];
        for (int k = 0; k < 8; k++) {
            cl[k] = w(W_MIX + p * 16 + k) + w(W_MIX + p * 16 + 8 + k);
            s += cl[k];
            s16 += w(W_MIX + p * 16 + k);
        }
        if (p == 2) continue;
        fill(row, 0, 110, ' ', A_NORM);
        put(row, 1, PRIV[p], priv_attr(p));
        for (int k = 0; k < 8; k++) { fix(b, pct10(cl[k], tot), 1, 6); str(row, 6 + k * 8, b, A_NORM); put(row, 12 + k * 8, '%', A_DIM); }
        fix(b, pct10(s, tot), 1, 6); str(row, 72, b, A_VAL);
        fix(b, pct10(s16, s), 1, 6); str(row, 80, b, A_NORM);
        hbar(row, 88, pct10(s, tot) * 8u * 20u / 1000u, 20, priv_attr(p));
        row++;
    }
}

// CPI breakdown (rows 19..21 under the instruction mix): stacked bar of the
// interval's CPU cycles, retire + the eight stall reasons
static void draw_pipe(void)
{
    char b[16];
    const int R = 19, W = 100;
    for (int r = R; r < R + 3; r++) fill(r, 0, 112, ' ', A_NORM);
    uint32_t cyc[9], tot = 0;
    for (int i = 0; i < 8; i++) cyc[i] = w(W_STALL + i);
    cyc[8] = w(W_INST) + w(W_TRAP);
    for (int i = 0; i < 9; i++) tot += cyc[i];
    if (!(w(W_FLAGS) & FLAG_PMODE) || tot == cyc[8]) {
        cpi_milli = 0;
        str(R, 0, "pipeline: no STALL packets (build the 20K with make TRACE_PIPE=1)", A_DIM);
        return;
    }
    cpi_milli = cyc[8] ? muldiv(tot, 1000u, cyc[8]) : 0;
    int c = str(R, 0, "pipeline (this interval)  CPI ", A_HEAD);
    fix(b, cpi_milli, 2 + 1, 7); c = str(R, c, b, A_VAL);
    c = str(R, c + 2, "cycles ", A_DIM); u2s(b, tot, 1); str(R, c, b, A_DIM);
    // stacked bar in eighths of a cell: each segment gets its share, rounded down, the
    // rest goes to the largest
    uint32_t e[9], used = 0;
    int big = 0;
    for (int i = 0; i < 9; i++) {
        e[i] = muldiv(cyc[i], (W * 8u), tot);
        used += e[i];
        if (cyc[i] > cyc[big]) big = i;
    }
    e[big] += W * 8u - used;
    int col = 0;
    uint32_t acc = 0;
    static const int ORDER[9] = {8, 0, 1, 2, 3, 4, 5, 6, 7};
    for (int k = 0; k < 9; k++) {
        int i = ORDER[k];
        uint32_t end = acc + e[i];
        while ((uint32_t)(col + 1) * 8u <= end && col < W) put(R + 1, col++, 0x8F, STALL_ATTR[i]);
        acc = end;
    }
    while (col < W) put(R + 1, col++, ' ', A_NORM);
    c = 0;
    for (int k = 0; k < 9; k++) {
        int i = ORDER[k];
        if (!cyc[i]) continue;
        put(R + 2, c, 0x8F, STALL_ATTR[i]);
        c = str(R + 2, c + 1, STALL_NAME[i], A_NORM);
        fix(b, pct10(cyc[i], tot), 1, 5); c = str(R + 2, c, b, A_VAL);
        c = str(R + 2, c, "% ", A_DIM);
        if (c > 104) break;
    }
}

static void draw_traps(void)
{
    char b[16];
    static uint8_t idx[64];                                  // static: the stack sits right above the program
    int n = 0;
    for (int c = 0; c < 64; c++) if (w(W_TRAPS + c)) idx[n++] = (uint8_t)c;
    for (int i = 1; i < n; i++)                              // sort by count (insertion)
        for (int j = i; j > 0 && w(W_TRAPS + idx[j]) > w(W_TRAPS + idx[j - 1]); j--) { uint8_t t = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = t; }
    int c0 = 114;
    str(14, c0, "traps (this interval)", A_HEAD);
    for (int r = 0; r < 6; r++) {
        fill(15 + r, c0, COLS - c0, ' ', A_NORM);
        if (r < n) {
            str(15 + r, c0, cause_name((uint32_t)idx[r]), A_NORM);
            u2s(b, w(W_TRAPS + idx[r]), 8); str(15 + r, c0 + 22, b, A_VAL);
        }
    }
}

static void draw_hot(void)
{
    char b[24];
    int top[21], n = 0;
    uint32_t base = w(W_HBASE), sh = w(W_HCFG) & 31u, mask = (w(W_HCFG) >> 12) & 15u, tot = w(W_INST) ? w(W_INST) : 1;
    for (int i = 0; i < 1024; i++) {
        uint32_t v = w(W_HOT + i);
        if (!v) continue;
        int j;
        if (n < 21) j = n++;
        else if (v > w(W_HOT + top[20])) j = 20;
        else continue;
        top[j] = i;
        for (; j > 0 && w(W_HOT + top[j]) > w(W_HOT + top[j - 1]); j--) { int t = top[j]; top[j] = top[j - 1]; top[j - 1] = t; }
    }
    int c = str(22, 0, "hotspots  window ", A_HEAD);
    hex(b, base, 8); c = str(22, c, b, A_HEAD);
    c = str(22, c, " + 1024 x ", A_HEAD); u2s(b, 1u << sh, 1); c = str(22, c, b, A_HEAD);
    c = str(22, c, " B  priv ", A_HEAD);
    for (int p = 0; p < 4; p++) if (mask >> p & 1u) put(22, c++, PRIV[p], A_HEAD);
    fill(22, c, 74 - c, ' ', A_NORM);
    for (int r = 0; r < 21; r++) {
        int row = 23 + r;
        fill(row, 0, 74, ' ', A_NORM);
        if (r >= n) continue;
        uint32_t v = w(W_HOT + top[r]);
        hex(b, base + ((uint32_t)top[r] << sh), 8); str(row, 1, b, A_VAL);
        fix(b, pct10(v, tot), 1, 6); str(row, 11, b, A_NORM); put(row, 17, '%', A_DIM);
        u2s(b, v, 10); str(row, 19, b, A_DIM);
        hbar(row, 31, pct10(v, tot) * 8u * 42u / 1000u, 42, A_BAR);
    }
}

static void draw_recent(void)
{
    char b[64];
    int c0 = 76, nrow = 21;
    uint32_t rn = w(W_FLAGS) & 127u;
    str(22, c0, "last instructions", A_HEAD);
    fill(22, c0 + 17, COLS - c0 - 17, ' ', A_NORM);
    for (int r = 0; r < nrow; r++) {
        int row = 23 + r, k = 64 - nrow + r;
        fill(row, c0, COLS - c0, ' ', A_NORM);
        if ((uint32_t)(nrow - r) > rn) continue;
        uint32_t pc = w(W_RECENT + 4 * k), word = w(W_RECENT + 4 * k + 1), meta = w(W_RECENT + 4 * k + 2);
        int priv = (int)(meta >> 12 & 3u), trap = (int)(meta >> 14 & 1u);
        put(row, c0, PRIV[priv], priv_attr(priv));
        hex(b, pc, 8); str(row, c0 + 2, b, A_VAL);
        if (trap) {
            int c = str(row, c0 + 11, "TRAP ", A_TRAP);
            c = str(row, c, cause_name(meta & 63u), A_TRAP);
            if (meta >> 6 & 1u) { c = str(row, c, "  tval ", A_TRAP); hex(b, word, 8); str(row, c, b, A_TRAP); }
            continue;
        }
        if (meta >> 7 & 1u) {                               // instruction word present
            if (meta >> 11 & 1u) hex(b, word, 8); else { b[0] = b[1] = b[2] = b[3] = ' '; hex(b + 4, word, 4); }
            str(row, c0 + 11, b, A_DIM);
            disasm(word, pc, b);
            str(row, c0 + 21, b, A_NORM);
        } else {
            str(row, c0 + 11, CLS[meta >> 8 & 7u], A_DIM);
        }
        if (meta >> 15 & 1u) str(row, COLS - 5, "LOST", A_TRAP);
        uint32_t gap = meta >> 24;                          // stall cycles before it (pipeline trace)
        if (gap) {
            b[0] = '+'; u2s(b + 1, gap, 1);
            int c = str(row, COLS - 15, b, A_DIM);
            str(row, c + 1, STALL_SHORT[meta >> 21 & 7u], STALL_ATTR[meta >> 21 & 7u]);
        }
    }
}

// ---- pipeline view (rows 22..43, full width; replaces hotspots + last instructions) ----
// Konata-like: one row per retired record, one column per CPU cycle. The D / X / M entry
// cycles come from each record's stall split (rvt_stats pw: held / divide / RAW / fetch /
// flush cycles before it). In MEM the stall reasons of one gap come in a fixed order
// (RAW, the other bubbles, divide, then the held cycles of the retiring instruction), so
// the counts rebuild what tools/pipe_recon.py gets from the full cycle stream
// (tools/pipe_view_check.py checks this model against it).
#define PV_N  21                 // rows
#define PV_C0 41                 // first timeline column
#define UNK   (-0x40000000)
static int32_t pv_t[PV_N][4];    // D, X, M, retire (UNK = before the window)
static int32_t pv_f[PV_N];       // ID free since (the previous instruction entered EX), UNK if unknown
static uint32_t pv_pw[PV_N];

static void pv_rebuild(int n)
{
    int32_t t = 0, lx = UNK, li = UNK;      // lx: when the last EX token entered MEM, li: ... ID token entered EX
    uint32_t rn = w(W_FLAGS) & 127u;
    for (int k = 64 - (int)rn; k < 64; k++) {
        uint32_t meta = w(W_RECENT + 4 * k + 2), pw = w(W_RECENT + 4 * k + 3);
        if (meta >> 15 & 1u) { lx = li = UNK; t += 64; }   // lost records before it: timing unknown
        int32_t f = li;                                     // the previous instruction left ID here
        int32_t raw = pw >> 15 & 3u, bub = (pw >> 6 & 511u) + (pw >> 3 & 7u), ex = pw >> 17 & 63u, held = pw >> 24;
        if (raw) { lx = t + raw - 1; t += raw; }            // RAW bubbles: in EX's token list, not ID's
        if (bub) { li = bub >= 2 ? t + bub - 2 : lx; lx = t + bub - 1; t += bub; }
        t += ex;                                            // divide bubbles: made at MEM's input
        int32_t x = lx, d = li;
        li = x; lx = t;
        int r = k - (64 - n);
        if (r >= 0) {
            pv_t[r][0] = d < 0 ? UNK : d; pv_t[r][1] = x < 0 ? UNK : x; pv_t[r][2] = t; pv_t[r][3] = t + held;
            pv_f[r] = f < 0 || d < 0 ? UNK : f;
            pv_pw[r] = pw;
        }
        t += held + 1;
    }
}

// what row r shows in cycle c: stage letter or continuation, attr
static int pv_cell(int r, int32_t c, int *at)
{
    static const char L[4] = {'D', 'X', 'M', 'W'};
    static const uint8_t BG[4] = {0x10, 0x20, 0x50, 0x80};
    int32_t *t = pv_t[r];
    uint32_t pw = pv_pw[r], meta = w(W_RECENT + 4 * (64 - PV_N + r) + 2);
    int trap = meta >> 14 & 1u;
    if (c == t[3] + 1) { *at = BG[3] | 0x0F; return trap ? ' ' : 'W'; }
    // not in the pipe yet: ID was free but the fetch had not delivered it (fetch / straddle
    // bubbles, or the refetch after a taken branch / redirect when the gap had flush cycles)
    if (pv_f[r] != UNK && c >= pv_f[r] && c < t[0]) { *at = STALL_ATTR[pw >> 3 & 7u ? 3 : 0]; return 'f'; }
    for (int s = 2; s >= 0; s--) {
        if (t[s] == UNK || c < t[s]) continue;
        int32_t end = s == 2 ? t[3] : t[s + 1] - 1;
        if (c > end) return ' ';
        int bg = trap && s == 2 ? 0x40 : BG[s];
        if (c == t[s]) { *at = bg | 0x0F; return trap && s == 2 ? 'T' : L[s]; }
        // waiting in the stage: the last RAW cycles in D, the divide's cycles in X, all of M
        // (LOAD / STORE); other waits are held behind an older instruction
        int32_t nw = s == 0 ? (int32_t)(pw >> 15 & 3u) : s == 1 ? (int32_t)(pw >> 17 & 63u) : 0x7FFFFFFF;
        int why = end - c >= nw ? -1 : s == 0 ? 2 : s == 1 ? 7 : (pw >> 23 & 1u ? 6 : 5);
        *at = bg | (why < 0 ? 0x08 : STALL_ATTR[why]);
        return why < 0 ? '-' : '=';
    }
    return ' ';
}

static void draw_pview(void)
{
    char b[48];
    uint32_t rn = w(W_FLAGS) & 127u;
    int n = rn < PV_N ? (int)rn : PV_N, r0 = PV_N - n;
    fill(22, 0, COLS, ' ', A_NORM);
    int c = str(22, 0, "pipeline view", A_HEAD);
    c = str(22, c, "  last retires, 1 column = 1 CPU cycle (~ = idle cycles skipped)   ", A_DIM);
    static const char *const LG[4] = {"D", "X", "M", "W"};
    static const uint8_t LA[4] = {0x1F, 0x2F, 0x5F, 0x8F};
    for (int s = 0; s < 4; s++) { c = str(22, c, LG[s], LA[s]); c++; }
    c = str(22, c + 1, "wait:", A_DIM);
    static const uint8_t WW[4] = {2, 7, 5, 6};
    for (int i = 0; i < 4; i++) { put(22, c + 1, '=', STALL_ATTR[WW[i]]); c = str(22, c + 2, STALL_SHORT[WW[i]], A_DIM); }
    c = str(22, c + 2, "fetch:", A_DIM);
    for (int i = 0; i < 4; i += 3) { put(22, c + 1, 'f', STALL_ATTR[i]); c = str(22, c + 2, STALL_SHORT[i], A_DIM); }
    str(22, COLS - 18, "[p / button: view]", A_DIM);
    pv_rebuild(PV_N);
    // cycle range and the columns: a cycle more than 2 away from every stage event
    // (in a run of such) folds into one '~' column; keep the newest PV_W columns
    int32_t lo = 0x7FFFFFFF, hi = 0;
    for (int r = r0; r < PV_N; r++) {
        int32_t s = pv_t[r][0] != UNK ? pv_t[r][0] : pv_t[r][1] != UNK ? pv_t[r][1] : pv_t[r][2];
        if (s < lo) lo = s;
        if (pv_t[r][3] + 1 > hi) hi = pv_t[r][3] + 1;
    }
    for (int r = 0; r < PV_N; r++) {
        int row = 23 + r, k = 64 - PV_N + r;
        fill(row, 0, COLS, ' ', A_NORM);
        if (r < r0) continue;
        uint32_t pc = w(W_RECENT + 4 * k), word = w(W_RECENT + 4 * k + 1), meta = w(W_RECENT + 4 * k + 2);
        int priv = (int)(meta >> 12 & 3u);
        put(row, 0, PRIV[priv], priv_attr(priv));
        hex(b, pc, 8); str(row, 2, b, A_VAL);
        if (meta >> 14 & 1u) str(row, str(row, 11, "TRAP ", A_TRAP), cause_name(meta & 63u), A_TRAP);
        else if (meta >> 7 & 1u) { disasm(word, pc, b); b[29] = 0; str(row, 11, b, A_NORM); }
        else str(row, 11, CLS[meta >> 8 & 7u], A_DIM);
        if (meta >> 15 & 1u) put(row, PV_C0 - 1, '!', A_TRAP);
    }
    // pass 0 counts the columns, pass 1 draws the newest COLS - PV_C0 of them
    int skip = 0;
    int32_t first = 0;
    for (int pass = 0; pass < 2; pass++) {
        int32_t prev = lo;
        int col = 0, fold = 0;
        for (int32_t cy = lo; cy <= hi; cy++) {
            int32_t nx = 0x7FFFFFFF;
            for (int r = r0; r < PV_N; r++)
                for (int s = 0; s < 4; s++) {
                    int32_t e = s == 3 ? pv_t[r][3] + 1 : pv_t[r][s];
                    if (e >= cy && e < nx) nx = e;
                }
            if (nx == cy) prev = cy;
            int folded = cy - prev > 2 && nx - cy > 2;
            if (folded && fold) continue;
            fold = folded;
            if (pass && col >= skip) {
                if (col == skip) first = cy;
                for (int r = r0; r < PV_N; r++) {
                    int at = A_NORM, ch = pv_cell(r, cy, &at);
                    if (ch != ' ') put(23 + r, PV_C0 + col - skip, folded ? '~' : ch, at);
                }
            }
            col++;
        }
        skip = col > COLS - PV_C0 ? col - (COLS - PV_C0) : 0;
    }
    if (skip)
        for (int r = r0; r < PV_N; r++) if (pv_t[r][2] < first) put(23 + r, PV_C0, '<', A_DIM);
}

static void draw_tlog(void)
{
    char b[16];
    uint32_t tn = (w(W_FLAGS) >> 8) & 31u;
    fill(44, 0, COLS, ' ', A_NORM);
    if (!tn) { str(44, 1, "no traps in this interval", A_DIM); return; }
    int c = str(44, 1, "recent traps:", A_HEAD);
    for (uint32_t k = 16 - (tn < 4 ? tn : 4); k < 16; k++) {
        uint32_t pc = w(W_TLOG + 4 * k), meta = w(W_TLOG + 4 * k + 3);
        c += 2;
        put(44, c, PRIV[meta >> 12 & 3u], priv_attr((int)(meta >> 12 & 3u))); c += 2;
        hex(b, pc, 8); c = str(44, c, b, A_VAL); c++;
        c = str(44, c, cause_name(meta & 63u), A_TRAP);
    }
}

// bottom half: hotspots + last instructions, or the pipeline view (the default with a pipeline trace)
static int pv_mode = -1;         // -1: auto
static int pv_on(void) { return pv_mode < 0 ? (w(W_FLAGS) & FLAG_PMODE) != 0 : pv_mode; }
static void draw_bottom(void)
{
    if (pv_on()) draw_pview();
    else { draw_hot(); draw_recent(); }
}
static void toggle_view(void)
{
    pv_mode = !pv_on();
    for (int r = 22; r < 44; r++) fill(r, 0, COLS, ' ', A_NORM);
    draw_bottom();
}

// boot self-test on the UART: op(a, b) for a few operand pairs + one 64-bit division. Wrong values
// here mean a bad FPGA configuration (seen on the 25K after an SRAM reload over a running viewer:
// flipped data bits, then no configuration at all until a full power-off), not a firmware bug.
// Expected: 00175823 000003e8: 00000000 5b3048b8 00000000 00000000 000005f9 0000037b
//           00002436 00000003: 00000000 00006ca2 00000000 00000000 00000c12 00000000
//           80000001 ffffffff: 80000000 7fffffff 00000000 80000001 00000000 80000001
//           00bc614e 05869ded: 000410f5 aae6eb36 000410f5 000410f5 00000000 00bc614e
//           0000007b
static volatile uint32_t st_in[] = {1529891u, 1000u, 9270u, 3u, 0x80000001u, 0xFFFFFFFFu, 12345678u, 0x5869DEDu};
static void selftest(void)
{
    char b[96], *o;
    for (int i = 0; i < 8; i += 2) {
        uint32_t a = st_in[i], c = st_in[i + 1], r[6];
        __asm__ volatile("mulhu %0,%1,%2" : "=r"(r[0]) : "r"(a), "r"(c));
        __asm__ volatile("mul %0,%1,%2" : "=r"(r[1]) : "r"(a), "r"(c));
        __asm__ volatile("mulh %0,%1,%2" : "=r"(r[2]) : "r"(a), "r"(c));
        __asm__ volatile("mulhsu %0,%1,%2" : "=r"(r[3]) : "r"(a), "r"(c));
        __asm__ volatile("divu %0,%1,%2" : "=r"(r[4]) : "r"(a), "r"(c));
        __asm__ volatile("remu %0,%1,%2" : "=r"(r[5]) : "r"(a), "r"(c));
        o = b; o = hex(o, a, 8); *o++ = ' '; o = hex(o, c, 8); *o++ = ':';
        for (int k = 0; k < 6; k++) { *o++ = ' '; o = hex(o, r[k], 8); }
        *o++ = '\r'; *o++ = '\n'; *o = 0;
        uputs(b);
    }
    o = b; o = hex(o, pct10(st_in[0], st_in[6]), 8); *o++ = '\r'; *o++ = '\n'; *o = 0;
    uputs(b);
}

void main(void)
{
    clear();
    uputs("\r\n[viewer] riscv-veryl CPU trace viewer\r\n");
    selftest();
    uint32_t period = SYS_FREQ / 2u, t0 = SYS_CYCLE;
    snapshot();                      // discard the interval since reset
    for (;;) {
        while (SYS_CYCLE - t0 < period) usb_poll();
        t0 += period;
        seconds_x2++;
        snapshot();
        account();
        draw_title();
        draw_graph();
        draw_mix();
        draw_pipe();
        draw_traps();
        draw_bottom();
        draw_tlog();
        GPIO_OUT = seconds_x2;
        if (!(seconds_x2 & 1u)) status_line();
        usb_poll();                  // also when drawing took the whole period (the scaled-down simulation)
    }
}
