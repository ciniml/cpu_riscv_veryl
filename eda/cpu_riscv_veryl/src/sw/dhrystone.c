// Dhrystone 2.1 benchmark for the riscv-veryl CPU core.
// Loaded over UART by the bootrom; entered at 0x0000.
//
// Adaptations vs. the canonical C/2.1 distribution (dhry_1.c + dhry_2.c
// + dhry.h consolidated into one file here):
//
//   - No malloc — Ptr_Glob / Next_Ptr_Glob point at static Rec_Type
//     storage in BSS.
//   - Arr_2_Glob shrunk from [50][50] (40 KiB) to [30][10] (1.2 KiB) to
//     fit the 4 KiB BSS+stack budget. The benchmark only ever touches
//     [8][7..9] and [28][8], so the dimensions still cover real accesses.
//   - strcpy / strcmp re-implemented locally (we link with -nostdlib).
//   - We also provide __mulsi3 / __udivsi3 / __umodsi3 / __divsi3 /
//     __modsi3 because libgcc is not linked either: every `*`, `/`, `%`
//     on a runtime value would otherwise be an unresolved symbol on
//     RV32I (no M extension).
//   - Time measurement uses the SysInfo CYCLE counter (32-bit, wraps at
//     ~159 s @ 27 MHz) instead of times()/time().
//   - Reporting: condensed PASS/FAIL plus throughput numbers, printed
//     to both UART and the 40x22 DVI text console.
//
// References to "should be" are inlined into a single integrity check.

#include <stdint.h>

// ---------------------------------------------------------------------------
// Memory-mapped IO (mirror of CLAUDE.md / src/dmem_decoder.veryl).
// ---------------------------------------------------------------------------
static volatile uint32_t * const REG_GPIO_OUT      = (volatile uint32_t *)0xA0000000;
static volatile uint32_t * const REG_UART_DATA     = (volatile uint32_t *)0xA0001000;
static volatile uint32_t * const REG_UART_STATUS   = (volatile uint32_t *)0xA0001004;
static volatile uint32_t * const REG_SYSINFO_CYCLE = (volatile uint32_t *)0xA0002000;
static volatile uint32_t * const REG_SYSINFO_FREQ  = (volatile uint32_t *)0xA0002004;
static volatile uint8_t  * const TEXT_VRAM         = (volatile uint8_t  *)0xA0004000;

#define UART_STATUS_TX_READY  (1u << 0)

#define COLS 40
#define ROWS 22
#define CELL_STRIDE_LOG2 7   // 1 << 7 = 128 bytes per row (2 bytes/cell)

// 16-color IRGB palette (CGA / VGA-style); attr byte = {bg[7:4], fg[3:0]}.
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
// libgcc-style soft routines. RV32I has no M-extension and we link without
// libgcc, so any `*` / `/` / `%` on runtime operands needs these.
// ---------------------------------------------------------------------------
unsigned int __mulsi3(unsigned int a, unsigned int b)
{
    unsigned int r = 0;
    while (b) {
        if (b & 1u) r += a;
        a <<= 1;
        b >>= 1;
    }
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

int __divsi3(int a, int b)
{
    int neg = 0;
    unsigned int ua = (unsigned int)a;
    unsigned int ub = (unsigned int)b;
    if (a < 0) { ua = (unsigned int)-a; neg ^= 1; }
    if (b < 0) { ub = (unsigned int)-b; neg ^= 1; }
    unsigned int q = __udivsi3(ua, ub);
    return neg ? -(int)q : (int)q;
}

int __modsi3(int a, int b)
{
    int neg = (a < 0);
    unsigned int ua = (a < 0) ? (unsigned int)-a : (unsigned int)a;
    unsigned int ub = (b < 0) ? (unsigned int)-b : (unsigned int)b;
    unsigned int r = __umodsi3(ua, ub);
    return neg ? -(int)r : (int)r;
}

// GCC turns aggregate assignments (`*P = *Q` for structs) into calls to
// memcpy at -Os, even when both sides have identical static layouts.
// Provide a byte-wise implementation under the exact symbol name so the
// linker is satisfied without pulling in libc.
void *memcpy(void *dst, const void *src, unsigned int n)
{
    unsigned char       *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

// ---------------------------------------------------------------------------
// UART / VRAM helpers.
// ---------------------------------------------------------------------------
static void uart_putc(char c)
{
    while ((*REG_UART_STATUS & UART_STATUS_TX_READY) == 0) { }
    *REG_UART_DATA = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s) uart_putc(*s++);
}

static inline void vram_put(uint32_t row, uint32_t col, char c, uint8_t attr)
{
    uint32_t off = (row << CELL_STRIDE_LOG2) | (col << 1);
    TEXT_VRAM[off + 0] = (uint8_t)c;
    TEXT_VRAM[off + 1] = attr;
}

// Touch the full stride (64 cells × 22 rows) so latent garbage in the
// padding never bleeds into the visible region, and every attr byte
// gets a sane default before any glyph appears.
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

// Specialised divmod-by-10 — avoids two __udivsi3 calls per digit.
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

static int format_u32(char *buf, uint32_t v)
{
    char tmp[11];
    int n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v) {
        uint32_t r;
        v = div10(v, &r);
        tmp[n++] = (char)('0' + r);
    }
    int out = 0;
    while (n--) buf[out++] = tmp[n];
    buf[out] = 0;
    return out;
}

