// DDR3 read eye centring with the DQ IODELAY (Ddr3Ctrl DQ_DLY / CAL_CMD).
//
// The hardware calibration only picks a sample slot (quarter CK, ~1.7 ns);
// a beat is two slots wide, so the chosen slot can sit right next to a
// beat transition (on the Primer 20K the odd beats had zero margin and
// Linux fetched corrupted instruction words, doc/cpu_trace.md section 6).
// This routine measures the eye edges with the input delay and moves the
// delay so the sample lands in the middle of the eye:
//
//   * At delay 0 the scan gives the passing run first0..last0 (slots).
//   * Raising the delay moves the sample point earlier on the pin. The
//     early eye edge is reached when slot first0 stops passing (delay dE),
//     the late edge when slot last0 + 1 starts passing (delay dL). Edges in
//     time: E = first0*T - dE*t, L = (last0 + 1)*T - dL*t (T = slot,
//     t = delay step).
//   * The centre (E + L) / 2 is reached at slot first0 + n/2 with delay
//     (dE + dL) / 2 when the run length n = last0 + 1 - first0 is even
//     (the usual 2-slot run) — no need to know T / t. For odd n the slot
//     length in steps K is needed; it is measured from the second edge
//     crossing when that is in range, otherwise DLYCAL_K_DEFAULT
//     (1.684 ns / 25 ps).
//   * Even and odd beats are measured separately but share the delay: each
//     parity's best delay is taken modulo K to the pair closest together
//     and averaged.
//
// The eye can be wider than a slot (on the Primer 20K ~108 of the 116
// steps of a beat), so a neighbouring slot may pass as well and the
// hardware's run centre is not necessarily the centred slot: the slots are
// loaded explicitly (CAL_CMD bit 1, not an override) and a final scan checks
// that they pass. Re-calibrations keep them while they pass.
#ifndef DDR3_DLYCAL_H
#define DDR3_DLYCAL_H
#include <stdint.h>

#define DLYCAL_CTL        0xA0007000u
#define DLYCAL_REG(o)     (*(volatile uint32_t *)(DLYCAL_CTL + (o)))
#define DLYCAL_STEP       2
#define DLYCAL_MAX        127
#define DLYCAL_K_DEFAULT  67

struct dlycal_res {
    int32_t d;               // delay applied (0 = fallback)
    int32_t k;               // slot length in steps used
    int32_t de[2], dl[2];    // edge delays per parity (-1 = not found)
    int32_t sel[2];          // slots loaded (even / odd)
    uint32_t r0, rf;         // scan result at delay 0 and at the final delay
};

static uint32_t dlycal_scan(uint32_t d)
{
    DLYCAL_REG(0x38) = d;
    for (uint32_t t = 0; t < 100000u && ((DLYCAL_REG(0x38) >> 16) & 0x7Fu) != d; t++) { }
    uint32_t n = DLYCAL_REG(0x2C) + DLYCAL_REG(0x30);
    DLYCAL_REG(0x3C) = 1;
    for (uint32_t t = 0; t < 100000u && DLYCAL_REG(0x2C) + DLYCAL_REG(0x30) == n; t++) { }
    return DLYCAL_REG(0x3C);
}

// slot s passes for parity p in scan result r
static int dlycal_pass(uint32_t r, int p, int s)
{
    uint32_t h = p ? r >> 16 : r & 0xFFFFu;
    return (h & 0x8000u) && s >= (int)(h & 0x3Fu) && s <= (int)((h >> 8) & 0x3Fu);
}

static int32_t dlycal_iabs(int32_t x) { return x < 0 ? -x : x; }

