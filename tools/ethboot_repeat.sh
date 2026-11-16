#!/bin/bash
# Repeated Ethernet boots for statistics (Tang Primer 20K), no sudo needed
# once tools/eth-python-setup.sh has been done.
#   tools/ethboot_repeat.sh IFACE IMAGE N [CAPTURE_SECS] [BITSTREAM] [BUSDEV]
# Each trial: flash the bitstream (SRAM), catch the bootrom's UART window
# with user_ethload, stream IMAGE with tools/ethload, capture the UART for
# CAPTURE_SECS, then append a line to ethboot_summary.txt:
#   trial i: load=<ok|fail> login=<0|1> signals=<n> kernel_time=<last printk s>
# Logs: ethboot_<i>.log (UART), ethboot_<i>.load (host loader output).
set -u
IFACE="$1"; IMAGE="$2"; N="${3:-3}"; CAP="${4:-120}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FS="${5:-$ROOT/eda/cpu_riscv_ddr3/build/tangprimer20k/impl/pnr/cpu_riscv_ddr3.fs}"
BUSDEV="${6:-3:51}"
PORT="${PORT:-/dev/ttyUSB4}"
OUT="${OUTDIR:-$ROOT/build/ethboot}"; mkdir -p "$OUT"
LOADER="${LOADER:-$ROOT/eda/cpu_riscv_ddr3/src/sw/user_ethload.bin}"
[ -f "$LOADER" ] || make -C "$ROOT/eda/cpu_riscv_ddr3" user_ethload >/dev/null
SUMMARY="$OUT/ethboot_summary.txt"
echo "# $(date '+%F %T') iface=$IFACE image=$(basename "$IMAGE") md5=$(md5sum "$IMAGE" | cut -c1-8) fs=$(md5sum "$FS" | cut -c1-8)" >> "$SUMMARY"
for i in $(seq 1 "$N"); do
  LOG="$OUT/ethboot_$i.log"
  fuser -k "$PORT" 2>/dev/null; sleep 1
  timeout 120 openFPGALoader --busdev-num "$BUSDEV" --board tangprimer20k --write-sram "$FS" >/dev/null 2>&1 || { echo "trial $i: FLASH_FAIL" >> "$SUMMARY"; continue; }
  # bootrom window: send LOAD once, then the loader program; keep capturing
  python3 - "$PORT" "$LOADER" "$LOG" <<'EOF' &
import serial, struct, sys, time
port, binp, logp = sys.argv[1:4]
p = serial.Serial(port, 115200, timeout=0.2); log = open(logp, 'wb', buffering=0)
data = open(binp, 'rb').read(); buf = b''
p.reset_input_buffer(); p.write(b'LOAD'); p.flush()
end = time.time() + 28
while time.time() < end:
    d = p.read(4096)
    if d: log.write(d); buf += d
    if b'READY' in buf: break
time.sleep(0.15); p.write(struct.pack('<I', len(data)) + data); p.flush()
end = time.time() + 1e9
while True:
    d = p.read(4096)
    if d: log.write(d)
EOF
  CAPPID=$!
  sleep 6                                   # loader up and waiting
  "$ROOT/tools/ethload" "$IFACE" "$IMAGE" > "$OUT/ethboot_$i.load" 2>&1
  lrc=$?
  sleep "$CAP"
  kill $CAPPID 2>/dev/null; wait $CAPPID 2>/dev/null
  login=$(grep -ac 'login:' "$LOG"); sig=$(tr -d '\r' < "$LOG" | grep -ac 'unhandled signal')
  kt=$(tr -d '\r' < "$LOG" | grep -aoE '^\[ *[0-9.]+\]' | tail -1 | tr -d '[] ')
  echo "trial $i: load=$([ $lrc -eq 0 ] && echo ok || echo fail) login=$login signals=$sig kernel_time=${kt:-?}" >> "$SUMMARY"
done
echo "ETHBOOT_DONE" >> "$SUMMARY"
tail -n $((N + 2)) "$SUMMARY"
