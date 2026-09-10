#!/usr/bin/env python3
"""Ethernet echo test for the Primer 20K running user_ethecho.

Sends N random frames (random length 60..1518, random payload, sequence
number, EtherType 0x88B5) to the board's MAC through a raw socket and
verifies each echo byte-exactly (destination/source swapped). Reports
loss, round-trip time and throughput. Needs CAP_NET_RAW (run with sudo).

    sudo tools/ethtest.py IFACE [-n 2000] [--dst 02:00:00:00:00:01] [--window 8]

The board answers to any destination MAC (it swaps addresses), so --dst
can be anything but a broadcast; keep it locally administered.
"""
import argparse, os, random, socket, struct, sys, time

ETHERTYPE = 0x88B5


def mac_bytes(s):
    return bytes(int(x, 16) for x in s.split(':'))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('iface')
    ap.add_argument('-n', type=int, default=1000)
    ap.add_argument('--dst', default='02:00:00:00:00:01')
    ap.add_argument('--window', type=int, default=8, help='frames in flight')
    ap.add_argument('--min', type=int, default=60)
    ap.add_argument('--max', type=int, default=1518)
    ap.add_argument('--timeout', type=float, default=0.5)
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()
    rnd = random.Random(a.seed)
    s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(ETHERTYPE))
    s.bind((a.iface, 0))
    s.settimeout(a.timeout)
    src = s.getsockname()[4]
    dst = mac_bytes(a.dst)
    print(f'iface {a.iface} src {src.hex(":")} dst {a.dst} frames {a.n} window {a.window}', flush=True)

    inflight = {}   # seq -> (frame, t_send)
    sent = recv = lost = bad = 0
    rtts = []
    t0 = time.time()
    seq = 0
    total_bytes = 0

    def make(seq):
        ln = rnd.randint(a.min, a.max)
        payload = bytes(rnd.getrandbits(8) for _ in range(ln - 18))
        return dst + src + struct.pack('>H', ETHERTYPE) + struct.pack('>I', seq) + payload

    while recv + lost < a.n:
        while len(inflight) < a.window and seq < a.n:
            f = make(seq)
            s.send(f)
            inflight[seq] = (f, time.time())
            sent += 1; seq += 1
        try:
            r = s.recv(2048)
        except socket.timeout:
            now = time.time()
            for k in [k for k, (f, t) in inflight.items() if now - t > a.timeout]:
                lost += 1; del inflight[k]
                print(f'lost seq {k}', flush=True)
            continue
        if len(r) < 18 or r[12:14] != struct.pack('>H', ETHERTYPE):
            continue
        rseq = struct.unpack('>I', r[14:18])[0]
        if rseq not in inflight:
            continue
        f, t = inflight.pop(rseq)
        rtts.append(time.time() - t)
        expect = f[6:12] + f[0:6] + f[12:]
        # the board pads nothing (>= 60) and strips the FCS; the host kernel may pad short frames
        if r[:len(expect)] != expect or (len(r) > len(expect) and any(r[len(expect):])):
            bad += 1
            if bad <= 5:
                print(f'MISMATCH seq {rseq} len {len(f)} got {len(r)}', flush=True)
        else:
            recv += 1; total_bytes += len(f)
        if (recv + lost) % 200 == 0:
            print(f'  {recv + lost}/{a.n} ok={recv} lost={lost} bad={bad}', flush=True)
    dt = time.time() - t0
    rtts.sort()
    print(f'RESULT ok={recv} lost={lost} bad={bad} sent={sent} time={dt:.2f}s '
          f'goodput={total_bytes * 8 / dt / 1e6:.2f} Mb/s (echoed both ways) '
          f'rtt min/med/max={rtts[0]*1e3:.2f}/{rtts[len(rtts)//2]*1e3:.2f}/{rtts[-1]*1e3:.2f} ms' if rtts else 'RESULT no echoes',
          flush=True)
    sys.exit(0 if lost == 0 and bad == 0 else 1)


if __name__ == '__main__':
    main()
