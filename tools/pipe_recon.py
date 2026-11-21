#!/usr/bin/env python3
"""Rebuild per-instruction pipeline timing from the retire / reason stream
and check it against the core's own Kanata log (doc/pipeline_trace.md).

    pipe_recon.py KANATA_LOG [--pipe KANATA_LOG.pipe] [--stats]

The .pipe file (written next to the Kanata log under KANATA_TRACE) has one
line per Kanata cycle: "R" when o_trace retired (commit or trap), otherwise
the PIPE_* reason (0..7). It is the registered o_trace view, so line c
describes the MEM stage in Kanata cycle c - 1... which, with line numbers
counted from 0, is simply index c = Kanata cycle c.

Reconstruction (in-order pipeline, a stalled stage holds every older stage):
  * MEM tokens: an instruction occupies MEM from its first LOAD/STORE (held)
    cycle, or its retire cycle, through the retire; a bubble occupies one.
  * EX tokens = MEM tokens without EXBUSY bubbles (created at MEM's input
    while EX held its divide). A token enters EX in the cycle the previous
    EX token entered MEM.
  * ID tokens = EX tokens without RAW bubbles (created at EX's input while
    ID held). A token enters ID in the cycle the previous ID token entered EX.
"""
import argparse
import collections
import sys

NAMES = ["FETCH", "STRADDLE", "RAW", "BRANCH", "REDIRECT", "LOAD", "STORE", "EXBUSY"]
LOAD, STORE, RAW, EXBUSY = 5, 6, 2, 7


def read_pipe(path):
    return [ln.strip() for ln in open(path)]


def tokens_from(recs):
    """[(is_insn, why, t_mem, t_last)] in MEM order; recs[t] is "R", or a
    reason as a digit string or int."""
    toks = []
    held = False
    for t, r in enumerate(recs):
        r = str(r)
        if held:                       # the held instruction continues
            held = r in ("5", "6")
            if r == "R":
                toks[-1] = toks[-1][:3] + (t,)
            continue
        if r == "R":
            toks.append((True, None, t, t))
        elif r in ("5", "6"):
            toks.append((True, None, t, None))
            held = True
        else:
            toks.append((False, int(r), t, t))
    return toks


def rebuild(recs, with_last=False):
    """Per instruction token: (t_id, t_ex, t_mem[, t_retire]); None when the
    window starts too late to tell."""
    toks = tokens_from(recs)
    t_m = [tok[2] for tok in toks]
    # EX: skip EXBUSY bubbles
    ex = [i for i, (ins, why, _, _) in enumerate(toks) if ins or why != EXBUSY]
    t_x = {}
    for a, b in zip(ex, ex[1:]):
        t_x[b] = t_m[a]
    # ID: EX tokens minus RAW bubbles
    idt = [i for i in ex if toks[i][0] or toks[i][1] != RAW]
    t_d = {}
    for a, b in zip(idt, idt[1:]):
        t_d[b] = t_x.get(a)
    out = []
    for i, (ins, _, t, last) in enumerate(toks):
        if ins:
            out.append((t_d.get(i), t_x.get(i), t, last) if with_last else (t_d.get(i), t_x.get(i), t))
    return out


def read_kanata(path):
    """kid -> {stage: first cycle}, ordered list of kids that reached M."""
    cyc = 0
    st = collections.defaultdict(dict)
    for ln in open(path):
        f = ln.rstrip("\n").split("\t")
        if f[0] == "C":
            cyc += int(f[1])
        elif f[0] == "C=":
            cyc = int(f[1])
        elif f[0] == "S":
            st[int(f[1])].setdefault(f[3], cyc)
    kids = sorted(k for k, v in st.items() if "M" in v)
    return [(st[k].get("D"), st[k].get("X"), st[k]["M"], k) for k in kids]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("kanata")
    ap.add_argument("--pipe")
    ap.add_argument("--stats", action="store_true")
    a = ap.parse_args()
    recs = read_pipe(a.pipe or a.kanata + ".pipe")
    if len(recs) < 2:
        print(f"{a.kanata}: empty, skipped")
        return
    got = rebuild(recs)
    ref = read_kanata(a.kanata)
    n = min(len(got), len(ref))
    bad = 0
    for i in range(n):
        g, r = got[i], ref[i]
        diff = [s for s, gv, rv in zip("DXM", g, r[:3]) if gv is not None and gv != rv]
        if diff:
            bad += 1
            if bad <= 10:
                print(f"#{i} kid {r[3]}: rebuilt D/X/M {g} kanata {r[:3]} ({''.join(diff)})")
    tail = abs(len(got) - len(ref))
    cnt = collections.Counter(r for r in recs[1:])
    retire = cnt.pop("R", 0)
    print(f"{a.kanata}: {n} insns compared, {bad} mismatches, count diff {tail} "
          f"(rebuilt {len(got)} / kanata {len(ref)}), cycles {len(recs) - 1}, retire {retire}")
    if a.stats:
        tot = len(recs) - 1
        for k in sorted(cnt):
            print(f"  {NAMES[int(k)]:9s} {cnt[k]:8d}  {100 * cnt[k] / tot:5.1f} %")
        print(f"  {'RETIRE':9s} {retire:8d}  {100 * retire / tot:5.1f} %  (CPI {tot / max(retire, 1):.2f})")
    sys.exit(1 if bad or tail > 2 else 0)


if __name__ == "__main__":
    main()
