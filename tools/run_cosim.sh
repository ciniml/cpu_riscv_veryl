#!/bin/sh
# Run one riscv-tests program on both Spike and the RTL and diff the
# commit traces (see tools/cosim_compare.py and doc/iss_cosim.md).
#
# Usage: tools/run_cosim.sh <test-name> [outdir]
#   <test-name> is the riscv-tests basename, e.g. rv32ui-p-add or
#   rv32mi-p-scall (the ELF must exist in test/data/riscv-tests/ —
#   `make riscv-tests-build` keeps them).
#
# Spike lives at $SPIKE (default ~/opt/spike/bin/spike; override in
# local.mk). The RTL trace is produced by `veryl test` with the
# COMMIT_TRACE define injected into a temporary Veryl.toml, which is
# restored on exit.
set -eu

if [ "$#" -lt 1 ]; then
    echo "Usage: $0 <test-name> [outdir]" >&2
    exit 2
fi
TEST=$1
OUTDIR=${2:-build/cosim}
mkdir -p "$OUTDIR"

[ -f local.mk ] && . ./local.mk
SPIKE=${SPIKE:-$HOME/opt/spike/bin/spike}
ELF=test/data/riscv-tests/$TEST.elf
[ -f "$ELF" ] || { echo "missing $ELF (run: make riscv-tests-build)" >&2; exit 2; }

SPIKE_LOG=$OUTDIR/$TEST.spike.log
RTL_LOG=$OUTDIR/$TEST.rtl.log

# ---- reference ----
# Memory must cover the test image (linked at 0x8000_0000, padded to 32 KiB)
# and the tohost word; Spike stops on its own when tohost is written.
"$SPIKE" --isa=rv32imac_zicsr_zifencei_zicntr --priv=msu --pmpregions=0 \
    -m0x80000000:0x10000 -l --log-commits --log="$SPIKE_LOG" "$ELF" \
    > /dev/null 2>&1 || true

# ---- RTL ----
VERYL=${VERYL:-$HOME/.cargo/bin/veryl}
MODNAME=$(echo "$TEST" | tr '-' '_')
BACKUP=$(mktemp Veryl.toml.bak.XXXXXX)
cp Veryl.toml "$BACKUP"
trap 'mv -f "$BACKUP" Veryl.toml' EXIT
python3 - <<'PY'
import re
with open("Veryl.toml") as f:
    body = f.read()
new = ('[test.verilator]\n'
       'compile_args = ["+define+COMMIT_TRACE", "-Wno-PINMISSING", "-Wno-UNSIGNED"]\n')
body = re.sub(r"\[test\.verilator\].*?(?=\n\[|\Z)", new, body, count=1, flags=re.S)
with open("Veryl.toml", "w") as f:
    f.write(body)
PY
# `-t` is a substring filter, so the `_slowbus` twin runs too; keep only
# the trace between our test's "Executing test" marker and the next one.
"$VERYL" test -t "$MODNAME" --verbose 2>&1 \
    | awk -v want="Executing test ($MODNAME)" '
        index($0, "Executing test (") { on = (index($0, want) > 0) }
        on && sub(/^\[DEBUG\]    Verilator : (core   0:)/, "core   0:") { print }
      ' > "$RTL_LOG"

# ---- compare ----
python3 tools/cosim_compare.py "$SPIKE_LOG" "$RTL_LOG"