static void uart_put_u32(uint32_t v)
{
    char buf[12];
    format_u32(buf, v);
    uart_puts(buf);
}

// Render an x1000 fixed-point value as "W.FFF".
static void format_dec3(char *buf, uint32_t v_x1000)
{
    uint32_t whole = __udivsi3(v_x1000, 1000u);
    uint32_t frac  = v_x1000 - __mulsi3(whole, 1000u);
    int n = format_u32(buf, whole);
    buf[n++] = '.';
    buf[n++] = (char)('0' +  __udivsi3(frac, 100u));
    buf[n++] = (char)('0' + __udivsi3(__umodsi3(frac, 100u), 10u));
    buf[n++] = (char)('0' + __umodsi3(frac, 10u));
    buf[n]   = 0;
}

static void uart_put_dec3(uint32_t v_x1000)
{
    char buf[16];
    format_dec3(buf, v_x1000);
    uart_puts(buf);
}

// Local strcpy / strcmp (libc not linked).
static char *my_strcpy(char *dst, const char *src)
{
    char *r = dst;
    while ((*dst++ = *src++)) { }
    return r;
}

static int my_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

#define strcpy my_strcpy
#define strcmp my_strcmp

// ---------------------------------------------------------------------------
// Dhrystone 2.1 — type definitions (from dhry.h).
// ---------------------------------------------------------------------------
typedef enum { Ident_1, Ident_2, Ident_3, Ident_4, Ident_5 } Enumeration;
typedef int     One_Thirty;
typedef int     One_Fifty;
typedef char    Capital_Letter;
typedef int     Boolean;
typedef char    Str_30 [31];

#define ARR1_LEN  50
#define ARR2_DIM0 30
#define ARR2_DIM1 10
typedef int     Arr_1_Dim [ARR1_LEN];
typedef int     Arr_2_Dim [ARR2_DIM0][ARR2_DIM1];

typedef struct record {
    struct record *Ptr_Comp;
    Enumeration    Discr;
    union {
        struct { Enumeration Enum_Comp; int Int_Comp; char Str_Comp[31]; } var_1;
        struct { Enumeration E_Comp_2;  char Str_2_Comp[31]; } var_2;
        struct { char Ch_1_Comp; char Ch_2_Comp; } var_3;
    } variant;
} Rec_Type, *Rec_Pointer;

#define Null  0
#define true  1
#define false 0

