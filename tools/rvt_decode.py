#!/usr/bin/env python3
"""RVT v1 CPU trace decoder (doc/cpu_trace.md).

Reference decoder for the RvtEncoder byte stream. Inputs:

  * a simulation log with encoder entries, lines
        RVT <kfirst> <len> <96-bit hex, byte0 = least significant>
    (SimTop with +define+RVT_DUMP), or
  * a byte stream: lines "<K|D> <hex byte>" (e.g. a 25K capture already
    8b10b-decoded, comma / idle removed; tools/rvt_capture25k.py). "E xx"
    lines mark words with a link error.

--resync (hardware captures): a decode error or a link error drops the
state and decoding restarts at the next SYNC instead of aborting; the
capture window may also start and end in the middle of a packet.

Output: one line per retired instruction / trap, or --compare against a
COMMIT_TRACE log (Spike --log-commits format) to check that the stream
reproduces the retire sequence exactly.

Pipeline trace (doc/pipeline_trace.md, encoder PIPE=1): STALL packets give
the cycles between retires. --pipe-compare checks the per-cycle sequence
against the core's KANATA_TRACE .pipe log, --kanata writes a Kanata log
(Konata) rebuilt from the stream, --cpi prints the cycles per reason.
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pipe_recon  # noqa: E402

K_SYNC = 0xF7  # K23.7
K_TIME = 0xFB  # K27.7
CLASSES = ["alu", "load", "store", "branch", "jump", "muldiv", "amo", "system"]
TVAL_CODES = {0, 1, 2, 4, 5, 6, 7, 12, 13, 15}


class DecodeError(Exception):
    pass


class Record:
    __slots__ = ("kind", "pc", "priv", "insn", "c32", "cls", "cause", "tval", "flush", "lost")

    def __init__(self, kind, pc, priv):
        self.kind, self.pc, self.priv = kind, pc, priv
        self.insn = None
        self.c32 = None
        self.cls = None
        self.cause = None
        self.tval = None
        self.flush = False
        self.lost = False

    def __str__(self):
        if self.kind == "trap":
            s = f"{self.priv} 0x{self.pc:08x} trap intr={self.cause >> 5} code={self.cause & 31}"
            if self.tval is not None:
                s += f" tval=0x{self.tval:08x}"
            return s
        w = f"0x{self.insn:0{8 if self.c32 else 4}x}" if self.insn is not None else ("32" if self.c32 else "16")
        return f"{self.priv} 0x{self.pc:08x} ({w}) {CLASSES[self.cls]}" + (" flush" if self.flush else "") + (
            " LOST" if self.lost else "")


class Decoder:
    def __init__(self):
        self.records = []
        self.times = []          # (icount, cycle, word_mode)
        self.synced = False
        self.prev_pc = None
        self.prev_c32 = None
        self.exp_valid = False
        self.priv = None
        self.next_pc = None      # target set by JUMP / SYNC
        self.pending_lost = False
        self.syncs = 0
        self.pipe = []           # per record "R" / (why, n) STALL runs / "X" break
        self.pipe_cycles = 0     # cycles accounted in self.pipe
        self.pipe_mode = False

    def _target(self):
        if self.next_pc is not None:
            pc = self.next_pc
            self.next_pc = None
            return pc
        if not self.exp_valid:
            raise DecodeError("no predictable pc (missing JUMP)")
        return (self.prev_pc + (4 if self.prev_c32 else 2)) & 0xFFFFFFFF

    def decode(self, items):
        """items: iterable of (is_k, byte)."""
        it = iter(items)

        def get(n):
            out = 0
            for i in range(n):
                k, b = next(it)
                if k is None:
                    raise DecodeError("link error inside a packet")
                if k:
                    if hasattr(it, "push"):
                        it.push((k, b))       # resync mode: the K code starts the next packet
                    raise DecodeError(f"K code 0x{b:02x} inside a packet")
                out |= b << (8 * i)
            return out

        for k, b in it:
            if k is None:
                raise DecodeError("link error")
            if k:
                if b == K_SYNC:
                    flags = get(1)
                    self.next_pc = get(4)
                    self.priv = flags & 3
                    self.pending_lost = bool(flags & 4)
                    self.synced = True
                    self.syncs += 1
                elif b == K_TIME:
                    mode = get(1)
                    if mode >> 4 != 1:
                        raise DecodeError(f"unknown RVT version {mode >> 4}")
                    icount = get(4)
                    cycle = get(4)
                    self.pipe_mode = bool(mode & 2)
                    # with PIPE, cycle = number of the cycle right after all
                    # cycles accounted so far
                    self.times.append((icount, cycle, mode & 1, self.pipe_cycles if self.synced else None))
                else:
                    raise DecodeError(f"unexpected K code 0x{b:02x}")
                continue
            if not self.synced:
                continue                      # wait for the first SYNC
            if b & 0x81 == 0x01:              # STALL (pipeline trace)
                why, nnn = (b >> 4) & 7, (b >> 1) & 7
                n = nnn + 1 if nnn < 7 else 8 + get(1)
                self.pipe.append((why, n))
                self.pipe_cycles += n
            elif b & 0x83 == 0x00:            # INST
                pc = self._target()
                c32 = bool(b & 0x40)
                r = Record("inst", pc, self.priv)
                r.c32, r.cls = c32, (b >> 3) & 7
                if b & 0x04:
                    r.insn = get(4 if c32 else 2)
                r.lost, self.pending_lost = self.pending_lost, False
                self.records.append(r)
                self.pipe.append("R")
                self.pipe_cycles += 1
                self.prev_pc, self.prev_c32, self.exp_valid = pc, c32, True
            elif b & 0xC0 == 0x80:            # JUMP
                self.priv = (b >> 4) & 3
                sss = b & 7
                if sss == 4:
                    self.next_pc = get(4)
                elif 1 <= sss <= 3:
                    d = get(sss)
                    if d & (1 << (8 * sss - 1)):
                        d -= 1 << (8 * sss)
                    self.next_pc = (self.prev_pc + 2 * d) & 0xFFFFFFFF
                else:
                    raise DecodeError(f"bad JUMP size {sss}")
            elif b & 0xE0 == 0xC0:            # TRAP
                pc = self._target()
                intr, code = (b >> 4) & 1, b & 15
                r = Record("trap", pc, self.priv)
                r.cause = (intr << 5) | code
                if not intr and code in TVAL_CODES:
                    r.tval = get(4)
                r.lost, self.pending_lost = self.pending_lost, False
                self.records.append(r)
                self.pipe.append("R")
                self.pipe_cycles += 1
                self.prev_pc, self.exp_valid = pc, False
            elif b == 0xE0:                   # FLUSH
                if self.records and self.records[-1].kind == "inst":
                    self.records[-1].flush = True
            else:
                raise DecodeError(f"reserved header 0x{b:02x}")
        return self.records

    def decode_resync(self, items):
        """Like decode(), but restarts at the next SYNC after an error.
        A K code inside a packet aborts it and is taken as the next header
        (as the 25K rvt_decoder does)."""
        it = _PushIter(items)
        self.errors = []
        while True:
            try:
                self.decode(it)
                break
            except StopIteration:      # window ended inside a packet
                break
            except DecodeError as e:
                self.errors.append((len(self.records), str(e)))
                self.pipe.append("X")
                self.synced = False
                self.next_pc = None
                self.exp_valid = False
        return self.records


class _PushIter:
    def __init__(self, items):
        self.it, self.pending = iter(items), []

    def __iter__(self):
        return self

    def __next__(self):
        return self.pending.pop() if self.pending else next(self.it)

    def push(self, x):
        self.pending.append(x)


def read_items(lines):
    """Yields (is_k, byte) from RVT entry lines or K/D byte lines."""
    for line in lines:
        m = re.search(r"\bRVT (\d) (\d+) ([0-9a-fA-F]+)", line)
        if m:
            kfirst, n, v = int(m.group(1)), int(m.group(2)), int(m.group(3), 16)
            for i in range(n):
                yield (kfirst == 1 and i == 0, (v >> (8 * i)) & 0xFF)
            continue
        m = re.match(r"\s*([KDE])\s+([0-9a-fA-F]{2})\s*$", line)
        if m:
            yield (None if m.group(1) == "E" else m.group(1) == "K", int(m.group(2), 16))


COMMIT_RE = re.compile(r"core\s+0:\s+(\d)\s+0x([0-9a-f]+)\s+\(0x([0-9a-f]+)\)(.*)")


def read_commits(lines):
    out = []
    for line in lines:
        m = COMMIT_RE.search(line)
        if not m:
            continue
        priv, pc, insn, rest = int(m.group(1)), int(m.group(2), 16), int(m.group(3), 16), m.group(4)
        t = re.search(r"trap 0x([0-9a-f]+) 0x([0-9a-f]+)", rest)
        if t:
            cause, tval = int(t.group(1), 16), int(t.group(2), 16)
            out.append(("trap", priv, pc, ((cause >> 31) << 5) | (cause & 31), tval))
        else:
            out.append(("inst", priv, pc, insn, None))
    return out


def compare(records, commits, word_mode=True):
    n = min(len(records), len(commits))
    for i in range(n):
        r, c = records[i], commits[i]
        kind, priv, pc, x, tval = c
        ok = r.kind == kind and r.priv == priv and r.pc == pc
        if ok and kind == "inst":
            if r.insn is not None:
                ok = r.insn == x
            else:
                ok = r.c32 == ((x & 3) == 3)
        if ok and kind == "trap":
            ok = r.cause == x and (r.tval is None or r.tval == tval)
        if not ok:
            print(f"MISMATCH at #{i}: rvt [{r}] vs commit {c}", file=sys.stderr)
            return False
    # The encoder registers its input once, so a simulation that stops right
    # after the last commit misses up to a couple of records at the tail.
    if not 0 <= len(commits) - len(records) <= 2:
        print(f"length differs: rvt {len(records)} vs commit {len(commits)}", file=sys.stderr)
        return False
    return True


def expand_pipe(pipe):
    """Per-cycle list ("R" / reason int) of each unbroken segment, with the
    index of the first record in it."""
    segs, cur, rec0, nrec = [], [], 0, 0
    for p in pipe:
        if p == "X":
            if cur:
                segs.append((rec0, cur))
            cur, rec0 = [], nrec
        elif p == "R":
            cur.append("R")
            nrec += 1
        else:
            cur.extend([p[0]] * p[1])
    if cur:
        segs.append((rec0, cur))
    return segs


def check_times(d):
    """TIME cycle deltas against the accounted cycles (PIPE, no resync)."""
    ok = bad = 0
    t = [x for x in d.times if x[3] is not None]
    for (i0, c0, _, p0), (i1, c1, _, p1) in zip(t, t[1:]):
        if (c1 - c0) & 0xFFFFFFFF == p1 - p0:
            ok += 1
        else:
            bad += 1
    return ok, bad


def pipe_compare(cycles, path):
    """The stream starts at the first SYNC (its first STALL run may be cut),
    so align on the first retire."""
    ref = [ln.strip() for ln in open(path)]
    got = ["R" if c == "R" else str(c) for c in cycles]
    if "R" not in got or "R" not in ref:
        return False, "no retire to align on"
    g0 = got.index("R")
    off = ref.index("R") - g0
    n = 0
    for i in range(g0, len(got)):
        if i + off >= len(ref):
            break
        if ref[i + off] != got[i]:
            return False, f"differs at cycle {i + off}: rvt {got[i:i + 8]} .pipe {ref[i + off:i + off + 8]}"
        n += 1
    # the leading run is cut at the first SYNC, and the encoder also counts
    # the reset-time cycle the .pipe log does not have: compare the overlap
    r0 = ref.index("R")
    k = min(g0, r0)
    lead = got[g0 - k:g0]
    if lead != ref[r0 - k:r0]:
        return False, "leading STALL run does not match"
    return True, f"{n + len(lead)} cycles match the .pipe log ({len(ref) - n - len(lead)} not covered)"


def write_kanata(path, records, cycles):
    toks = pipe_recon.rebuild(cycles, with_last=True)
    ev = {}

    def at(c, line):
        ev.setdefault(c, []).append(line)
    for kid, (r, (d, x, m, last)) in enumerate(zip(records, toks)):
        start = d if d is not None else (x if x is not None else m)
        at(start, f"I\t{kid}\t{kid}\t0")
        if r.kind == "trap":
            text = f"{r.pc:08x}: trap cause {r.cause}"
        elif r.insn is not None:
            text = f"{r.pc:08x}: {r.insn:0{8 if r.c32 else 4}x} {CLASSES[r.cls]}"
        else:
            text = f"{r.pc:08x}: {CLASSES[r.cls]}"
        at(start, f"L\t{kid}\t0\t{text}")
        held = (last - m) if last is not None else 0
        if held:
            at(start, f"L\t{kid}\t1\tMEM wait {held}")
        for c, st in ((d, "D"), (x, "X"), (m, "M")):
            if c is not None:
                at(c, f"S\t{kid}\t0\t{st}")
        if last is None:
            continue
        at(last + 1, f"S\t{kid}\t0\tW")
        at(last + 2, f"R\t{kid}\t{kid}\t{1 if r.kind == 'trap' else 0}")
    with open(path, "w") as f:
        f.write("Kanata\t0004\nC=\t0\n")
        prev = 0
        for c in sorted(ev):
            if c > prev:
                f.write(f"C\t{c - prev}\n")
                prev = c
            f.write("\n".join(ev[c]) + "\n")
    return len(toks)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", help="log with RVT entry lines or K/D byte lines ('-' = stdin)")
    ap.add_argument("--compare", metavar="LOG", help="COMMIT_TRACE log to compare against (may be the same file)")
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--resync", action="store_true", help="restart at the next SYNC after an error (hardware captures)")
    ap.add_argument("--pipe-compare", metavar="PIPE", help="KANATA_TRACE .pipe log to compare the per-cycle stream with")
    ap.add_argument("--kanata", metavar="OUT", help="write a Kanata log rebuilt from the pipeline trace")
    ap.add_argument("--cpi", action="store_true", help="print cycles per stall reason")
    a = ap.parse_args()
    src = sys.stdin if a.input == "-" else open(a.input)
    lines = src.read().splitlines()
    d = Decoder()
    recs = d.decode_resync(read_items(lines)) if a.resync else d.decode(read_items(lines))
    if not a.quiet and not a.compare:
        for r in recs:
            print(r)
    insts = sum(1 for r in recs if r.kind == "inst")
    print(f"# records {len(recs)} (instructions {insts}, traps {len(recs) - insts}), "
          f"SYNC {d.syncs}, TIME {len(d.times)}", file=sys.stderr)
    if a.resync:
        for at, e in d.errors:
            print(f"# resync after record {at}: {e}", file=sys.stderr)
        # consistency: an address must always carry the same instruction word
        words, bad = {}, 0
        for r in recs:
            if r.kind == "inst" and r.insn is not None:
                if words.setdefault((r.priv, r.pc), r.insn) != r.insn:
                    bad += 1
        print(f"# errors {len(d.errors)}, instruction words {len(words)} addresses, {bad} inconsistent", file=sys.stderr)
    segs = expand_pipe(d.pipe) if d.pipe_mode or a.pipe_compare or a.kanata or a.cpi else []
    if d.pipe_mode or a.pipe_compare:
        ok, bad = check_times(d)
        print(f"# pipeline trace: {sum(len(c) for _, c in segs)} cycles in {len(segs)} segment(s), "
              f"TIME deltas {ok} ok / {bad} bad", file=sys.stderr)
        if bad:
            sys.exit("TIME cycle deltas do not match the STALL runs")
    if a.cpi:
        tot = {}
        for _, cyc in segs:
            for c in cyc:
                tot[c] = tot.get(c, 0) + 1
        n = sum(tot.values()) or 1
        for k in [x for x in range(8) if x in tot] + ["R"]:
            name = "RETIRE" if k == "R" else pipe_recon.NAMES[k]
            print(f"  {name:9s} {tot.get(k, 0):9d} {100 * tot.get(k, 0) / n:6.1f} %")
        print(f"  CPI {n / max(tot.get('R', 0), 1):.2f}")
    if a.pipe_compare:
        if not segs:
            sys.exit("no pipeline trace in the stream")
        ok, msg = pipe_compare(segs[0][1], a.pipe_compare)
        print(("OK: " if ok else "MISMATCH: ") + msg)
        if not ok:
            sys.exit(1)
    if a.kanata:
        if not segs:
            sys.exit("no pipeline trace in the stream")
        rec0, cyc = max(segs, key=lambda s: len(s[1]))
        n = write_kanata(a.kanata, recs[rec0:], cyc)
        print(f"# Kanata: {n} instructions -> {a.kanata}", file=sys.stderr)
    if a.compare:
        commits = read_commits(open(a.compare).read().splitlines())
        if compare(recs, commits):
            print(f"OK: {len(recs)} records match the commit log ({len(commits)} commits)")
        else:
            sys.exit(1)


if __name__ == "__main__":
    main()
