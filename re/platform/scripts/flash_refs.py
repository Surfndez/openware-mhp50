# Usage: python3 -I flash_refs.py APP.bin BASEHEX — lists aligned 32-bit literals pointing into flash 0x08000000..0x0807FFFF
# outside the APP image itself (bootloader, gap, UI, tail), with the containing literal address. Candidate pointers only.
import sys, struct
d = open(sys.argv[1], 'rb').read(); B = int(sys.argv[2], 16); E = B + len(d)
hits = {}
for i in range(0, len(d) - 3, 4):
    v = struct.unpack('<I', d[i:i + 4])[0]
    if 0x08000000 <= v < 0x08080000 and not (B <= v < E):
        hits.setdefault(v, []).append(B + i)
for v in sorted(hits):
    print(f'{v:#010x} x{len(hits[v])}: ' + ' '.join(f'{a:#x}' for a in hits[v][:6]))
