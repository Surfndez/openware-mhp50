# Usage: python3 -I ui_dump.py UI.bin [OUTDIR]
# Walks the MHP50 UI image (header: magic A5A55A5A, version, length; then records [u16 reclen][u16 tag][BMP file]),
# prints each record (offset, flash address, tag, size, bpp, compression) and, with OUTDIR, writes each image as PNG.
import sys, struct, zlib, os
d = open(sys.argv[1], 'rb').read(); out = sys.argv[2] if len(sys.argv) > 2 else None
magic, ver, ln = struct.unpack('<3I', d[:12])
print(f'magic {magic:08x} version {ver} length {ln:#x} records from 0xC')
def png(path, w, h, rows):
    raw = b''.join(b'\x00' + r for r in rows)
    def ch(t, b): return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + ch(b'IDAT', zlib.compress(raw)) + ch(b'IEND', b''))
o = 0xC; n = 0; total = 0
while o < ln - 4:
    rl, tag = struct.unpack('<HH', d[o:o + 4])
    bm = d[o + 4:o + 6]
    if rl == 0 or bm != b'BM': print(f'stop at {o:#x}: reclen {rl:#x} sig {bm}'); break
    bfsize, = struct.unpack('<I', d[o + 6:o + 10]); off, = struct.unpack('<I', d[o + 14:o + 18])
    hs, w, h, planes, bpp, comp = struct.unpack('<IiiHHI', d[o + 18:o + 38])
    n += 1; total += rl
    print(f'#{n:2d} off {o:#07x} addr {0x08054000 + o:#010x} reclen {rl:#06x} tag {tag:#06x} bmp size {bfsize:#06x} {w}x{h} bpp {bpp} comp {comp} pixoff {off}')
    if out and bpp == 16:
        H = abs(h); stride = (w * 2 + 3) & ~3; rows = []
        for y in range(H):
            sy = H - 1 - y if h > 0 else y
            r = d[o + 4 + off + sy * stride:o + 4 + off + sy * stride + w * 2]; px = bytearray()
            for (v,) in struct.iter_unpack('<H', r): px += bytes(((v >> 11 & 31) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31))
            rows.append(bytes(px))
        png(os.path.join(out, f'ui_{n:02d}_{w}x{H}.png'), w, H, rows)
    o += rl
print(f'{n} records, {total:#x} bytes, end offset {o:#x}; trailer {d[o:o+8].hex()}')
