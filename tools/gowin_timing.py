#!/usr/bin/env python3
"""Summarise a Gowin PnR timing report and fail on negative setup slack.

    tools/gowin_timing.py build/<target>/impl/pnr/<name>_tr_content.html

Prints the per-clock Fmax table and the setup TNS of every clock; exits 1 if
any clock has a negative setup TNS (used by eda/build_gowin.mk with
TIMING_CHECK=1, so a bitstream that does not close timing is not mistaken
for a good one).
"""
import html
import re
import sys


def rows(path):
    s = open(path, encoding="utf-8", errors="replace").read()
    for r in re.findall(r"<tr[^>]*>(.*?)</tr>", s, re.S):
        cells = [re.sub(r"\s+", " ", html.unescape(re.sub(r"<[^>]+>", "", c))).strip()
                 for c in re.findall(r"<t[dh][^>]*>(.*?)</t[dh]>", r, re.S)]
        if cells:
            yield cells


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    fmax, tns = [], {}
    for c in rows(sys.argv[1]):
        # Max Frequency Summary: NO. | clock | constraint(MHz) | Fmax(MHz) | levels | entity
        if len(c) >= 4 and re.match(r"\d+$", c[0]) and c[2].endswith("(MHz)") and c[3].endswith("(MHz)"):
            fmax.append((c[1], c[2], c[3]))
        # Total Negative Slack Summary: clock | Setup/Hold | TNS | endpoints
        if len(c) == 4 and c[1] in ("Setup", "Hold") and re.match(r"-?[0-9.]+$", c[2]):
            tns[(c[0], c[1])] = (float(c[2]), c[3])
    bad = []
    for name, want, got in fmax:
        t, n = tns.get((name, "Setup"), (0.0, "0"))
        flag = "" if t >= 0 else f"   <-- setup TNS {t:.3f} ns ({n} endpoints)"
        print(f"  {name:28s} {want:>14s} -> {got:>14s}{flag}")
    for (name, kind), (t, n) in sorted(tns.items()):
        if t < 0:
            bad.append(f"{name} {kind} TNS {t:.3f} ns ({n} endpoints)")
    if bad:
        print("timing NOT met: " + "; ".join(bad))
        return 1
    print("timing met")
    return 0


if __name__ == "__main__":
    sys.exit(main())
