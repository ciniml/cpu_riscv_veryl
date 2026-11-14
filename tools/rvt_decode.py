#!/usr/bin/env python3
"""RVT v1 CPU trace decoder (doc/cpu_trace.md).

Reference decoder for the RvtEncoder byte stream. Inputs:

  * a simulation log with encoder entries, lines
        RVT <kfirst> <len> <96-bit hex, byte0 = least significant>
    (SimTop with +define+RVT_DUMP), or
  * a byte stream: lines "<K|D> <hex byte>" (e.g. a 25K capture already
    8b10b-decoded, comma / idle removed).

Output: one line per retired instruction / trap, or --compare against a
COMMIT_TRACE log (Spike --log-commits format) to check that the stream
reproduces the retire sequence exactly.
"""
import argparse
import re
import sys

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
                if k:
                    raise DecodeError(f"K code 0x{b:02x} inside a packet")
                out |= b << (8 * i)
            return out

        for k, b in it:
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
                    self.times.append((icount, cycle, mode & 1))
                else:
                    raise DecodeError(f"unexpected K code 0x{b:02x}")
                continue
            if not self.synced:
                continue                      # wait for the first SYNC
            if b & 0x80 == 0:                 # INST
                pc = self._target()
                c32 = bool(b & 0x40)
                r = Record("inst", pc, self.priv)
                r.c32, r.cls = c32, (b >> 3) & 7
                if b & 0x04:
                    r.insn = get(4 if c32 else 2)
                r.lost, self.pending_lost = self.pending_lost, False
                self.records.append(r)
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
                self.prev_pc, self.exp_valid = pc, False
            elif b == 0xE0:                   # FLUSH
                if self.records and self.records[-1].kind == "inst":
                    self.records[-1].flush = True
            else:
                raise DecodeError(f"reserved header 0x{b:02x}")
        return self.records


def read_items(lines):
    """Yields (is_k, byte) from RVT entry lines or K/D byte lines."""
    for line in lines:
        m = re.search(r"\bRVT (\d) (\d+) ([0-9a-fA-F]+)", line)
        if m:
            kfirst, n, v = int(m.group(1)), int(m.group(2)), int(m.group(3), 16)
            for i in range(n):
                yield (kfirst == 1 and i == 0, (v >> (8 * i)) & 0xFF)
            continue
        m = re.match(r"\s*([KD])\s+([0-9a-fA-F]{2})\s*$", line)
        if m:
            yield (m.group(1) == "K", int(m.group(2), 16))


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


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", help="log with RVT entry lines or K/D byte lines ('-' = stdin)")
    ap.add_argument("--compare", metavar="LOG", help="COMMIT_TRACE log to compare against (may be the same file)")
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args()
    src = sys.stdin if a.input == "-" else open(a.input)
    lines = src.read().splitlines()
    d = Decoder()
    recs = d.decode(read_items(lines))
    if not a.quiet and not a.compare:
        for r in recs:
            print(r)
    insts = sum(1 for r in recs if r.kind == "inst")
    print(f"# records {len(recs)} (instructions {insts}, traps {len(recs) - insts}), "
          f"SYNC {d.syncs}, TIME {len(d.times)}", file=sys.stderr)
    if a.compare:
        commits = read_commits(open(a.compare).read().splitlines())
        if compare(recs, commits):
            print(f"OK: {len(recs)} records match the commit log ({len(commits)} commits)")
        else:
            sys.exit(1)


if __name__ == "__main__":
    main()
