#!/usr/bin/env python3
"""Install the trace demo on the Tang Primer 20K's Linux over its serial console.

    linux/push20k.py [--port /dev/ttyUSB1] [--start]

Builds nothing: copies linux/mark (make -C linux) and linux/demo.sh to /tmp as base64
lines (busybox base64 -d), checks the md5, and with --start (re)starts demo.sh in the
background. The 20K's root file system is an initramfs, so run it again after a reboot.
"""
import argparse
import base64
import hashlib
import os
import sys
import time

import serial

HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyUSB1")
    ap.add_argument("--start", action="store_true")
    a = ap.parse_args()
    p = serial.Serial(a.port, 115200, timeout=0.3)

    def send(line, wait=0.5, timeout=10.0):
        # one command at a time: wait for the shell prompt to come back (the console echoes
        # slowly; typing ahead drops characters)
        p.write(line.encode() + b"\r")
        t0, out = time.time(), b""
        while time.time() - t0 < timeout:
            out += p.read(4096)
            if out.rstrip().endswith(b"#") and time.time() - t0 >= wait:
                break
        return out.decode(errors="replace")

    send("")
    for name in ("mark", "demo.sh"):
        data = open(os.path.join(HERE, name), "rb").read()
        b64 = base64.b64encode(data).decode()
        send(f"rm -f /tmp/{name}.b64")
        for i in range(0, len(b64), 76):
            send(f"echo {b64[i:i + 76]} >> /tmp/{name}.b64", 0.0)
        out = send(f"base64 -d /tmp/{name}.b64 > /tmp/{name} && chmod +x /tmp/{name} && md5sum /tmp/{name}", 1.5)
        want = hashlib.md5(data).hexdigest()
        if want not in out:
            sys.exit(f"{name}: md5 mismatch\n{out}")
        print(f"{name}: {len(data)} bytes ok")
    if a.start:
        send("killall demo.sh 2>/dev/null; sleep 1")
        print(send("nohup /tmp/demo.sh >/dev/null 2>&1 & sleep 1; ps | grep -v grep | grep demo", 2)[-200:])


if __name__ == "__main__":
    main()
