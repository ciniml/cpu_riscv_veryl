#!/usr/bin/env python3
"""Check the 25K viewer's pipeline view model (eda/trace_viewer_25k/sw/viewer.c
pv_rebuild) against the full rebuild (tools/pipe_recon.py).

    pipe_view_check.py LOG [LOG ...]

LOG: an RVT stream with the pipeline trace (a simulation log with "RVT k len hex"
lines from tools/run_rvt_pipe_check.sh, a 25K capture with K/D lines, or an
fpga_samples rtl/trace/test/rvt/*_in.mem vector).

The viewer gets, per record, only the stall split rvt_stats stores (pw: held
LOAD/STORE, EXBUSY, RAW, FETCH+STRADDLE, BRANCH+REDIRECT cycles in front of it,
saturating). It lays them out in the fixed order RAW, other bubbles, EXBUSY,
held, and streams the same token rules as pipe_recon. Here both are run over
each unbroken segment and the D / X / M / retire cycles compared per
instruction, relative to that instruction's M cycle (the absolute cycle only
drifts where a count saturated).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pipe_recon  # noqa: E402
import rvt_decode  # noqa: E402

UNK = None


def split(cycles):
    """Per record (retire): the pw fields as rvt_stats saturates them."""
    out, sp = [], [0] * 5      # held, ex, raw, fe, fl
    for c in cycles:
        if c == "R":
            out.append(tuple(sp))
            sp = [0] * 5
        elif c in (5, 6):
            sp[0] = min(255, sp[0] + 1)
        elif c == 7:
            sp[1] = min(63, sp[1] + 1)
        elif c == 2:
            sp[2] = min(3, sp[2] + 1)
        elif c in (3, 4):
            sp[4] = min(7, sp[4] + 1)
        else:
            sp[3] = min(511, sp[3] + 1)
    return out


def model(pws):
    """viewer.c pv_rebuild: [(d, x, m, retire)]."""
    t, lx, li = 0, UNK, UNK
    out = []
    for held, ex, raw, fe, fl in pws:
        if raw:
            lx = t + raw - 1
            t += raw
        bub = fe + fl
        if bub:
            li = t + bub - 2 if bub >= 2 else lx
            lx = t + bub - 1
            t += bub
        t += ex
        x, d = lx, li
        li, lx = x, t
        out.append((d, x, t, t + held))
        t += held + 1
    return out


def check(cycles):
    ref = pipe_recon.rebuild(cycles, with_last=True)
    got = model(split(cycles))
    n = min(len(ref), len(got))
    bad = known = 0
    for i in range(n):
        (rd, rx, rm, rl), (gd, gx, gm, gl) = ref[i], got[i]
        if rl is None:
            continue
        diffs = []
        for name, r, g in (("D", rd, gd), ("X", rx, gx)):
            if r is None or g is None:
                continue
            known += name == "D"
            if r - rm != g - gm:
                diffs.append(f"{name} {r - rm:+d}/{g - gm:+d}")
        if rl - rm != gl - gm:
            diffs.append(f"held {rl - rm}/{gl - gm}")
        if diffs:
            bad += 1
            if bad <= 5:
                print(f"    #{i}: rebuilt vs view (relative to M): {', '.join(diffs)}")
    return n, known, bad


def main():
    total_bad = 0
    for path in sys.argv[1:]:
        if path.endswith("_in.mem"):
            items = []
            for ln in open(path):
                w = int(ln, 16)
                items.append((None if w & 0x200 else bool(w & 0x100), w & 0xFF))
        else:
            items = list(rvt_decode.read_items(open(path).read().splitlines()))
        d = rvt_decode.Decoder()
        d.decode_resync(iter(items))
        segs = rvt_decode.expand_pipe(d.pipe)
        if not segs:
            print(f"{path}: no pipeline trace")
            continue
        n = known = bad = 0
        for _, cyc in segs:
            a, b, c = check(cyc)
            n, known, bad = n + a, known + b, bad + c
        total_bad += bad
        print(f"{path}: {n} instructions in {len(segs)} segment(s), {known} with D known, {bad} differ")
    sys.exit(1 if total_bad else 0)


if __name__ == "__main__":
    main()
