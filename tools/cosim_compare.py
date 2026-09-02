#!/usr/bin/env python3
"""Compare a Spike commit log against the Core's COMMIT_TRACE output.

Both logs are normalised into one event stream per side and compared
instruction by instruction:

  commit : pc, raw insn, privilege, rd write (x0 excluded), data-memory
           access (address for loads, address + data for stores)
  trap   : pc of the trapping instruction, tval

Spike side (`spike -l --log-commits --log=<file>`):
  core   0: 3 0x80000004 (0x00000093) x1  0x00000000
  core   0: 3 0x80000014 (0x00a12623) mem 0x8000200c 0x00000042
  core   0: exception trap_illegal_instruction, epc 0x800000dc
  core   0:           tval 0x18005073
Lines without a privilege column (the -l disassembly), `>>>>` symbol
lines and everything before the first RTL PC (Spike's boot ROM at
0x1000) are skipped.

RTL side (`+define+COMMIT_TRACE`, see src/core.veryl):
  core   0: 3 0x80000004 (0x00000093) x1 0x00000000
  core   0: 3 0x800000dc (0x18005073) trap 0x00000002 0x18005073

CSR write entries (`c773_mtvec 0x...`) are parsed but not compared by
default: Spike logs post-WARL values and side-effect CSRs (mstatush,
tcontrol on mret) that this core does not model. `--csr` compares the
values of CSRs both sides report.

Reads of the counter CSRs (cycle/time/instret and their M-mode twins)
never match between an ISS and RTL, so the rd value of such a CSR
instruction is ignored.

Exit status: 0 on match, 1 on the first divergence (with context), 2 on
usage errors.
"""
import argparse
import re
import sys

COMMIT_RE = re.compile(r"^core\s+\d+:\s+(\d)\s+0x([0-9a-f]+)\s+\(0x([0-9a-f]+)\)(.*)$")
EXC_RE = re.compile(r"^core\s+\d+:\s+exception\s+(\S+),\s+epc\s+0x([0-9a-f]+)")
TVAL_RE = re.compile(r"^core\s+\d+:\s+tval\s+0x([0-9a-f]+)")
REG_RE = re.compile(r"x(\d+)\s+0x([0-9a-f]+)")
MEM_RE = re.compile(r"mem\s+0x([0-9a-f]+)(?:\s+0x([0-9a-f]+))?")
CSR_RE = re.compile(r"c(\d+)_\S*\s+0x([0-9a-f]+)")
RTL_TRAP_RE = re.compile(r"trap\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)")

SPIKE_CAUSE = {
    "trap_instruction_address_misaligned": 0,
    "trap_instruction_access_fault": 1,
    "trap_illegal_instruction": 2,
    "trap_breakpoint": 3,
    "trap_load_address_misaligned": 4,
    "trap_load_access_fault": 5,
    "trap_store_address_misaligned": 6,
    "trap_store_access_fault": 7,
    "trap_user_ecall": 8,
    "trap_supervisor_ecall": 9,
    "trap_machine_ecall": 11,
    "trap_instruction_page_fault": 12,
    "trap_load_page_fault": 13,
    "trap_store_page_fault": 15,
}

COUNTER_CSRS = {0xC00, 0xC01, 0xC02, 0xC80, 0xC81, 0xC82,
                0xB00, 0xB02, 0xB80, 0xB82}


def is_counter_read(insn):
    """CSR instruction whose rd receives a counter value."""
    if insn & 0x7F != 0x73:
        return False
    funct3 = (insn >> 12) & 7
    if funct3 == 0:
        return False
    return ((insn >> 20) & 0xFFF) in COUNTER_CSRS


class Event:
    __slots__ = ("kind", "pc", "insn", "priv", "rd", "rdval",
                 "mem_addr", "mem_data", "csrs", "cause", "tval", "line")

    def __init__(self, kind, line):
        self.kind = kind
        self.line = line
        self.pc = self.insn = self.priv = None
        self.rd = self.rdval = None
        self.mem_addr = self.mem_data = None
        self.csrs = {}
        self.cause = self.tval = None

    def __str__(self):
        return self.line


def parse_commit_tail(ev, tail):
    m = REG_RE.search(tail)
    if m and int(m.group(1)) != 0:
        ev.rd, ev.rdval = int(m.group(1)), int(m.group(2), 16)
    m = MEM_RE.search(tail)
    if m:
        ev.mem_addr = int(m.group(1), 16)
        ev.mem_data = int(m.group(2), 16) if m.group(2) else None
    for m in CSR_RE.finditer(tail):
        ev.csrs[int(m.group(1))] = int(m.group(2), 16)


def parse_spike(lines):
    events = []
    pending = None  # exception waiting for its tval line
    for line in lines:
        line = line.rstrip("\n")
        if pending is not None:
            m = TVAL_RE.match(line)
            if m:
                pending.tval = int(m.group(1), 16)
                events.append(pending)
                pending = None
                continue
            # Some traps have no tval line.
            pending.tval = 0
            events.append(pending)
            pending = None
        m = EXC_RE.match(line)
        if m:
            ev = Event("trap", line)
            ev.cause = SPIKE_CAUSE.get(m.group(1), m.group(1))
            ev.pc = int(m.group(2), 16)
            pending = ev
            continue
        m = COMMIT_RE.match(line)
        if m:
            ev = Event("commit", line)
            ev.priv = int(m.group(1))
            ev.pc = int(m.group(2), 16)
            ev.insn = int(m.group(3), 16)
            parse_commit_tail(ev, m.group(4))
            events.append(ev)
    if pending is not None:
        pending.tval = 0
        events.append(pending)
    return events


