#!/usr/bin/env python3
"""Load an RVSD boot image (sim/linux/sd.img) into the Primer 20K over raw
Ethernet, for a board running user_ethload (see doc/ethernet.md).

    sudo tools/ethload.py IFACE sd.img [--window 4] [--chunk 1472]

Segments and the entry/a1 come from the RVSD superblock (tools/mksdimage.py).
DATA frames carry up to --chunk bytes and are acknowledged individually;
a sliding window with retransmit on timeout. END carries the CRC-32 of each
segment; the board verifies DDR3 and replies DONE, then jumps.
"""
import argparse, socket, struct, sys, time, zlib

ETHERTYPE = 0x88B5
MAGIC = b'RVLD'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('iface'); ap.add_argument('image')
    ap.add_argument('--dst', default='02:00:00:00:00:01')
    ap.add_argument('--window', type=int, default=4)
    ap.add_argument('--chunk', type=int, default=1472)
    ap.add_argument('--timeout', type=float, default=0.2)
    a = ap.parse_args()
    img = open(a.image, 'rb').read()
    hdr = img[:512]
    assert hdr[:4] == b'RVSD', 'not an RVSD image'
    nseg = struct.unpack_from('<H', hdr, 6)[0]
    entry, a1 = struct.unpack_from('<II', hdr, 8)
    segs = []
    for s in range(nseg):
        load, ln, start, flags = struct.unpack_from('<IIII', hdr, 16 + 16 * s)
        segs.append((load, img[start * 512:start * 512 + ln]))
    print(f'image: {len(segs)} segments, entry {entry:08x} a1 {a1:08x}: ' +
          ' '.join(f'[{l:08x}+{len(d)}]' for l, d in segs), flush=True)

    s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(ETHERTYPE))
    s.bind((a.iface, 0)); s.settimeout(a.timeout)
    src = s.getsockname()[4]
    dst = bytes(int(x, 16) for x in a.dst.split(':'))
    eth = dst + src + struct.pack('>H', ETHERTYPE) + MAGIC

    # all DATA chunks, in order
    chunks = []
    for load, data in segs:
        for off in range(0, len(data), a.chunk):
            chunks.append((load + off, data[off:off + a.chunk]))
    print(f'{len(chunks)} DATA frames of up to {a.chunk} bytes', flush=True)

    t0 = time.time()
    next_seq = 0; inflight = {}; acked = 0; resent = 0
    while acked < len(chunks):
        while len(inflight) < a.window and next_seq < len(chunks):
            addr, data = chunks[next_seq]
            f = eth + b'\x01' + struct.pack('<IIH', next_seq, addr, len(data)) + b'\0\0\0' + data
            s.send(f); inflight[next_seq] = (f, time.time()); next_seq += 1
        try:
            r = s.recv(2048)
        except socket.timeout:
            now = time.time()
            for k, (f, t) in list(inflight.items()):
                if now - t > a.timeout:
                    s.send(f); inflight[k] = (f, now); resent += 1
            continue
        if len(r) < 23 or r[12:14] != struct.pack('>H', ETHERTYPE) or r[14:18] != MAGIC or r[18] != 0x81:
            continue
        seq = struct.unpack_from('<I', r, 19)[0]
        if seq in inflight:
            del inflight[seq]; acked += 1
            if acked % 1000 == 0:
                done = sum(len(chunks[i][1]) for i in range(acked))
                print(f'  {acked}/{len(chunks)} ({done // 1024} KiB, {time.time() - t0:.1f}s, resent {resent})', flush=True)
    # END
    body = struct.pack('<IIB', entry, a1, len(segs)) + b''.join(
        struct.pack('<III', load, len(data), zlib.crc32(data) & 0xffffffff) for load, data in segs)
    end = eth + b'\x02' + body
    # The board verifies the CRC-32 of every segment over DDR3 before it
    # answers (several seconds for 16 MB), so wait generously per attempt.
    t_end = time.time()
    print('END sent, waiting for the board to verify the segments...', flush=True)
    for attempt in range(3):
        s.send(end)
        deadline = time.time() + 60.0
        r = None
        while time.time() < deadline:
            try:
                r = s.recv(2048)
            except socket.timeout:
                continue
            if len(r) >= 20 and r[14:18] == MAGIC and r[18] == 0x82:
                break
            r = None
        if r is None:
            continue
        if True:
            n = r[19]; oks = list(r[20:20 + n])
            dt = time.time() - t0
            total = sum(len(d) for _, d in segs)
            print(f'DONE: segments ok={oks}; transfer {t_end - t0:.1f}s ({total / (t_end - t0) / 1e6:.2f} MB/s, resent {resent}), verify {time.time() - t_end:.1f}s, total {dt:.1f}s', flush=True)
            sys.exit(0 if all(oks) else 2)
    print('no DONE reply', flush=True); sys.exit(1)


if __name__ == '__main__':
    main()
