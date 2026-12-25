#!/usr/bin/env python3
"""gsindex.py <dump> <index>: writes where each field of a GS capture ends (one u64 per vsync) and
prints the volume per field. `head -c <position> dump` gives the capture stopped at that field."""
import struct, sys
from array import array

f = open(sys.argv[1], 'rb')
ends, sizes, cur, pos = array('Q'), [], [0, 0, 0, 0], 0
while True:
    tag = f.read(1)
    if not tag:
        break
    if tag == b'\0':
        path, n = struct.unpack('<BI', f.read(5))
        cur[path & 3] += n
        f.seek(n, 1)
        pos += 6 + n
    elif tag == b'\1':
        f.read(1)
        pos += 2
        ends.append(pos)
        sizes.append(cur)
        cur = [0, 0, 0, 0]
    elif tag == b'\2':
        f.read(4)
        pos += 5
    elif tag == b'\3':
        f.seek(8192, 1)
        pos += 8193
    else:
        sys.exit(f'unknown packet {tag!r} at {pos}')
open(sys.argv[2], 'wb').write(ends.tobytes())
print(len(ends), 'fields')
for i in range(0, len(sizes), 100):
    b = sizes[i:i + 100]
    print(i, [sum(x[p] for x in b) // len(b) // 1024 for p in range(3)], 'KiB per field, paths 1 2 3')
