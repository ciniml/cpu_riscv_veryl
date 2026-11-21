#!/bin/sh
# Check the pipeline-trace reasons (o_trace.why, doc/pipeline_trace.md)
# against the core's own Kanata log.
#
# Usage: tools/run_pipe_check.sh <veryl-test-filter> [outdir]
#   e.g. tools/run_pipe_check.sh rv32um_p_div
#
# Runs `veryl test -t <filter>` with +define+KANATA_TRACE injected into a
# temporary Veryl.toml; the core writes <outdir>/k.<instance>.log and a
# per-cycle .pipe companion, and tools/pipe_recon.py rebuilds the D/X/M
# entry cycle of every instruction from the .pipe alone and compares.
set -eu

if [ "$#" -lt 1 ]; then
    echo "Usage: $0 <test-filter> [outdir]" >&2
    exit 2
fi
FILTER=$1
OUTDIR=${2:-build/pipe}
mkdir -p "$OUTDIR"
OUTDIR=$(cd "$OUTDIR" && pwd)

[ -f local.mk ] && . ./local.mk
VERYL=${VERYL:-$HOME/.cargo/bin/veryl}
BACKUP=$(mktemp Veryl.toml.bak.XXXXXX)
cp Veryl.toml "$BACKUP"
trap 'mv -f "$BACKUP" Veryl.toml' EXIT
OUTDIR="$OUTDIR" python3 - <<'PY'
import os, re
with open("Veryl.toml") as f:
    body = f.read()
new = ('[test.verilator]\n'
       'compile_args = ["+define+KANATA_TRACE", "-Wno-PINMISSING", "-Wno-UNSIGNED"]\n'
       f'simulate_args = ["+kanata_log={os.environ["OUTDIR"]}/k.log"]\n')
body = re.sub(r"\[test\.verilator\].*?(?=\n\[|\Z)", new, body, count=1, flags=re.S)
with open("Veryl.toml", "w") as f:
    f.write(body)
PY

rm -f "$OUTDIR"/k.*.log "$OUTDIR"/k.*.log.pipe
"$VERYL" test -t "$FILTER" --verbose > "$OUTDIR/all.log" 2>&1 || true
grep -E 'passed|failed' "$OUTDIR/all.log" | tail -1

FAIL=0
for k in "$OUTDIR"/k.*.log; do
    [ -f "$k" ] || { echo "no Kanata logs (see $OUTDIR/all.log)"; exit 1; }
    python3 tools/pipe_recon.py "$k" || FAIL=1
done
exit $FAIL
