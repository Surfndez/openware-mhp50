#!/usr/bin/env python3
"""Dump the stock config table (id, name, default, min, max).
Usage: cfgtable.py APP.bin
V2.01/V3.02: 0x18-byte records (id, name[17], i16 def, min, max); V1.01: 0x17-byte records (id, name[16], ...)."""
import sys, struct
d = open(sys.argv[1], 'rb').read(); base = 0x08010000
i = d.find(b'T1_Temp  \x00')
for stride, nlen in ((0x18, 0x11), (0x17, 0x10)):
    a = i - 1
    rows = []
    while True:
        e = d[a:a+stride]
        if len(e) < stride or not (0x20 < e[1] < 0x7f) or e[0] > 0x40: break
        name = e[1:1+nlen].split(b'\x00')[0].decode('ascii', 'replace')
        if not name.isprintable() or len(name) < 3: break
        dv, mn, mx = struct.unpack('<hhh', e[1+nlen:1+nlen+6])
        rows.append((e[0], name.strip(), dv, mn, mx))
        a += stride
    if len(rows) > 10 and all(r[3] <= r[2] <= r[4] for r in rows):
        print('table at %08x, record %d bytes' % (base + i - 1, stride))
        print('id   name        default    min    max')
        for r in rows: print('0x%02x %-10s %7d %6d %6d' % r)
        break
