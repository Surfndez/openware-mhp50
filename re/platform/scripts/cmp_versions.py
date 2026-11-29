# Usage: python3 -I cmp_versions.py A.bin B.bin [C.bin] — all based at 0x08010000.
# Prints vector table SP/Reset per file, scatter-load table location (via __scatterload literal), image end,
# and the 32-bit words at identical offsets in the first 0x200 bytes that are equal across all files.
import sys, struct
B = 0x08010000
fs = [(f, open(f, 'rb').read()) for f in sys.argv[1:]]
for f, d in fs:
    sp, rst = struct.unpack('<II', d[:8])
    nvec = 0
    while nvec < 128 and (struct.unpack('<I', d[nvec*4:nvec*4+4])[0] in (0,) or 0x08010000 <= struct.unpack('<I', d[nvec*4:nvec*4+4])[0] < 0x08080000 or nvec == 0): nvec += 1
    print(f'{f.split("/")[-1]}: len {len(d):#x} end {B+len(d):#010x} SP {sp:#010x} Reset {rst:#010x} vectors~{nvec} word@0x118 {struct.unpack("<I", d[0x118:0x11c])[0]:08x}')
same = []
for o in range(0, 0x200, 4):
    ws = {struct.unpack('<I', d[o:o+4])[0] for f, d in fs}
    if len(ws) == 1: same.append((o, ws.pop()))
print('equal words in first 0x200:', ' '.join(f'{B+o:#x}={w:08x}' for o, w in same))