def parse_rtl(lines):
    events = []
    for line in lines:
        line = line.rstrip("\n")
        m = COMMIT_RE.match(line)
        if not m:
            continue
        tail = m.group(4)
        t = RTL_TRAP_RE.search(tail)
        if t:
            ev = Event("trap", line)
            ev.priv = int(m.group(1))
            ev.pc = int(m.group(2), 16)
            ev.insn = int(m.group(3), 16)
            cause = int(t.group(1), 16)
            ev.cause = cause if cause < 0x80000000 else "interrupt"
            ev.tval = int(t.group(2), 16)
        else:
            ev = Event("commit", line)
            ev.priv = int(m.group(1))
            ev.pc = int(m.group(2), 16)
            ev.insn = int(m.group(3), 16)
            parse_commit_tail(ev, tail)
        events.append(ev)
    return events


def compare(spike, rtl, compare_csr=False):
    """Return (ok, index, message)."""
    if not rtl:
        return False, 0, "RTL log has no commits"
    # Skip Spike's boot ROM: align on the RTL's first PC.
    start = next((i for i, e in enumerate(spike) if e.pc == rtl[0].pc), None)
    if start is None:
        return False, 0, "RTL start PC 0x%08x never appears in the Spike log" % rtl[0].pc
    spike = spike[start:]

    n = min(len(spike), len(rtl))
    for i in range(n):
        s, r = spike[i], rtl[i]
        if s.kind != r.kind:
            return False, i, "kind: spike=%s rtl=%s" % (s.kind, r.kind)
        if s.pc != r.pc:
            return False, i, "pc: spike=0x%08x rtl=0x%08x" % (s.pc, r.pc)
        if s.kind == "trap":
            if s.cause != r.cause:
                return False, i, "trap cause: spike=%s rtl=%s" % (s.cause, r.cause)
            if s.tval != r.tval:
                return False, i, "trap tval: spike=0x%08x rtl=0x%08x" % (s.tval, r.tval)
            continue
        if s.insn != r.insn:
            return False, i, "insn: spike=0x%08x rtl=0x%08x" % (s.insn, r.insn)
        if s.priv != r.priv:
            return False, i, "priv: spike=%d rtl=%d" % (s.priv, r.priv)
        if s.rd != r.rd:
            return False, i, "rd: spike=%s rtl=%s" % (s.rd, r.rd)
        if s.rd is not None and s.rdval != r.rdval and not is_counter_read(s.insn):
            return False, i, "x%d: spike=0x%08x rtl=0x%08x" % (s.rd, s.rdval, r.rdval)
        if s.mem_addr != r.mem_addr:
            return False, i, "mem addr: spike=%s rtl=%s" % (
                hex(s.mem_addr) if s.mem_addr is not None else None,
                hex(r.mem_addr) if r.mem_addr is not None else None)
        if s.mem_data != r.mem_data:
            return False, i, "mem data: spike=%s rtl=%s" % (
                hex(s.mem_data) if s.mem_data is not None else None,
                hex(r.mem_data) if r.mem_data is not None else None)
        if compare_csr:
            for num in set(s.csrs) & set(r.csrs):
                if s.csrs[num] != r.csrs[num]:
                    return False, i, "csr 0x%03x: spike=0x%08x rtl=0x%08x" % (
                        num, s.csrs[num], r.csrs[num])
    if len(spike) != len(rtl):
        longer = "spike" if len(spike) > len(rtl) else "rtl"
        return True, n, "matched %d events; %s has %d extra" % (
            n, longer, abs(len(spike) - len(rtl)))
    return True, n, "matched %d events" % n


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("spike_log")
    ap.add_argument("rtl_log")
    ap.add_argument("--csr", action="store_true", help="also compare CSR write values")
    ap.add_argument("--context", type=int, default=8, help="lines of context on mismatch")
    args = ap.parse_args()

    with open(args.spike_log) as f:
        spike = parse_spike(f)
    with open(args.rtl_log) as f:
        rtl = parse_rtl(f)

    ok, idx, msg = compare(spike, rtl, args.csr)
    if ok:
        print("MATCH: " + msg)
        return 0

    start = next((i for i, e in enumerate(spike) if rtl and e.pc == rtl[0].pc), 0)
    spike = spike[start:]
    print("MISMATCH at event %d: %s" % (idx, msg))
    lo = max(0, idx - args.context)
    hi = idx + 2
    print("--- spike")
    for e in spike[lo:hi]:
        print(("> " if e is spike[idx] and idx < len(spike) else "  ") + str(e))
    print("--- rtl")
    for e in rtl[lo:hi]:
        print(("> " if e is rtl[idx] and idx < len(rtl) else "  ") + str(e))
    return 1


if __name__ == "__main__":
    sys.exit(main())
