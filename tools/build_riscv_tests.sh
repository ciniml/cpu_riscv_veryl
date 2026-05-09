#!/bin/sh
# Build riscv-tests rv32ui-p-* programs into $readmemh-compatible hex files.
#
# Output: test/data/riscv-tests/rv32ui-p-<name>.hex
set -eu

# Per-machine overrides (project-root local.mk). The Makefile uses the
# same file via `-include`. We expect plain KEY=value syntax (see
# local.mk.example) so it sources cleanly into POSIX sh.
SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
LOCAL_MK="$SCRIPT_DIR/../local.mk"
if [ -f "$LOCAL_MK" ]; then
    # shellcheck disable=SC1090
    . "$LOCAL_MK"
fi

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
SKIP_RV32UC=""

mkdir -p "$OUTDIR"

# Default: rv32i. rv32uc category needs the C extension enabled so the
# assembler accepts compressed mnemonics.
CFLAGS_BASE="-mabi=ilp32 -static -mcmodel=medany \
        -fvisibility=hidden -nostdlib -nostartfiles \
        -I$ENVDIR -I$MACDIR -T$ENVDIR/link.ld"
CFLAGS_I="-march=rv32i  $CFLAGS_BASE"
CFLAGS_C="-march=rv32ic $CFLAGS_BASE"

# build_one <category> <name> <cflags>  →  $OUTDIR/<category>-p-<name>.hex
build_one() {
    cat=$1
    name=$2
    cflags=$3
    src="$RT/isa/$cat/$name.S"
    out="$OUTDIR/$cat-p-$name"
    "${PREFIX}gcc" $cflags "$src" -o "$out.elf"
    # Sidecar file with the tohost VMA so gen_tb_riscv_isa.py can wire
    # TOHOST_ADDR per-test (rv32ui tests place tohost at 0x80001000;
    # rv32uc-p-rvc grows .text.init enough that tohost lands at
    # 0x80003000).
    "${PREFIX}objdump" -h "$out.elf" \
        | awk '$2=="\\.tohost" || $2==".tohost" {print "0x"$4}' \
        > "$out.tohost"
    # Pad to 32 KB so the larger rv32uc-p-rvc image fits along with its
    # `.tohost` section at 0x80003000. Memory is 64 KB total in the
    # harness so this is comfortably under-sized.
    "${PREFIX}objcopy" -O binary --gap-fill 0 --pad-to 0x80008000 \
        "$out.elf" "$out.bin"
    od -An -tx4 -w4 -v "$out.bin" | sed 's/^ *//' > "$out.hex"
    rm -f "$out.elf" "$out.bin"
}

# build_category <category> <skip_list> <cflags>
build_category() {
    cat=$1
    skip_list=$2
    cflags=$3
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
        build_one "$cat" "$name" "$cflags"
        n=$((n+1))
    done
    echo "  $cat: $n tests"
}

echo "Building riscv-tests into $OUTDIR/"
build_category rv32ui "$SKIP_RV32UI" "$CFLAGS_I"
build_category rv32mi "$SKIP_RV32MI" "$CFLAGS_I"
build_category rv32uc "$SKIP_RV32UC" "$CFLAGS_C"