// ---------------------------------------------------------------------------
// Globals.
// ---------------------------------------------------------------------------
static Rec_Type     Rec_Storage_1, Rec_Storage_2;
static Rec_Pointer  Ptr_Glob, Next_Ptr_Glob;
static int          Int_Glob;
static Boolean      Bool_Glob;
static char         Ch_1_Glob, Ch_2_Glob;
static int          Arr_1_Glob[ARR1_LEN];
static int          Arr_2_Glob[ARR2_DIM0][ARR2_DIM1];

// ---------------------------------------------------------------------------
// Forward decls + procedure / function bodies.
// ---------------------------------------------------------------------------
static Enumeration Func_1(Capital_Letter, Capital_Letter);
static Boolean     Func_2(Str_30, Str_30);
static Boolean     Func_3(Enumeration);
static void        Proc_1(Rec_Pointer);
static void        Proc_2(One_Fifty *);
static void        Proc_3(Rec_Pointer *);
static void        Proc_4(void);
static void        Proc_5(void);
static void        Proc_6(Enumeration, Enumeration *);
static void        Proc_7(One_Fifty, One_Fifty, One_Fifty *);
static void        Proc_8(Arr_1_Dim, Arr_2_Dim, int, int);

static void Proc_5(void)
{
    Ch_1_Glob = 'A';
    Bool_Glob = false;
}

static void Proc_4(void)
{
    Boolean Bool_Loc = (Ch_1_Glob == 'A');
    Bool_Glob = Bool_Loc | Bool_Glob;
    Ch_2_Glob = 'B';
}

static void Proc_7(One_Fifty Int_1_Par_Val, One_Fifty Int_2_Par_Val,
                   One_Fifty *Int_Par_Ref)
{
    One_Fifty Int_Loc = Int_1_Par_Val + 2;
    *Int_Par_Ref = Int_2_Par_Val + Int_Loc;
}

static void Proc_8(Arr_1_Dim Arr_1_Par_Ref, Arr_2_Dim Arr_2_Par_Ref,
                   int Int_1_Par_Val, int Int_2_Par_Val)
{
    One_Fifty Int_Index;
    One_Fifty Int_Loc = Int_1_Par_Val + 5;
    Arr_1_Par_Ref[Int_Loc]      = Int_2_Par_Val;
    Arr_1_Par_Ref[Int_Loc + 1]  = Arr_1_Par_Ref[Int_Loc];
    Arr_1_Par_Ref[Int_Loc + 30] = Int_Loc;
    for (Int_Index = Int_Loc; Int_Index <= Int_Loc + 1; ++Int_Index)
        Arr_2_Par_Ref[Int_Loc][Int_Index] = Int_Loc;
    Arr_2_Par_Ref[Int_Loc][Int_Loc - 1] += 1;
    Arr_2_Par_Ref[Int_Loc + 20][Int_Loc] = Arr_1_Par_Ref[Int_Loc];
    Int_Glob = 5;
}

static Enumeration Func_1(Capital_Letter Ch_1_Par_Val,
                          Capital_Letter Ch_2_Par_Val)
{
    Capital_Letter Ch_1_Loc = Ch_1_Par_Val;
    Capital_Letter Ch_2_Loc = Ch_1_Loc;
    if (Ch_2_Loc != Ch_2_Par_Val)
        return Ident_1;
    Ch_1_Glob = Ch_1_Loc;
    return Ident_2;
}

static Boolean Func_2(Str_30 Str_1_Par_Ref, Str_30 Str_2_Par_Ref)
{
    One_Thirty     Int_Loc = 2;
    Capital_Letter Ch_Loc  = 0;
    while (Int_Loc <= 2) {
        if (Func_1(Str_1_Par_Ref[Int_Loc],
                   Str_2_Par_Ref[Int_Loc + 1]) == Ident_1) {
            Ch_Loc  = 'A';
            Int_Loc += 1;
        }
    }
    if (Ch_Loc >= 'W' && Ch_Loc < 'Z')
        Int_Loc = 7;
    if (Ch_Loc == 'R')
        return true;
    if (strcmp(Str_1_Par_Ref, Str_2_Par_Ref) > 0) {
        Int_Loc += 7;
        Int_Glob = Int_Loc;
        return true;
    }
    return false;
}

