#!/bin/sh
# Check the RVT pipeline trace (encoder PIPE=1, doc/pipeline_trace.md):
# the STALL / retire stream decoded by tools/rvt_decode.py must reproduce
# the core's per-cycle KANATA_TRACE .pipe log and the commit log, and the
# TIME cycle counts must agree with the STALL runs.
#
# Usage: tools/run_rvt_pipe_check.sh <veryl-test-filter> [outdir]
set -eu

if [ "$#" -lt 1 ]; then
    echo "Usage: $0 <test-filter> [outdir]" >&2
    exit 2
fi
FILTER=$1
OUTDIR=${2:-build/rvt_pipe}
mkdir -p "$OUTDIR"
OUTDIR=$(cd "$OUTDIR" && pwd)

[ -f local.mk ] && . ./local.mk
VERYL=${VERYL:-$HOME/.cargo/bin/veryl}
BACKUP=$(mktemp Veryl.toml.bak.XXXXXX)
cp Veryl.toml "$BACKUP"
trap 'mv -f "$BACKUP" Veryl.toml' EXIT INT TERM
OUTDIR="$OUTDIR" python3 - <<'PY'
import os, re
with open("Veryl.toml") as f:
    body = f.read()
new = ('[test.verilator]\n'
       'compile_args = ["+define+COMMIT_TRACE+RVT_DUMP+RVT_PIPE+KANATA_TRACE", "-Wno-PINMISSING", "-Wno-UNSIGNED"]\n'
       f'simulate_args = ["+kanata_log={os.environ["OUTDIR"]}/k.log"]\n')
body = re.sub(r"\[test\.verilator\].*?(?=\n\[|\Z)", new, body, count=1, flags=re.S)
with open("Veryl.toml", "w") as f:
    f.write(body)
PY

rm -f "$OUTDIR"/k.*.log "$OUTDIR"/k.*.log.pipe
ALL=$OUTDIR/all.log
"$VERYL" test -t "$FILTER" --verbose > "$ALL" 2>&1 || true
grep -E 'passed|failed' "$ALL" | tail -1

FAIL=0
for t in $(sed -n 's/.*Executing test (\(.*\)).*/\1/p' "$ALL"); do
    LOG=$OUTDIR/$t.log
    awk -v want="Executing test ($t)" '
        index($0, "Executing test (") { on = (index($0, want) > 0) }
        on && sub(/^\[DEBUG\]    Verilator : /, "") { print }' "$ALL" > "$LOG"
    grep -q '^RVT ' "$LOG" || continue
    PIPE=$(ls "$OUTDIR"/k.TOP.$t.*core.log.pipe 2>/dev/null | head -1)
    printf '%-36s ' "$t"
    if python3 tools/rvt_decode.py "$LOG" --compare "$LOG" ${PIPE:+--pipe-compare "$PIPE"} \
            --kanata "$OUTDIR/$t.kanata.log" > "$LOG.out" 2>"$LOG.err"; then
        tr '\n' ' ' < "$LOG.out"; echo
    else
        FAIL=1; cat "$LOG.out" "$LOG.err"
    fi
done
exit $FAIL
