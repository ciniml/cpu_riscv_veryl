#!/bin/sh
# Build riscv-tests rv32ui-p-* programs into $readmemh-compatible hex files.
#
# Output: test/data/riscv-tests/rv32ui-p-<name>.hex
set -eu

RISCV=${RISCV:-$HOME/riscv64-unknown-elf-gcc}
PREFIX=${PREFIX:-$RISCV/bin/riscv64-unknown-elf-}
RT=${RT:-$HOME/repos/seccamp_riscv_cpu/external/riscv-tests}

SRCDIR=$RT/isa/rv32ui
ENVDIR=$RT/env/p
MACDIR=$RT/isa/macros/scalar
OUTDIR=test/data/riscv-tests

# Skip list — instructions / features not supported by the core
SKIP="fence_i ma_data"

mkdir -p "$OUTDIR"

CFLAGS="-march=rv32i -mabi=ilp32 -static -mcmodel=medany \
        -fvisibility=hidden -nostdlib -nostartfiles \
        -I$ENVDIR -I$MACDIR -T$ENVDIR/link.ld"

count=0
for src in "$SRCDIR"/*.S; do
    name=$(basename "$src" .S)
    skip=0
    for s in $SKIP; do
        if [ "$name" = "$s" ]; then skip=1; break; fi
    done
    if [ $skip -eq 1 ]; then
        echo "SKIP rv32ui-p-$name"
        continue
    fi

    out="$OUTDIR/rv32ui-p-$name"
    "${PREFIX}gcc" $CFLAGS "$src" -o "$out.elf"
    "${PREFIX}objcopy" -O binary --gap-fill 0 --pad-to 0x80002000 \
        "$out.elf" "$out.bin"
    od -An -tx4 -w4 -v "$out.bin" | sed 's/^ *//' > "$out.hex"
    rm -f "$out.elf" "$out.bin"
    count=$((count+1))
done

echo "Built $count tests into $OUTDIR/"