static Boolean Func_3(Enumeration Enum_Par_Val)
{
    Enumeration Enum_Loc = Enum_Par_Val;
    return (Enum_Loc == Ident_3) ? true : false;
}

static void Proc_6(Enumeration Enum_Val_Par, Enumeration *Enum_Ref_Par)
{
    *Enum_Ref_Par = Enum_Val_Par;
    if (!Func_3(Enum_Val_Par))
        *Enum_Ref_Par = Ident_4;
    switch (Enum_Val_Par) {
        case Ident_1: *Enum_Ref_Par = Ident_1; break;
        case Ident_2:
            *Enum_Ref_Par = (Int_Glob > 100) ? Ident_1 : Ident_4;
            break;
        case Ident_3: *Enum_Ref_Par = Ident_2; break;
        case Ident_4: break;
        case Ident_5: *Enum_Ref_Par = Ident_3; break;
    }
}

static void Proc_3(Rec_Pointer *Ptr_Ref_Par)
{
    if (Ptr_Glob != Null)
        *Ptr_Ref_Par = Ptr_Glob->Ptr_Comp;
    Proc_7(10, Int_Glob, &Ptr_Glob->variant.var_1.Int_Comp);
}

static void Proc_2(One_Fifty *Int_Par_Ref)
{
    One_Fifty   Int_Loc  = *Int_Par_Ref + 10;
    Enumeration Enum_Loc = Ident_2;  // any non-Ident_1; loop body forces Ident_1
    do {
        if (Ch_1_Glob == 'A') {
            Int_Loc      -= 1;
            *Int_Par_Ref  = Int_Loc - Int_Glob;
            Enum_Loc      = Ident_1;
        }
    } while (Enum_Loc != Ident_1);
}

static void Proc_1(Rec_Pointer Ptr_Val_Par)
{
    Rec_Pointer Next_Record = Ptr_Val_Par->Ptr_Comp;
    *Ptr_Val_Par->Ptr_Comp = *Ptr_Glob;
    Ptr_Val_Par->variant.var_1.Int_Comp = 5;
    Next_Record->variant.var_1.Int_Comp = Ptr_Val_Par->variant.var_1.Int_Comp;
    Next_Record->Ptr_Comp = Ptr_Val_Par->Ptr_Comp;
    Proc_3(&Next_Record->Ptr_Comp);
    if (Next_Record->Discr == Ident_1) {
        Next_Record->variant.var_1.Int_Comp = 6;
        Proc_6(Ptr_Val_Par->variant.var_1.Enum_Comp,
               &Next_Record->variant.var_1.Enum_Comp);
        Next_Record->Ptr_Comp = Ptr_Glob->Ptr_Comp;
        Proc_7(Next_Record->variant.var_1.Int_Comp, 10,
               &Next_Record->variant.var_1.Int_Comp);
    } else {
        *Ptr_Val_Par = *Ptr_Val_Par->Ptr_Comp;
    }
}

// ---------------------------------------------------------------------------
// Entry stub. Identical pattern to user_blink/user_console: set sp,
// zero-fill .bss, jump to main.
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

#define NUMBER_OF_RUNS 20000

