# Usage: python3 -I config_table.py APP.bin BASEHEX [TABLE_HEX=0803cd40] [COMMENTS_HEX=0803d028]
# Dumps the CONFIG.TXT key table (24 records x 24 B: u8 id, char name[17], i16 default, i16 min, i16 max)
# and the comment table (records of u8 id + char[40]); temperature keys are stored x10 (0.1 C).
import sys, struct
d = open(sys.argv[1], 'rb').read(); B = int(sys.argv[2], 16)
T = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0x0803cd40
C = int(sys.argv[4], 16) if len(sys.argv) > 4 else 0x0803d028
temp_ids = {0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x27, 0x29, 0x2b}
com = {}
for i in range(30):
    r = d[C - B + 41 * i:C - B + 41 * i + 41]
    if not r[1:2] == b'#': break
    com.setdefault(r[0], r[1:].split(b'\0')[0].decode())
print('idx  addr        id   key         default   min    max   (file units)  comment')
for i in range(24):
    a = T + 24 * i; r = d[a - B:a - B + 24]
    kid = r[0]; name = r[1:18].split(b'\0')[0].decode().strip()
    dv, mn, mx = struct.unpack('<hhh', r[18:24])
    k = 10 if kid in temp_ids else 1
    f = lambda v: f'{v / k:g}'
    skip = ' (not in file)' if kid == 0x20 else ''
    print(f'{i:2d}  {a:#010x}  {kid:#04x} {name:11s} {f(dv):>7s} {f(mn):>6s} {f(mx):>6s}  {"C x10" if k == 10 else "raw  "}  {com.get(kid, "")}{skip}')
