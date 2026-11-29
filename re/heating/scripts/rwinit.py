#!/usr/bin/env python3
"""Keil scatter-load: find region table via __main (0x08010118: ldr sp; bl __scatterload),
decompress RW (LZ-type 0x...d9a) and build a 64 KB SRAM image. Usage: rwinit.py APP.bin OUT_ram.bin"""
import sys, struct
d = open(sys.argv[1], 'rb').read(); base = 0x08010000
def u32(a): return struct.unpack('<I', d[a-base:a-base+4])[0]
def u16(a): return struct.unpack('<H', d[a-base:a-base+2])[0]
# decode bl at 0x0801011c
h, l = u16(0x0801011c), u16(0x0801011e)
s = (h >> 10) & 1; imm10 = h & 0x3ff; j1 = (l >> 13) & 1; j2 = (l >> 11) & 1; imm11 = l & 0x7ff
i1 = 1 ^ j1 ^ s; i2 = 1 ^ j2 ^ s
off = (s << 24) | (i1 << 23) | (i2 << 22) | (imm10 << 12) | (imm11 << 1)
if s: off -= 1 << 25
sl = 0x0801011c + 4 + off
# __scatterload: ldr r4,[pc,#x]; ldr r5,[pc,#y] ... table bounds are 2 words at end
# search literal pool: first two words after 'bl' back to __main
p = sl
while True:
    if u16(p) == 0xf7ff and (u16(p+2) & 0xf800) == 0xf800: break
    p += 2
t0, t1 = u32(p+4), u32(p+8)
if not (base <= t0 < base + len(d)):
    # old armlib __scatterload_rt2: offsets at 0x0801014c relative to it
    a = 0x0801014c; t0 = (a + u32(a)) & 0xffffffff; t1 = (a + u32(a+4)) & 0xffffffff
print('scatterload %08x table %08x-%08x' % (sl, t0, t1))
ram = bytearray(0x10000)
for e in range(t0, t1, 16):
    src, dst, size, fn = struct.unpack('<4I', d[e-base:e-base+16])
    print('  src %08x dst %08x size %x fn %08x' % (src, dst, size, fn))
    # fn type: decompressor if first insn is push {r4,r5,r6,lr}=b570 and ands #7 follows
    first = u16(fn & ~1)
    if src < base + len(d):
        out = bytearray(); s_ = src - base
        while len(out) < size:
            tok = d[s_]; s_ += 1
            lit = tok & 7
            if lit == 0: lit = d[s_]; s_ += 1
            ln = tok >> 4
            if ln == 0: ln = d[s_]; s_ += 1
            for _ in range(lit - 1): out.append(d[s_]); s_ += 1
            if tok & 8 == 0: out += bytes(ln)
            else:
                o = d[s_]; s_ += 1; q = len(out) - o
                for _ in range(ln + 2): out.append(out[q]); q += 1
        print('    decompressed, consumed %08x-%08x' % (src, base + s_))
        ram[dst-0x20000000:dst-0x20000000+size] = out[:size]
    else:
        print('    zero-init (fn first insn %04x)' % first)
open(sys.argv[2], 'wb').write(bytes(ram))