void __attribute__((noreturn)) main(void)
{
    One_Fifty   Int_1_Loc = 0, Int_2_Loc = 0, Int_3_Loc = 0;
    char        Ch_Index;
    Enumeration Enum_Loc = Ident_2;
    Str_30      Str_1_Loc, Str_2_Loc;
    int         Run_Index;

    *REG_GPIO_OUT = 0x01;  // status LED — running

    uart_puts("\r\nDhrystone 2.1 (riscv-veryl, RV32I)\r\n");

    // Initialisations (static-storage equivalents of malloc()).
    Next_Ptr_Glob = &Rec_Storage_1;
    Ptr_Glob      = &Rec_Storage_2;
    Ptr_Glob->Ptr_Comp                  = Next_Ptr_Glob;
    Ptr_Glob->Discr                     = Ident_1;
    Ptr_Glob->variant.var_1.Enum_Comp   = Ident_3;
    Ptr_Glob->variant.var_1.Int_Comp    = 40;
    strcpy(Ptr_Glob->variant.var_1.Str_Comp, "DHRYSTONE PROGRAM, SOME STRING");
    strcpy(Str_1_Loc,                          "DHRYSTONE PROGRAM, 1'ST STRING");

    Arr_2_Glob[8][7] = 10;

    // Console banner.
    const uint8_t ATTR_BANNER = ATTR(COL_BR_YELLOW, COL_BLUE);
    const uint8_t ATTR_LABEL  = ATTR(COL_BR_CYAN,   COL_BLACK);
    const uint8_t ATTR_VALUE  = ATTR(COL_BR_GREEN,  COL_BLACK);
    const uint8_t ATTR_NOTE   = ATTR(COL_LIGHT_GRAY, COL_BLACK);

    console_clear(' ', ATTR_DEFAULT);
    console_write(0, 0, "RISC-V Veryl Core - Dhrystone 2.1",       ATTR_BANNER);
    console_write(1, 0, "----------------------------------------", ATTR_BANNER);
    char numbuf[16];
    console_write(2, 0, "CPU clock (Hz):", ATTR_LABEL);
    format_u32(numbuf, *REG_SYSINFO_FREQ);
    console_write(2, 19, numbuf, ATTR_VALUE);
    console_write(3, 0, "Number_Of_Runs:", ATTR_LABEL);
    format_u32(numbuf, NUMBER_OF_RUNS);
    console_write(3, 19, numbuf, ATTR_VALUE);
    console_write(5, 0, "Running benchmark...", ATTR_NOTE);

    uart_puts("Number_Of_Runs: ");
    uart_put_u32(NUMBER_OF_RUNS);
    uart_puts("\r\n");

    // Start timer.
    uint32_t cycle_begin = *REG_SYSINFO_CYCLE;

    for (Run_Index = 1; Run_Index <= NUMBER_OF_RUNS; ++Run_Index) {
        Proc_5();
        Proc_4();
        Int_1_Loc = 2;
        Int_2_Loc = 3;
        strcpy(Str_2_Loc, "DHRYSTONE PROGRAM, 2'ND STRING");
        Enum_Loc  = Ident_2;
        Bool_Glob = !Func_2(Str_1_Loc, Str_2_Loc);
        while (Int_1_Loc < Int_2_Loc) {
            Int_3_Loc = 5 * Int_1_Loc - Int_2_Loc;
            Proc_7(Int_1_Loc, Int_2_Loc, &Int_3_Loc);
            Int_1_Loc += 1;
        }
        Proc_8(Arr_1_Glob, Arr_2_Glob, Int_1_Loc, Int_3_Loc);
        Proc_1(Ptr_Glob);
        for (Ch_Index = 'A'; Ch_Index <= Ch_2_Glob; ++Ch_Index) {
            if (Enum_Loc == Func_1(Ch_Index, 'C')) {
                Proc_6(Ident_1, &Enum_Loc);
                strcpy(Str_2_Loc, "DHRYSTONE PROGRAM, 3'RD STRING");
                Int_2_Loc = Run_Index;
                Int_Glob  = Run_Index;
            }
        }
        Int_2_Loc = Int_2_Loc * Int_1_Loc;
        Int_1_Loc = Int_2_Loc / Int_3_Loc;
        Int_2_Loc = 7 * (Int_2_Loc - Int_3_Loc) - Int_1_Loc;
        Proc_2(&Int_1_Loc);
    }

    // Stop timer.
    uint32_t cycle_end     = *REG_SYSINFO_CYCLE;
    uint32_t total_cycles  = cycle_end - cycle_begin;
    uint32_t freq_hz       = *REG_SYSINFO_FREQ;
    uint32_t cycles_per_run = total_cycles / NUMBER_OF_RUNS;
    uint32_t freq_mhz       = freq_hz / 1000000u;
    if (freq_mhz == 0) freq_mhz = 1;  // guard against weird FREQ values
    uint32_t dps                  = freq_hz / cycles_per_run;
    uint32_t dmips_x1000          = (dps * 1000u) / 1757u;
    uint32_t dmips_per_mhz_x1000  = (dps * 1000u) / (freq_mhz * 1757u);

    // Integrity check — single PASS/FAIL summary.
    int pass = 1;
    if (Int_Glob   != 5)   pass = 0;
    if (Bool_Glob  != 1)   pass = 0;
    if (Ch_1_Glob  != 'A') pass = 0;
    if (Ch_2_Glob  != 'B') pass = 0;
    if (Arr_1_Glob[8] != 7) pass = 0;
    if (Arr_2_Glob[8][7] != 10 + NUMBER_OF_RUNS) pass = 0;
    if (Ptr_Glob->Discr != Ident_1) pass = 0;
    if (Ptr_Glob->variant.var_1.Enum_Comp != Ident_3) pass = 0;
    if (Ptr_Glob->variant.var_1.Int_Comp  != 17) pass = 0;
    if (Next_Ptr_Glob->variant.var_1.Int_Comp  != 18) pass = 0;
    if (Next_Ptr_Glob->variant.var_1.Enum_Comp != Ident_2) pass = 0;
    if (Int_1_Loc != 5)  pass = 0;
    if (Int_2_Loc != 13) pass = 0;
    if (Int_3_Loc != 7)  pass = 0;
    if (Enum_Loc  != Ident_2) pass = 0;
    if (strcmp(Str_1_Loc, "DHRYSTONE PROGRAM, 1'ST STRING") != 0) pass = 0;
    if (strcmp(Str_2_Loc, "DHRYSTONE PROGRAM, 2'ND STRING") != 0) pass = 0;

    // Console results.
    console_write(5, 0, "Benchmark complete.                     ", ATTR_NOTE);
    console_write(7,  0, "Total cycles:",   ATTR_LABEL);
    format_u32(numbuf, total_cycles);
    console_write(7,  19, numbuf,           ATTR_VALUE);
    console_write(8,  0, "Cycles/run:",     ATTR_LABEL);
    format_u32(numbuf, cycles_per_run);
    console_write(8,  19, numbuf,           ATTR_VALUE);
    console_write(10, 0, "Dhrystones/sec:", ATTR_LABEL);
    format_u32(numbuf, dps);
    console_write(10, 19, numbuf,           ATTR(COL_BR_YELLOW, COL_BLACK));
    console_write(11, 0, "DMIPS:",          ATTR_LABEL);
    format_dec3(numbuf, dmips_x1000);
    console_write(11, 19, numbuf,           ATTR(COL_BR_YELLOW, COL_BLACK));
    console_write(12, 0, "DMIPS/MHz:",      ATTR_LABEL);
    format_dec3(numbuf, dmips_per_mhz_x1000);
    console_write(12, 19, numbuf,           ATTR(COL_BR_YELLOW, COL_BLACK));
    console_write(14, 0,
                  pass ? "Result: PASS" : "Result: FAIL",
                  pass ? ATTR(COL_BR_GREEN, COL_BLACK)
                       : ATTR(COL_BR_RED,   COL_BLACK));

    // UART summary.
    uart_puts("Total cycles: "); uart_put_u32(total_cycles);  uart_puts("\r\n");
    uart_puts("Cycles/run:   "); uart_put_u32(cycles_per_run); uart_puts("\r\n");
    uart_puts("Dhrystones/s: "); uart_put_u32(dps);           uart_puts("\r\n");
    uart_puts("DMIPS:        "); uart_put_dec3(dmips_x1000);  uart_puts("\r\n");
    uart_puts("DMIPS/MHz:    "); uart_put_dec3(dmips_per_mhz_x1000); uart_puts("\r\n");
    uart_puts(pass ? "Result: PASS\r\n" : "Result: FAIL\r\n");

    *REG_GPIO_OUT = pass ? 0x3F : 0x01;  // all six LEDs on PASS, single LED on FAIL

    for (;;) { }
}
