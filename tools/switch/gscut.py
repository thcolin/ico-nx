#!/usr/bin/env python3
"""gscut.py <dump> <index> <field> <output> [full=4]

A capture that stops at one field and draws in a few seconds. The last `full` fields are complete.
Before them only the state is left: the last upload to each rectangle of video memory, in order, then
the last value of each register. A picture the game draws once and keeps for more than `full` fields is
therefore missing."""
import struct, sys

TRANSFER = (0x50, 0x51, 0x52, 0x53)


def ad(pairs):
    tag = struct.pack('<QQ', len(pairs) | 1 << 15 | 1 << 60, 0xE)
    return tag + b''.join(struct.pack('<QQ', v, a) for a, v in pairs)


def packet(data):
    return b'\0' + struct.pack('<BI', 1, len(data)) + data


def main():
    dump, index, frame, out = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
    full = int(sys.argv[5]) if len(sys.argv) > 5 else 4
    ends = memoryview(open(index, 'rb').read()).cast('Q')
    start = ends[frame - full - 1] if frame > full else 0
    regs, uploads, order, priv = {}, {}, 0, None
    f = open(dump, 'rb')
    pos = 0
    while pos < start:
        kind = f.read(1)[0]
        if kind:
            n = {1: 1, 2: 4, 3: 8192}[kind]
            body = f.read(n)
            if kind == 3:
                priv = body
            pos += 1 + n
            continue
        path, n = struct.unpack('<BI', f.read(5))
        pos += 6 + n
        if path == 0:
            f.seek(n, 1)
            continue
        data = f.read(n)
        p = 0
        while p + 16 <= n:
            lo, hi = struct.unpack_from('<QQ', data, p)
            p += 16
            loops, flg, nreg = lo & 0x7FFF, lo >> 58 & 3, (lo >> 60) or 16
            if flg >= 2:
                size = loops * 16
                if regs.get(0x53) == 0 and size:
                    key = (regs.get(0x50, 0) >> 32, regs.get(0x51, 0) >> 32, regs.get(0x52))
                    order += 1
                    head = [(r, regs.get(r, 0)) for r in TRANSFER]
                    # One transfer can come in several tags: the rest is appended to the start.
                    if key in uploads and uploads[key][3] == regs['transfer']:
                        uploads[key][2].append(data[p:p + size])
                    else:
                        uploads[key] = [order, head, [data[p:p + size]], regs['transfer']]
                p += size
            elif flg == 1:
                p += (loops * nreg + 1) // 2 * 16
            elif loops:
                if nreg == 1 and hi & 15 == 0xE:
                    for v, a in struct.iter_unpack('<QQ', data[p:p + loops * 16]):
                        regs[a & 0xFF] = v
                        if a & 0xFF == 0x53:
                            regs['transfer'] = regs.get('transfer', 0) + 1
                else:
                    names = [hi >> 4 * i & 15 for i in range(nreg)]
                    if 0xE in names:
                        for i in range(loops * nreg):
                            if names[i % nreg] == 0xE:
                                v, a = struct.unpack_from('<QQ', data, p + i * 16)
                                regs[a & 0xFF] = v
                                if a & 0xFF == 0x53:
                                    regs['transfer'] = regs.get('transfer', 0) + 1
                p += loops * nreg * 16
    o = open(out, 'wb')
    for _, head, chunks, _ in sorted(uploads.values(), key=lambda u: u[0]):
        o.write(packet(ad(head)))
        for c in chunks:
            o.write(packet(struct.pack('<QQ', len(c) // 16 | 1 << 15 | 2 << 58, 0) + c))
    keep = [(a, v) for a, v in regs.items()
            if a != 'transfer' and a not in TRANSFER and a not in (0x00, 0x05, 0x0D, 0x60, 0x61, 0x62) and not 0x01 <= a <= 0x05]
    if keep:
        o.write(packet(ad(keep)))
    f.seek(start)
    left = ends[frame - 1] - start
    while left:
        b = f.read(min(left, 1 << 22))
        o.write(b)
        left -= len(b)
    print(f'{len(uploads)} uploads kept, {o.tell() >> 20} MiB')


main()
