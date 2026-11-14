#!/bin/sh
# Check the RVT CPU trace encoder against the commit trace (doc/cpu_trace.md).
#
# Usage: tools/run_rvt_check.sh <veryl-test-filter> [outdir] [noword]
#   e.g. tools/run_rvt_check.sh rv32mi_p_scall
#        tools/run_rvt_check.sh test_irq build/rvt noword
#
# Runs `veryl test -t <filter>` with +define+COMMIT_TRACE+RVT_DUMP (and
# RVT_NOWORD for the instruction-word-less mode) injected into a temporary
# Veryl.toml, then decodes the RVT entries with tools/rvt_decode.py and
# compares the reconstructed retire sequence with the commit log, test by
# test (the filter is a substring match, so `_slowbus` twins run too).
set -eu

if [ "$#" -lt 1 ]; then
    echo "Usage: $0 <test-filter> [outdir] [noword]" >&2
    exit 2
fi
FILTER=$1
OUTDIR=${2:-build/rvt}
DEFS="+define+COMMIT_TRACE+RVT_DUMP"
[ "${3:-}" = "noword" ] && DEFS="$DEFS+RVT_NOWORD"
mkdir -p "$OUTDIR"

[ -f local.mk ] && . ./local.mk
VERYL=${VERYL:-$HOME/.cargo/bin/veryl}
BACKUP=$(mktemp Veryl.toml.bak.XXXXXX)
cp Veryl.toml "$BACKUP"
trap 'mv -f "$BACKUP" Veryl.toml' EXIT
DEFS="$DEFS" python3 - <<'PY'
import os, re
with open("Veryl.toml") as f:
    body = f.read()
new = ('[test.verilator]\n'
       f'compile_args = ["{os.environ["DEFS"]}", "-Wno-PINMISSING", "-Wno-UNSIGNED"]\n')
body = re.sub(r"\[test\.verilator\].*?(?=\n\[|\Z)", new, body, count=1, flags=re.S)
with open("Veryl.toml", "w") as f:
    f.write(body)
PY

ALL=$OUTDIR/all.log
"$VERYL" test -t "$FILTER" --verbose > "$ALL" 2>&1 || true

# split per test and compare
FAIL=0
for t in $(sed -n 's/.*Executing test (\(.*\)).*/\1/p' "$ALL"); do
    LOG=$OUTDIR/$t.log
    awk -v want="Executing test ($t)" '
        index($0, "Executing test (") { on = (index($0, want) > 0) }
        on && sub(/^\[DEBUG\]    Verilator : /, "") { print }' "$ALL" > "$LOG"
    printf '%-40s ' "$t"
    if python3 tools/rvt_decode.py "$LOG" --compare "$LOG" 2>"$LOG.err"; then :; else
        FAIL=1; cat "$LOG.err"
    fi
done
exit $FAIL
