// Minimal, compiler-proof repro for the board-only "computed byte stores
// as 0x00" bug. Every UART store is hand-written asm with fixed registers
// so no compiler spill can muddy the operand source. Loaded over UART by
// the bootrom, runs from 0x0000. In simulation every letter is correct.
//
// Output:  \r\n  M P Q R S T U  \r\n  <b0..3><d0..3>  \r\n END
//   M,P = pure immediate (li then sb; no memory, no ALU on the value)
//   Q   = rodata lbu (load a const then sb)
//   R   = stack sb -> lbu (byte store to stack, load back, then sb)
//   S   = ALU addi ('P'=0x50, +3 -> 'S'; like putbits '0'+bit)
//   T   = M-ext remu (0x63%10=9, +0x4B -> 'T'=0x54)
//   U   = word sw -> lw (word spill to stack, reload, then sb)
// A 0x00 in any position isolates that operand source. The next 8 chars
// are word-store-then-load-back probes: b0..b3 to BSRAM, d0..d3 to DDR3,
// gap 0..3 nops, '1' = load returned the stored word, '0' = it did not.
#include <stdint.h>

// A real, non-inlined putc with the THRE poll, exactly like the
// uart16550_putc that user_ddr3 uses (jal, char in a0, poll LSR, then sb).
static void __attribute__((noinline)) rputc(char c)
{
    volatile uint8_t *thr = (volatile uint8_t *)0xA0001000u;
    volatile uint8_t *lsr = (volatile uint8_t *)0xA0001005u;
    while (!(*lsr & 0x20u)) { }
    *thr = c;
}
static const char vch = 'V';

extern uint32_t _bss_start, _bss_end;
void __attribute__((noreturn)) main(void);
void __attribute__((naked, noreturn, section(".text.init"))) start(void)
{
    asm volatile(
        "li sp,0x2000\n addi sp,sp,-16\n"
        "la t0,_bss_start\n la t1,_bss_end\n"
        "1: beq t0,t1,2f\n sw zero,0(t0)\n addi t0,t0,4\n j 1b\n2:\n j main\n");
}

// Poll THRE (LSR bit5 @ 0xA0001005) then store the byte in a5 to THR.
// `setup` leaves the byte to send in a5.
#define TX(setup) asm volatile( \
    setup \
    "li a4,0xA0001000\n" \
    "3: lbu a3,5(a4)\n andi a3,a3,0x20\n beqz a3,3b\n" \
    "sb a5,0(a4)\n" ::: "a2","a3","a4","a5","memory")

static const char qch = 'Q';

void __attribute__((noreturn)) main(void)
{
    TX("li a5,'\\r'\n"); TX("li a5,'\\n'\n");
    TX("li a5,'M'\n");                                  // immediate
    TX("li a5,'P'\n");                                  // immediate
    { const char *p = &qch;                            // rodata lbu
      asm volatile("lbu a5,0(%0)\n li a4,0xA0001000\n"
                   "3: lbu a3,5(a4)\n andi a3,a3,0x20\n beqz a3,3b\n sb a5,0(a4)\n"
                   :: "r"(p) : "a3","a4","a5","memory"); }
    asm volatile("li a5,'R'\n addi sp,sp,-16\n sb a5,4(sp)\n lbu a5,4(sp)\n addi sp,sp,16\n"
                 "li a4,0xA0001000\n 3: lbu a3,5(a4)\n andi a3,a3,0x20\n beqz a3,3b\n sb a5,0(a4)\n"
                 ::: "a3","a4","a5","memory");          // stack sb->lbu
    TX("li a5,0x50\n addi a5,a5,3\n");                  // ALU addi -> 'S'
    TX("li a5,0x63\n li a2,10\n remu a5,a5,a2\n addi a5,a5,0x4B\n"); // remu -> 'T'
    asm volatile("li a5,'U'\n addi sp,sp,-16\n sw a5,8(sp)\n lw a5,8(sp)\n addi sp,sp,16\n"
                 "li a4,0xA0001000\n 3: lbu a3,5(a4)\n andi a3,a3,0x20\n beqz a3,3b\n sb a5,0(a4)\n"
                 ::: "a3","a4","a5","memory");          // word sw->lw

    // Second line: the SAME failing pattern as user_ddr3 -- a real
    // function call (jal rputc) with the char in a0, poll, then sb.
    { char c = vch;                 rputc(c); }   // V: loaded char via putc
    { volatile uint32_t s7 = 7; char c = (char)('P' + (int)(s7));   rputc(c); } // W: ALU -> 'W'
    { volatile uint32_t s = 0x58; char c = (char)('0' + (int)(s % 10)); rputc(c); } // X: remu -> '8'
    { char b[4]; b[0] = 'Y'; char c = b[0];        rputc(c); }   // Y: stack sb->lbu via putc
    rputc('\r'); rputc('\n');
    {
        volatile uint32_t scratch;
        for (int g = 0; g < 4; g++) {
            uint32_t want = 0xA5A50000u | (uint32_t)g;
            scratch = want;
            for (int k = 0; k < g; k++) asm volatile("nop");
            char c = (scratch == want) ? '1' : '0';
            asm volatile("mv a5,%0\n li a4,0xA0001000\n 3: lbu a3,5(a4)\n andi a3,a3,0x20\n beqz a3,3b\n sb a5,0(a4)\n"
                         :: "r"(c) : "a3","a4","a5","memory");
        }
        volatile uint32_t *d = (volatile uint32_t *)0x80000100u;
        for (int g = 0; g < 4; g++) {
            uint32_t want = 0x5A5A0000u | (uint32_t)g;
            *d = want;
            for (int k = 0; k < g; k++) asm volatile("nop");
            char c = (*d == want) ? '1' : '0';
            asm volatile("mv a5,%0\n li a4,0xA0001000\n 3: lbu a3,5(a4)\n andi a3,a3,0x20\n beqz a3,3b\n sb a5,0(a4)\n"
                         :: "r"(c) : "a3","a4","a5","memory");
        }
    }
    TX("li a5,'\\r'\n"); TX("li a5,'\\n'\n");
    { const char *e = "END\r\n"; while (*e) { char c = *e++;
        asm volatile("mv a5,%0\n li a4,0xA0001000\n 3: lbu a3,5(a4)\n andi a3,a3,0x20\n beqz a3,3b\n sb a5,0(a4)\n"
                     :: "r"(c) : "a3","a4","a5","memory"); } }

    volatile uint32_t *led = (volatile uint32_t *)0xA0000000u;
    for (uint32_t x = 0;; x++) *led = x >> 18;
}