static void ddr3_dlycal(struct dlycal_res *o)
{
    int32_t f0[2], l0[2], de2[2], dl2[2], best[2], slot[2];
    uint32_t r = dlycal_scan(0);
    o->r0 = r; o->d = 0; o->k = DLYCAL_K_DEFAULT; o->sel[0] = o->sel[1] = -1;
    for (int p = 0; p < 2; p++) {
        uint32_t h = p ? r >> 16 : r & 0xFFFFu;
        f0[p] = h & 0x3Fu; l0[p] = (h >> 8) & 0x3Fu;
        o->de[p] = o->dl[p] = de2[p] = dl2[p] = -1;
    }
    if ((r & 0x80008000u) != 0x80008000u) { o->rf = r; return; }
    for (int32_t d = DLYCAL_STEP; d <= DLYCAL_MAX; d += DLYCAL_STEP) {
        r = dlycal_scan((uint32_t)d);
        for (int p = 0; p < 2; p++) {
            if (o->de[p] < 0 && !dlycal_pass(r, p, f0[p])) o->de[p] = d;
            if (de2[p] < 0 && f0[p] < l0[p] && !dlycal_pass(r, p, f0[p] + 1)) de2[p] = d;
            if (o->dl[p] < 0 && dlycal_pass(r, p, l0[p] + 1)) o->dl[p] = d;
            if (dl2[p] < 0 && dlycal_pass(r, p, l0[p] + 2)) dl2[p] = d;
        }
    }
    // slot length in steps from a second edge crossing, if one was seen
    for (int p = 0; p < 2; p++) {
        if (o->de[p] >= 0 && de2[p] > o->de[p]) { o->k = de2[p] - o->de[p]; break; }
        if (o->dl[p] >= 0 && dl2[p] > o->dl[p]) { o->k = dl2[p] - o->dl[p]; break; }
    }
    int32_t k = o->k;
    for (int p = 0; p < 2; p++) {
        best[p] = -1;
        if (o->de[p] < 0 || o->dl[p] < 0) continue;
        int32_t sum = o->de[p] + o->dl[p], n = l0[p] + 1 - f0[p];
        if ((n & 1) == 0) { best[p] = sum / 2; slot[p] = f0[p] + n / 2; }
        else if (k >= sum) { best[p] = (k + sum) / 2; slot[p] = f0[p] + (n + 1) / 2; }
        else { best[p] = (sum - k) / 2; slot[p] = f0[p] + (n - 1) / 2; }
    }
    // Shared delay: shifting one parity's delay by K moves its slot by one.
    // Pick the copies of the two delays closest together and average.
    int32_t d = 0, sl[2] = {-1, -1};
    if (best[0] >= 0 || best[1] >= 0) {
        int32_t gap = 0x7FFF, ba = 0;
        for (int32_t i = -1; i <= 1; i++)
            for (int32_t j = -1; j <= 1; j++) {
                int32_t a = best[0] + i * k, b = best[1] + j * k;
                if (best[0] < 0) { if (i) continue; a = b; }
                if (best[1] < 0) { if (j) continue; b = a; }
                if (a < 0 || b < 0 || a > DLYCAL_MAX || b > DLYCAL_MAX) continue;
                if (dlycal_iabs(a - b) < gap) {
                    gap = dlycal_iabs(a - b); ba = (a + b + 1) / 2;
                    sl[0] = best[0] < 0 ? -1 : slot[0] + i;
                    sl[1] = best[1] < 0 ? -1 : slot[1] + j;
                }
            }
        d = ba;
    }
    // a parity without measured edges keeps the run centre (rounded up) of delay 0
    for (int p = 0; p < 2; p++)
        if (sl[p] < 0) { sl[p] = (f0[p] + l0[p] + 1) / 2; }
    if (best[0] < 0 && best[1] < 0) d = 0;
    DLYCAL_REG(0x3C) = 2u | (uint32_t)sl[0] << 16 | (uint32_t)sl[1] << 24;
    r = dlycal_scan((uint32_t)d);
    if (!dlycal_pass(r, 0, sl[0]) || !dlycal_pass(r, 1, sl[1])) {
        d = 0; sl[0] = (f0[0] + l0[0] + 1) / 2; sl[1] = (f0[1] + l0[1] + 1) / 2;
        DLYCAL_REG(0x3C) = 2u | (uint32_t)sl[0] << 16 | (uint32_t)sl[1] << 24;
        r = dlycal_scan(0);
    }
    o->d = d; o->rf = r; o->sel[0] = sl[0]; o->sel[1] = sl[1];
}
#endif
