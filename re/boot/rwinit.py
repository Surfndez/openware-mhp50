# Usage: python3 -I rwinit.py BOOT.bin OUT_sram.bin
# Builds the bootloader's SRAM image (0x20000000..+0x10000) from its Keil scatter-load table at 0x0800C72C:
# handler 0x08000155 = LZ __decompress, 0x080001B1 = zero-init. Prints each region.
import sys, struct
B = 0x08000000; TBL = 0x0800C72C; TBL_END = 0x0800C74C
d = open(sys.argv[1], 'rb').read()
ram = bytearray(0x10000)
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
for a in range(TBL, TBL_END, 16):
    src, dst, ln, fn = struct.unpack('<4I', d[a - B:a - B + 16])
    if fn & ~1 == 0x08000154:
        out, end = lz(src - B, ln)
        ram[dst - 0x20000000:dst - 0x20000000 + ln] = out
        print(f'{a:08x}: lz   {src:08x} -> {dst:08x} len {ln:#x}, source ends {B + end:08x}')
    elif fn & ~1 == 0x080001B0:
        print(f'{a:08x}: zero {dst:08x} len {ln:#x} (to {dst + ln:08x})')
    else:
        print(f'{a:08x}: unknown handler {fn:08x}')
assert len(ram) == 0x10000
open(sys.argv[2], 'wb').write(bytes(ram))
