#!/bin/sh
# Run tools/run_cosim.sh over every riscv-tests ELF and summarise.
set -u
# Tests whose control flow legitimately differs from Spike because of
# implementation-defined behaviour (see doc/iss_cosim.md):
#   breakpoint — Spike implements hardware triggers (tdata1 accepts the
#                match), the RTL hardwires tselect/tdata* to 0 and the
#                test takes its "unsupported" branch.
#   ma_fetch   — Spike lets software clear misa.C; the RTL keeps it
#                read-only, so test 8 branches differently.
KNOWN_DIVERGENT="rv32mi-p-breakpoint rv32mi-p-ma_fetch"
pass=0; fail=0; skip=0; failed=""
for elf in test/data/riscv-tests/*.elf; do
    t=$(basename "$elf" .elf)
    case " $KNOWN_DIVERGENT " in
        *" $t "*) skip=$((skip+1)); echo "skip $t (known implementation-defined divergence)"; continue ;;
    esac
    log=$(./tools/run_cosim.sh "$t" 2>&1); rc=$?
    out=$(printf '%s\n' "$log" | grep -m1 "^MATCH\|^MISMATCH" || printf '%s\n' "$log" | tail -1)
    if [ "$rc" -eq 0 ]; then
        pass=$((pass+1)); echo "ok   $t: $out"
    else
        fail=$((fail+1)); failed="$failed $t"; echo "FAIL $t: $out"
    fi
done
echo "cosim: $pass matched, $fail mismatched, $skip skipped$failed"
[ "$fail" -eq 0 ]
