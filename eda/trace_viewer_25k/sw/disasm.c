// Compact RV32IMAC (+ Zicsr, C) disassembler for the trace viewer.
// disasm(word, pc, out) writes e.g. "addi    a0,a0,16" (no trailing newline).
#include <stdint.h>
#include "disasm.h"

static const char *const RN[32] = {
    "zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
    "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};

static char *ps(char *o, const char *s) { while (*s) *o++ = *s++; return o; }
static char *pmn(char *o, const char *s)
{
    int n = 0;
    while (*s) { *o++ = *s++; n++; }
    do { *o++ = ' '; n++; } while (n < 8);
    return o;
}
static char *pd(char *o, int32_t v)
{
    char b[12];
    int i = 0;
    uint32_t u = (uint32_t)v;
    if (v < 0) { *o++ = '-'; u = 0u - u; }
    do { b[i++] = (char)('0' + u % 10u); u /= 10u; } while (u);
    while (i) *o++ = b[--i];
    return o;
}
static char *px(char *o, uint32_t v)
{
    int s = 28;
    *o++ = '0'; *o++ = 'x';
    while (s > 0 && !((v >> s) & 15u)) s -= 4;
    for (; s >= 0; s -= 4) { uint32_t d = (v >> s) & 15u; *o++ = (char)(d < 10 ? '0' + d : 'a' + d - 10); }
    return o;
}
static char *pr(char *o, int r) { return ps(o, RN[r & 31]); }
static char *pc_(char *o) { *o++ = ','; return o; }
static char *mem(char *o, int32_t off, int base) { o = pd(o, off); *o++ = '('; o = pr(o, base); *o++ = ')'; return o; }

static int32_t sx(uint32_t v, int bits) { return (int32_t)(v << (32 - bits)) >> (32 - bits); }

static const char *csr_name(uint32_t c)
{
    switch (c) {
    case 0x100: return "sstatus"; case 0x104: return "sie"; case 0x105: return "stvec"; case 0x140: return "sscratch";
    case 0x141: return "sepc"; case 0x142: return "scause"; case 0x143: return "stval"; case 0x144: return "sip";
    case 0x180: return "satp"; case 0x300: return "mstatus"; case 0x304: return "mie"; case 0x305: return "mtvec";
    case 0x340: return "mscratch"; case 0x341: return "mepc"; case 0x342: return "mcause"; case 0x343: return "mtval";
    case 0x344: return "mip"; case 0xC00: return "cycle"; case 0xC01: return "time"; case 0xC81: return "timeh";
    default: return 0;
    }
}

static char *op3(char *o, const char *mn, int rd, int rs1, int rs2)
{
    o = pmn(o, mn); o = pr(o, rd); o = pc_(o); o = pr(o, rs1); o = pc_(o); return pr(o, rs2);
}
static char *opi(char *o, const char *mn, int rd, int rs1, int32_t imm)
{
    o = pmn(o, mn); o = pr(o, rd); o = pc_(o); o = pr(o, rs1); o = pc_(o); return pd(o, imm);
}

static char *dis32(uint32_t w, uint32_t pc, char *o)
{
    int rd = (w >> 7) & 31, rs1 = (w >> 15) & 31, rs2 = (w >> 20) & 31, f3 = (w >> 12) & 7, f7 = w >> 25;
    int32_t ii = (int32_t)w >> 20;
    int32_t si = ((int32_t)w >> 25 << 5) | ((w >> 7) & 31);
    int32_t bi = sx(((w >> 31) << 12) | (((w >> 7) & 1) << 11) | (((w >> 25) & 63) << 5) | (((w >> 8) & 15) << 1), 13);
    int32_t ji = sx(((w >> 31) << 20) | (((w >> 12) & 255) << 12) | (((w >> 20) & 1) << 11) | (((w >> 21) & 1023) << 1), 21);
    switch (w & 0x7F) {
    case 0x37: o = pmn(o, "lui"); o = pr(o, rd); o = pc_(o); return px(o, w >> 12);
    case 0x17: o = pmn(o, "auipc"); o = pr(o, rd); o = pc_(o); return px(o, w >> 12);
    case 0x6F:
        if (rd == 0) { o = pmn(o, "j"); return px(o, pc + (uint32_t)ji); }
        o = pmn(o, "jal"); if (rd != 1) { o = pr(o, rd); o = pc_(o); } return px(o, pc + (uint32_t)ji);
    case 0x67:
        if (rd == 0 && rs1 == 1 && ii == 0) return ps(o, "ret");
        o = pmn(o, rd ? "jalr" : "jr"); if (rd && rd != 1) { o = pr(o, rd); o = pc_(o); }
        return mem(o, ii, rs1);
    case 0x63: {
        static const char *const B[8] = {"beq", "bne", "?", "?", "blt", "bge", "bltu", "bgeu"};
        o = pmn(o, B[f3]); o = pr(o, rs1); o = pc_(o); o = pr(o, rs2); o = pc_(o); return px(o, pc + (uint32_t)bi);
    }
    case 0x03: {
        static const char *const L[8] = {"lb", "lh", "lw", "?", "lbu", "lhu", "?", "?"};
        o = pmn(o, L[f3]); o = pr(o, rd); o = pc_(o); return mem(o, ii, rs1);
    }
    case 0x23: {
        static const char *const S[8] = {"sb", "sh", "sw", "?", "?", "?", "?", "?"};
        o = pmn(o, S[f3]); o = pr(o, rs2); o = pc_(o); return mem(o, si, rs1);
    }
    case 0x13: {
        static const char *const I[8] = {"addi", "slli", "slti", "sltiu", "xori", "srli", "ori", "andi"};
        if (w == 0x13) return ps(o, "nop");
        if (f3 == 0 && rs1 == 0) { o = pmn(o, "li"); o = pr(o, rd); o = pc_(o); return pd(o, ii); }
        if (f3 == 0 && ii == 0) { o = pmn(o, "mv"); o = pr(o, rd); o = pc_(o); return pr(o, rs1); }
        if (f3 == 1 || f3 == 5) return opi(o, f3 == 5 && (f7 & 0x20) ? "srai" : I[f3], rd, rs1, rs2);
        return opi(o, I[f3], rd, rs1, ii);
    }
    case 0x33: {
        static const char *const R[8] = {"add", "sll", "slt", "sltu", "xor", "srl", "or", "and"};
        static const char *const M[8] = {"mul", "mulh", "mulhsu", "mulhu", "div", "divu", "rem", "remu"};
        if (f7 == 1) return op3(o, M[f3], rd, rs1, rs2);
        if (f7 == 0x20) return op3(o, f3 == 0 ? "sub" : "sra", rd, rs1, rs2);
        return op3(o, R[f3], rd, rs1, rs2);
    }
    case 0x0F: return ps(o, f3 == 1 ? "fence.i" : "fence");
    case 0x2F: {
        static const char *const A[32] = {"amoadd.w", "amoswap.w", "lr.w", "sc.w", "amoxor.w", "?", "?", "?",
            "amoor.w", "?", "?", "?", "amoand.w", "?", "?", "?", "amomin.w", "?", "?", "?", "amomax.w", "?", "?", "?",
            "amominu.w", "?", "?", "?", "amomaxu.w", "?", "?", "?"};
        int f5 = f7 >> 2;
        o = pmn(o, A[f5]); o = pr(o, rd); o = pc_(o);
        if (f5 != 2) { o = pr(o, rs2); o = pc_(o); }
        *o++ = '('; o = pr(o, rs1); *o++ = ')';
        return o;
    }
    case 0x73: {
        if (w == 0x00000073) return ps(o, "ecall");
        if (w == 0x00100073) return ps(o, "ebreak");
        if (w == 0x30200073) return ps(o, "mret");
        if (w == 0x10200073) return ps(o, "sret");
        if (w == 0x10500073) return ps(o, "wfi");
        if ((w & 0xFE007FFF) == 0x12000073) { o = pmn(o, "sfence.vma"); o = pr(o, rs1); o = pc_(o); return pr(o, rs2); }
        static const char *const C[8] = {"?", "csrrw", "csrrs", "csrrc", "?", "csrrwi", "csrrsi", "csrrci"};
        const char *n = csr_name((uint32_t)w >> 20);
        o = pmn(o, C[f3]); o = pr(o, rd); o = pc_(o);
        o = n ? ps(o, n) : px(o, (uint32_t)w >> 20); o = pc_(o);
        return f3 >= 5 ? pd(o, rs1) : pr(o, rs1);
    }
    default: o = pmn(o, ".word"); return px(o, w);
    }
}

static char *dis16(uint32_t h, uint32_t pc, char *o)
{
    int op = h & 3, f3 = (h >> 13) & 7;
    int rd = (h >> 7) & 31, rs2 = (h >> 2) & 31;
    int rdp = 8 + ((h >> 2) & 7), rs1p = 8 + ((h >> 7) & 7);
    int32_t imm6 = sx(((h >> 12) & 1) << 5 | ((h >> 2) & 31), 6);
    int32_t jimm = sx(((h >> 12) & 1) << 11 | ((h >> 8) & 1) << 10 | ((h >> 9) & 3) << 8 | ((h >> 6) & 1) << 7 |
                      ((h >> 7) & 1) << 6 | ((h >> 2) & 1) << 5 | ((h >> 11) & 1) << 4 | ((h >> 3) & 7) << 1, 12);
    int32_t bimm = sx(((h >> 12) & 1) << 8 | ((h >> 5) & 3) << 6 | ((h >> 2) & 1) << 5 | ((h >> 10) & 3) << 3 |
                      ((h >> 3) & 3) << 1, 9);
    uint32_t lwoff = ((h >> 5) & 1) << 6 | ((h >> 10) & 7) << 3 | ((h >> 6) & 1) << 2;
    if (op == 0) {
        switch (f3) {
        case 0: {
            uint32_t n = ((h >> 7) & 15) << 6 | ((h >> 11) & 3) << 4 | ((h >> 5) & 1) << 3 | ((h >> 6) & 1) << 2;
            if (!n) break;
            return opi(o, "c.addi4spn", rdp, 2, (int32_t)n);
        }
        case 2: o = pmn(o, "c.lw"); o = pr(o, rdp); o = pc_(o); return mem(o, (int32_t)lwoff, rs1p);
        case 6: o = pmn(o, "c.sw"); o = pr(o, rdp); o = pc_(o); return mem(o, (int32_t)lwoff, rs1p);
        default: break;
        }
    } else if (op == 1) {
        switch (f3) {
        case 0: if (rd == 0) return ps(o, "c.nop"); return opi(o, "c.addi", rd, rd, imm6);
        case 1: o = pmn(o, "c.jal"); return px(o, pc + (uint32_t)jimm);
        case 2: o = pmn(o, "c.li"); o = pr(o, rd); o = pc_(o); return pd(o, imm6);
        case 3:
            if (rd == 2) {
                int32_t n = sx(((h >> 12) & 1) << 9 | ((h >> 3) & 3) << 7 | ((h >> 5) & 1) << 6 | ((h >> 2) & 1) << 5 |
                               ((h >> 6) & 1) << 4, 10);
                return opi(o, "c.addi16sp", 2, 2, n);
            }
            o = pmn(o, "c.lui"); o = pr(o, rd); o = pc_(o); return px(o, (uint32_t)imm6 & 0xFFFFFu);
        case 4: {
            int f2 = (h >> 10) & 3;
            if (f2 == 0) return opi(o, "c.srli", rs1p, rs1p, imm6 & 31);
            if (f2 == 1) return opi(o, "c.srai", rs1p, rs1p, imm6 & 31);
            if (f2 == 2) return opi(o, "c.andi", rs1p, rs1p, imm6);
            static const char *const A[4] = {"c.sub", "c.xor", "c.or", "c.and"};
            return op3(o, A[(h >> 5) & 3], rs1p, rs1p, rdp);
        }
        case 5: o = pmn(o, "c.j"); return px(o, pc + (uint32_t)jimm);
        case 6: o = pmn(o, "c.beqz"); o = pr(o, rs1p); o = pc_(o); return px(o, pc + (uint32_t)bimm);
        case 7: o = pmn(o, "c.bnez"); o = pr(o, rs1p); o = pc_(o); return px(o, pc + (uint32_t)bimm);
        default: break;
        }
    } else if (op == 2) {
        switch (f3) {
        case 0: return opi(o, "c.slli", rd, rd, imm6 & 31);
        case 2: {
            uint32_t n = ((h >> 12) & 1) << 5 | ((h >> 4) & 7) << 2 | ((h >> 2) & 3) << 6;
            o = pmn(o, "c.lwsp"); o = pr(o, rd); o = pc_(o); return mem(o, (int32_t)n, 2);
        }
        case 4:
            if (!((h >> 12) & 1)) {
                if (rs2 == 0) { if (rd == 1) return ps(o, "c.ret"); o = pmn(o, "c.jr"); return pr(o, rd); }
                o = pmn(o, "c.mv"); o = pr(o, rd); o = pc_(o); return pr(o, rs2);
            }
            if (rs2 == 0) { if (rd == 0) return ps(o, "c.ebreak"); o = pmn(o, "c.jalr"); return pr(o, rd); }
            return op3(o, "c.add", rd, rd, rs2);
        case 6: {
            uint32_t n = ((h >> 9) & 15) << 2 | ((h >> 7) & 3) << 6;
            o = pmn(o, "c.swsp"); o = pr(o, rs2); o = pc_(o); return mem(o, (int32_t)n, 2);
        }
        default: break;
        }
    }
    o = pmn(o, ".half");
    return px(o, h);
}

int disasm(uint32_t w, uint32_t pc, char *out)
{
    char *o = (w & 3) == 3 ? dis32(w, pc, out) : dis16(w & 0xFFFFu, pc, out);
    *o = 0;
    return (int)(o - out);
}
