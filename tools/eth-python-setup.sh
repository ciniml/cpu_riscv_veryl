#!/bin/bash
# One-time setup so tools/ethload.py / tools/ethtest.py can open raw sockets
# without sudo: make a private copy of the Python interpreter and give it
# CAP_NET_RAW (file capabilities apply to the binary, not to scripts).
#   tools/eth-python-setup.sh        # prints the one sudo command to run
set -e
DST="$HOME/.local/bin/eth-python"
SRC="$(readlink -f "$(command -v python3)")"
mkdir -p "$(dirname "$DST")"
cp -f "$SRC" "$DST"
echo "copied $SRC -> $DST"
echo "now run once:  sudo setcap cap_net_raw+ep $DST"
echo "then:          tools/ethload IFACE sim/linux/sd.img   /   tools/ethtest IFACE -n 2000"
