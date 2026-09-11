#!/bin/sh
# Copy the riscv-veryl EthMac driver into a Linux kernel tree and hook it
# into drivers/net/ethernet (idempotent). Then set CONFIG_RVETH=y in the
# kernel .config (CONFIG_MDIO_BITBANG is selected) and rebuild.
#   tools/kernel_add_rveth.sh <kernel-src-dir>
# e.g. tools/kernel_add_rveth.sh ~/work/rv32linux_sf/build/linux-5.15.43
set -e
KDIR="$1"; [ -d "$KDIR/drivers/net/ethernet" ] || { echo "usage: $0 <kernel-src-dir>"; exit 1; }
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$KDIR/drivers/net/ethernet/rveth"
cp "$ROOT"/sim/linux/drivers/rveth/rveth.c "$ROOT"/sim/linux/drivers/rveth/Kconfig "$ROOT"/sim/linux/drivers/rveth/Makefile "$KDIR/drivers/net/ethernet/rveth/"
grep -q 'ethernet/rveth/Kconfig' "$KDIR/drivers/net/ethernet/Kconfig" || \
    sed -i 's|^endif # ETHERNET|source "drivers/net/ethernet/rveth/Kconfig"\n\nendif # ETHERNET|' "$KDIR/drivers/net/ethernet/Kconfig"
grep -q 'CONFIG_RVETH' "$KDIR/drivers/net/ethernet/Makefile" || \
    echo 'obj-$(CONFIG_RVETH) += rveth/' >> "$KDIR/drivers/net/ethernet/Makefile"
if [ -f "$KDIR/.config" ]; then
    grep -q '^CONFIG_RVETH=y' "$KDIR/.config" || { sed -i '/CONFIG_RVETH/d' "$KDIR/.config"; echo 'CONFIG_RVETH=y' >> "$KDIR/.config"; }
    sed -i 's/^# CONFIG_MDIO_BITBANG is not set/CONFIG_MDIO_BITBANG=y/' "$KDIR/.config"
fi
echo "rveth installed into $KDIR (rebuild the kernel: e.g. make -C <buildroot> linux-rebuild opensbi-rebuild)"
