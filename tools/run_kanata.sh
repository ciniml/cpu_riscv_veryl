#!/bin/sh
# Run a single riscv-test (or any test) with Kanata pipeline trace enabled.
#
# Usage: run_kanata.sh <test-substring> <output-log-path>
#
# Temporarily injects [test.verilator] compile_args / simulate_args into
# Veryl.toml so the simulation defines KANATA_TRACE and writes to the given
# absolute log path. Veryl.toml is restored on exit.
set -eu

if [ "$#" -ne 2 ]; then
    echo "Usage: $0 <test-substring> <output-log-path>" >&2
    exit 1
fi
TEST=$1
LOG=$2

# Make sure the log path is absolute — verilator runs in /tmp/... which
# would otherwise discard the file when veryl test cleans up.
case $LOG in
    /*) ;;
    *)  LOG="$(pwd)/$LOG" ;;
esac

BACKUP=$(mktemp Veryl.toml.bak.XXXXXX)
cp Veryl.toml "$BACKUP"
trap 'mv -f "$BACKUP" Veryl.toml; ./tools/gen_tb_riscv_isa.py >/dev/null' EXIT

# Replace any existing [test.verilator] block with our debug-mode one.
python3 - "$LOG" <<'PY'
import re, sys
log = sys.argv[1]
with open("Veryl.toml") as f:
    body = f.read()
new = (
    f"[test.verilator]\n"
    f"compile_args  = [\"+define+KANATA_TRACE\", \"-Wno-PINMISSING\"]\n"
    f"simulate_args = [\"+kanata_log={log}\"]\n"
)
# Match [test.verilator] up to the next [section] or end of file
if re.search(r"^\[test\.verilator\]", body, re.M):
    body = re.sub(r"^\[test\.verilator\][\s\S]*?(?=^\[|\Z)", new + "\n", body, count=1, flags=re.M)
else:
    body = re.sub(r"^\[test\]", new + "\n[test]", body, count=1, flags=re.M)
with open("Veryl.toml", "w") as f:
    f.write(body)
PY

./tools/gen_tb_riscv_isa.py --only "$TEST"
~/.cargo/bin/veryl test

echo
echo "Kanata log written to: $LOG"
echo "  Open with onikiri2 (Tools/Konata) or its viewers."
