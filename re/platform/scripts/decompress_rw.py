# Usage: python3 -I decompress_rw.py APP.bin BASEHEX SCATTER_TABLE_HEX OUT_sram.bin [RAMSIZE_HEX]
# Walks the Keil scatter-load table (src,dst,len,handler x16 bytes), LZ-decompresses (__decompress1) or copies RW
# regions into a SRAM image (0x20000000..+RAMSIZE), leaves ZI as zeros. Prints each region.
import sys, struct
d = open(sys.argv[1], 'rb').read(); B = int(sys.argv[2], 16); t = int(sys.argv[3], 16)
ram = bytearray(int(sys.argv[5], 16) if len(sys.argv) > 5 else 0x10000)
def lz(s, size):
    out = bytearray()
    while len(out) < size:
        tok = d[s]; s += 1
        lit = tok & 7
        if lit == 0: lit = d[s]; s += 1
        ln = tok >> 4
        if ln == 0: ln = d[s]; s += 1
        for _ in range(lit - 1): out.append(d[s]); s += 1
        if tok & 8 == 0: out += bytes(ln)
        else:
            off = d[s]; s += 1; p = len(out) - off
            for _ in range(ln + 2): out.append(out[p]); p += 1
    return bytes(out[:size]), s
# table end = second literal after table start pointer in __scatterload; we read until src looks invalid
a = t
while True:
    src, dst, ln, fn = struct.unpack('<4I', d[a - B:a - B + 16])
    if not (0x20000000 <= dst < 0x20020000): break
    if src == a + 16 + 16 or True:
        pass
    if B <= src < B + len(d) and src != dst:
        # try decompress; if region is plain copy the caller handler tells us; we detect by consumption
        try:
            out, end = lz(src - B, ln)
            kind = 'lz'
        except IndexError:
            out = d[src - B:src - B + ln]; end = src - B + ln; kind = 'copy'
        ram[dst - 0x20000000:dst - 0x20000000 + ln] = out
        print(f'{a:08x}: {kind} {src:08x}->{dst:08x} len {ln:#x} handler {fn:08x} src consumed to {B + end:08x}')
    else:
        print(f'{a:08x}: zero {dst:08x} len {ln:#x} handler {fn:08x}')
    a += 16
open(sys.argv[4], 'wb').write(bytes(ram))
