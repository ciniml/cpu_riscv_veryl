#!/usr/bin/env python3
"""Load an RVSD boot image (sim/linux/sd.img) into the Primer 20K over
Ethernet, for a board running user_ethload (see doc/ethernet.md).

    tools/ethload.py IFACE sd.img              raw Ethernet (EtherType 0x88B5; needs CAP_NET_RAW
                                               or root: see tools/eth-python-setup.sh)
    tools/ethload.py --udp 192.168.37.2 sd.img UDP/IPv4 to the board's IP, port 7331 (plain
                                               socket, no privileges; the board answers ARP)
    tools/ethload.py --udp 192.168.37.255 sd.img
                                               subnet broadcast: works without knowing/setting
                                               the board IP (it replies from its own IP)

Segments and the entry/a1 come from the RVSD superblock (tools/mksdimage.py).
DATA messages carry up to --chunk bytes and are acknowledged individually;
a sliding window with retransmit on timeout. END carries the CRC-32 of each
segment; the board verifies DDR3 and replies DONE, then jumps.
"""
import argparse, socket, struct, sys, time, zlib

ETHERTYPE = 0x88B5
UDP_PORT = 7331
MAGIC = b'RVLD'


class RawTransport:
    """Raw Ethernet frames: MAGIC + type + body after the 14-byte header."""
    max_chunk = 1472

    def __init__(self, iface, dst, timeout):
        self.s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(ETHERTYPE))
        self.s.bind((iface, 0)); self.s.settimeout(timeout)
        src = self.s.getsockname()[4]
        dstb = bytes(int(x, 16) for x in dst.split(':'))
        self.hdr = dstb + src + struct.pack('>H', ETHERTYPE)

    def send(self, msg): self.s.send(self.hdr + msg)

    def recv(self):
        r = self.s.recv(2048)
        if len(r) < 19 or r[12:14] != struct.pack('>H', ETHERTYPE): return None
        return r[14:]


class UdpTransport:
    """UDP datagrams: MAGIC + type + body is the whole payload."""
    max_chunk = 1440            # 14 + 20 + 8 + 18 + 1440 = 1500 on the wire (minus FCS)

    def __init__(self, host, timeout, iface=None):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        if host.endswith('.255') or host == '255.255.255.255':
            self.s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        if iface:
            # force the interface (needs CAP_NET_RAW: run through tools/ethload).
            # Needed when the NIC's address has no connected route (e.g. an
            # address added with `noprefixroute`): otherwise the datagrams
            # leave through the default gateway. The unprivileged fix is
            # `sudo ip route add <subnet> dev <iface>` once.
            self.s.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, iface.encode())
        self.s.settimeout(timeout)
        self.dst = (host, UDP_PORT)

    def send(self, msg): self.s.sendto(msg, self.dst)

    def recv(self):
        r, _ = self.s.recvfrom(2048)
        return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('target', help='network interface (raw) or board IP (--udp)')
    ap.add_argument('image')
    ap.add_argument('--udp', action='store_true', help='UDP/IPv4 transport (target = board IP or broadcast)')
    ap.add_argument('--iface', default=None, help='UDP mode: bind to this interface (SO_BINDTODEVICE, needs CAP_NET_RAW)')
    ap.add_argument('--dst', default='02:00:00:00:00:01', help='raw mode: destination MAC')
    ap.add_argument('--window', type=int, default=4)
    ap.add_argument('--chunk', type=int, default=0, help='DATA payload bytes (default: transport maximum)')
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

    tr = UdpTransport(a.target, a.timeout, a.iface) if a.udp else RawTransport(a.target, a.dst, a.timeout)
    chunk = a.chunk or tr.max_chunk
    chunk -= chunk % 4

    # all DATA chunks, in order
    chunks = []
    for load, data in segs:
        for off in range(0, len(data), chunk):
            chunks.append((load + off, data[off:off + chunk]))
    print(f'{len(chunks)} DATA messages of up to {chunk} bytes over {"UDP" if a.udp else "raw Ethernet"}', flush=True)

    t0 = time.time()
    next_seq = 0; inflight = {}; acked = 0; resent = 0
    while acked < len(chunks):
        while len(inflight) < a.window and next_seq < len(chunks):
            addr, data = chunks[next_seq]
            m = MAGIC + b'\x01' + struct.pack('<IIH', next_seq, addr, len(data)) + b'\0\0\0' + data
            tr.send(m); inflight[next_seq] = (m, time.time()); next_seq += 1
        try:
            r = tr.recv()
        except socket.timeout:
            now = time.time()
            for k, (m, t) in list(inflight.items()):
                if now - t > a.timeout:
                    tr.send(m); inflight[k] = (m, now); resent += 1
            continue
        if r is None or len(r) < 9 or r[:4] != MAGIC or r[4] != 0x81:
            continue
        seq = struct.unpack_from('<I', r, 5)[0]
        if seq in inflight:
            del inflight[seq]; acked += 1
            if acked % 1000 == 0:
                done = sum(len(chunks[i][1]) for i in range(acked))
                print(f'  {acked}/{len(chunks)} ({done // 1024} KiB, {time.time() - t0:.1f}s, resent {resent})', flush=True)
    # END
    body = struct.pack('<IIB', entry, a1, len(segs)) + b''.join(
        struct.pack('<III', load, len(data), zlib.crc32(data) & 0xffffffff) for load, data in segs)
    end = MAGIC + b'\x02' + body
    # The board verifies the CRC-32 of every segment over DDR3 before it
    # answers (several seconds for 16 MB), so wait generously per attempt.
    t_end = time.time()
    print('END sent, waiting for the board to verify the segments...', flush=True)
    for attempt in range(3):
        tr.send(end)
        deadline = time.time() + 60.0
        r = None
        while time.time() < deadline:
            try:
                r = tr.recv()
            except socket.timeout:
                continue
            if r is not None and len(r) >= 6 and r[:4] == MAGIC and r[4] == 0x82:
                break
            r = None
        if r is None:
            continue
        n = r[5]; oks = list(r[6:6 + n])
        dt = time.time() - t0
        total = sum(len(d) for _, d in segs)
        print(f'DONE: segments ok={oks}; transfer {t_end - t0:.1f}s ({total / (t_end - t0) / 1e6:.2f} MB/s, resent {resent}), verify {time.time() - t_end:.1f}s, total {dt:.1f}s', flush=True)
        sys.exit(0 if all(oks) else 2)
    print('no DONE reply', flush=True); sys.exit(1)


if __name__ == '__main__':
    main()
