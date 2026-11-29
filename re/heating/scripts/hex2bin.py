#!/usr/bin/env python3
"""Intel HEX -> flat binary. Usage: hex2bin.py OUT.bin BASE_HEX IN1.hex [IN2.hex ...]
Fills gaps with 0xFF, prints segments."""
import sys
out, base = sys.argv[1], int(sys.argv[2], 16)
mem = {}
for fn in sys.argv[3:]:
    ext = 0
    segs = []
    for line in open(fn):
        line = line.strip()
        if not line.startswith(':'): continue
        b = bytes.fromhex(line[1:])
        n, addr, typ = b[0], (b[1] << 8) | b[2], b[3]
        data = b[4:4+n]
        assert (sum(b) & 0xff) == 0, line
        if typ == 0:
            a = ext + addr
            for i, x in enumerate(data): mem[a+i] = x
            if segs and segs[-1][1] == a: segs[-1][1] = a + n
            else: segs.append([a, a + n])
        elif typ == 4: ext = ((data[0] << 8) | data[1]) << 16
        elif typ == 2: ext = ((data[0] << 8) | data[1]) << 4
        elif typ == 5: print(fn, 'start', hex(int.from_bytes(data, 'big')))
    for s, e in segs: print(fn, 'seg %08x-%08x %d' % (s, e, e - s))
hi = max(mem) + 1
buf = bytearray(b'\xff' * (hi - base))
for a, x in mem.items(): buf[a - base] = x
open(out, 'wb').write(buf)
print('wrote', out, hex(base), hex(hi), len(buf))
