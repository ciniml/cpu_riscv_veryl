#!/usr/bin/env python3
"""Send a program image to the riscv-veryl bootrom via UART.

Protocol (see eda/cpu_riscv_veryl/src/sw/bootrom.c):
    PC → MCU: b"LOAD"
    MCU → PC: "READY\r\n"
    PC → MCU: <4-byte LE length> <length bytes>
    MCU → PC: "OK\r\n"  (then jumps to 0x1000)
              "ERR\r\n" (length == 0 or > 4 KiB)

The program image is written verbatim starting at address 0x1000, so it
must already be linked for that base. A typical objcopy command:

    riscv64-unknown-elf-objcopy -O binary prog.elf prog.bin

Usage:
    ./uart_load.py /dev/ttyUSB1 prog.bin
    ./uart_load.py --baud 115200 -v /dev/ttyUSB1 prog.bin
"""

from __future__ import annotations

import argparse
import struct
import sys
import time

import serial  # pyserial


USER_LOAD_SIZE = 0x1000  # 4 KiB — must match bootrom.c

# How long to wait after opening the port before draining. The Tang Nano 9K's
# USB-UART bridge can inject a transient on the RX line when the host opens
# the port; a longer settle gives the bootrom's RX FIFO time to absorb it
# (and gives any tail-end of the boot banner time to land in the host).
SETTLE_S = 0.3


def open_quiet(port: str, baud: int, timeout: float) -> serial.Serial:
    """Open the serial port without pulsing DTR/RTS.

    Some USB-UART bridges drive DTR/RTS low on open by default, which on
    boards that route those lines to a reset pin (or that simply couple
    them onto adjacent traces) injects a transient into the FPGA's UART
    RX. Holding DTR/RTS deasserted across `open()` avoids that.
    """
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = timeout
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def drain(ser: serial.Serial, window_s: float = 0.2) -> bytes:
    """Read everything sitting in the RX buffer, plus anything that
    arrives during a short trailing quiet window."""
    buf = b""
    deadline = time.time() + window_s
    while time.time() < deadline:
        n = ser.in_waiting
        if n:
            buf += ser.read(n)
            deadline = time.time() + window_s   # extend on activity
        else:
            time.sleep(0.01)
    return buf


def wait_for(ser: serial.Serial, marker: bytes, timeout: float, verbose: bool) -> bytes:
    """Read until `marker` appears in the cumulative buffer or timeout."""
    rx = b""
    deadline = time.time() + timeout
    while time.time() < deadline:
        n = ser.in_waiting
        if n:
            chunk = ser.read(n)
            rx += chunk
            if verbose:
                sys.stderr.write(f"  rx: {chunk!r}\n")
            if marker in rx:
                return rx
        else:
            time.sleep(0.005)
    return rx


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", help="Serial device, e.g. /dev/ttyUSB1")
    ap.add_argument("image", help="Raw binary image, linked for 0x1000")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--timeout", type=float, default=3.0,
                    help="Seconds to wait for READY/OK responses")
    ap.add_argument("-v", "--verbose", action="store_true",
                    help="Print every received chunk for debugging")
    args = ap.parse_args()

    with open(args.image, "rb") as f:
        payload = f.read()

    if not payload:
        print("error: image is empty", file=sys.stderr)
        return 1
    if len(payload) > USER_LOAD_SIZE:
        print(f"error: image is {len(payload)} bytes, max is {USER_LOAD_SIZE}",
              file=sys.stderr)
        return 1

    with open_quiet(args.port, args.baud, args.timeout) as ser:
        # Let the line settle, then drain the boot banner / any transient
        # bytes from when the host opened the port.
        time.sleep(SETTLE_S)
        pre = drain(ser)
        if args.verbose and pre:
            sys.stderr.write(f"drained before send: {pre!r}\n")

        # Trigger download mode. Retry the LOAD -> READY handshake: the
        # bootrom may not have reached its UART loader yet (the DDR3 build
        # tries an SD boot first), and a stray byte on the line can leave
        # the bootrom's 4-byte magic matcher partway through a match. Each
        # attempt drains anything pending and prefixes a newline so a
        # mismatching byte resets the matcher to a known state before the
        # fresh "LOAD" — then we resend and wait again.
        got_ready = False
        rx = b""
        deadline = time.time() + args.timeout
        attempt = 0
        while time.time() < deadline:
            attempt += 1
            drain(ser, window_s=0.05)
            if args.verbose:
                sys.stderr.write(f"sending '\\nLOAD' (attempt {attempt})\n")
            ser.write(b"\nLOAD")
            ser.flush()
            rx = wait_for(ser, b"READY\r\n", 0.5, args.verbose)
            if b"READY\r\n" in rx:
                got_ready = True
                break
        if not got_ready:
            sys.stderr.write(f"error: no READY after {attempt} attempts\n  received: {rx!r}\n")
            return 1

        # Send length + payload.
        if args.verbose:
            sys.stderr.write(f"sending {len(payload)} bytes\n")
        ser.write(struct.pack("<I", len(payload)))
        ser.write(payload)
        ser.flush()

        ack = wait_for(ser, b"\r\n", args.timeout, args.verbose)
        if b"OK" not in ack:
            sys.stderr.write(f"error: load failed\n  received: {ack!r}\n")
            return 1

        print(f"loaded {len(payload)} bytes, jumped to 0x1000")
    return 0


if __name__ == "__main__":
    sys.exit(main())
