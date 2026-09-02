#!/bin/sh
# Run tools/run_cosim.sh over every riscv-tests ELF and summarise.
set -u
pass=0; fail=0; failed=""
for elf in test/data/riscv-tests/*.elf; do
    t=$(basename "$elf" .elf)
    if out=$(./tools/run_cosim.sh "$t" 2>&1 | tail -1); then
        pass=$((pass+1)); echo "ok   $t: $out"
    else
        fail=$((fail+1)); failed="$failed $t"; echo "FAIL $t: $out"
    fi
done
echo "cosim: $pass matched, $fail mismatched$failed"
[ "$fail" -eq 0 ]
