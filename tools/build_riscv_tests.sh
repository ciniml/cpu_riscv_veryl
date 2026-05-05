#!/bin/sh
# Build riscv-tests rv32ui-p-* programs into $readmemh-compatible hex files.
#
# Output: test/data/riscv-tests/rv32ui-p-<name>.hex
set -eu

RISCV=${RISCV:-$HOME/riscv64-unknown-elf-gcc}
PREFIX=${PREFIX:-$RISCV/bin/riscv64-unknown-elf-}
RT=${RT:-$HOME/repos/seccamp_riscv_cpu/external/riscv-tests}

ENVDIR=$RT/env/p
MACDIR=$RT/isa/macros/scalar
OUTDIR=test/data/riscv-tests

# Skip list (per category). Names are matched against the .S basename.
# rv32ui-p-fence_i tests self-modifying code with FENCE.I; this core has no
# instruction cache so FENCE.I is effectively a NOP. The test passes as long
# as the decoder doesn't trap on the FENCE.I encoding.
SKIP_RV32UI=""
# rv32mi:
#   ma_addr / lh-misaligned / lw-misaligned / sh-misaligned / sw-misaligned
#                — require misaligned data-access trap support
#   shamt       — RV64-specific (shift-amount upper bits)
#
# Temporarily excluded (TODO: re-enable once the corresponding M-mode trap
# features are implemented in core.veryl):
#   illegal     — unsupported-opcode → illegal-instruction trap
#   ma_fetch    — instruction-address-misaligned trap
#   mcsr        — M-mode read-only CSRs (mvendorid / marchid / mimpid / mhartid)
#   sbreak      — EBREAK → breakpoint trap
SKIP_RV32MI="ma_addr lh-misaligned lw-misaligned sh-misaligned sw-misaligned shamt \
             illegal ma_fetch mcsr sbreak"

mkdir -p "$OUTDIR"

CFLAGS="-march=rv32i -mabi=ilp32 -static -mcmodel=medany \
        -fvisibility=hidden -nostdlib -nostartfiles \
        -I$ENVDIR -I$MACDIR -T$ENVDIR/link.ld"

# build_one <category> <name>  →  $OUTDIR/<category>-p-<name>.hex
build_one() {
    cat=$1
    name=$2
    src="$RT/isa/$cat/$name.S"
    out="$OUTDIR/$cat-p-$name"
    "${PREFIX}gcc" $CFLAGS "$src" -o "$out.elf"
    "${PREFIX}objcopy" -O binary --gap-fill 0 --pad-to 0x80002000 \
        "$out.elf" "$out.bin"
    od -An -tx4 -w4 -v "$out.bin" | sed 's/^ *//' > "$out.hex"
    rm -f "$out.elf" "$out.bin"
}

# build_category <category> <skip_list>
build_category() {
    cat=$1
    skip_list=$2
    n=0
    for src in "$RT/isa/$cat"/*.S; do
        name=$(basename "$src" .S)
        skip=0
        for s in $skip_list; do
            if [ "$name" = "$s" ]; then skip=1; break; fi
        done
        if [ $skip -eq 1 ]; then
            echo "SKIP $cat-p-$name"
            continue
        fi
        build_one "$cat" "$name"
        n=$((n+1))
    done
    echo "  $cat: $n tests"
}

echo "Building riscv-tests into $OUTDIR/"
build_category rv32ui "$SKIP_RV32UI"
build_category rv32mi "$SKIP_RV32MI"
