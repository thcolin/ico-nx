#!/usr/bin/env python3
"""pcsample.py <elf> <samples> [n]: the n functions that cost the most."""
import bisect, collections, struct, subprocess, sys

elf, path = sys.argv[1:3]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
syms = []
for line in subprocess.run(['nm', '-C', elf], capture_output=True, text=True, check=True).stdout.splitlines():
    p = line.split(' ', 2)
    if len(p) == 3 and p[0] and p[1] in 'tTwW':
        syms.append((int(p[0], 16), p[2]))
syms.sort()
addrs = [a for a, _ in syms]
data = open(path, 'rb').read()
hist = collections.Counter()
for (pc,) in struct.iter_unpack('<Q', data):
    lib = pc >> 62 == 1
    pc &= (1 << 62) - 1
    i = bisect.bisect_right(addrs, pc) - 1
    name = syms[i][1] if 0 <= i and pc < addrs[-1] + 0x100000 else '(library)'
    hist['library, from ' + name if lib else name] += 1
total = sum(hist.values()) or 1
print(f'{total} samples')
for name, n in hist.most_common(top):
    print(f'{100 * n / total:6.2f} %  {name}')
