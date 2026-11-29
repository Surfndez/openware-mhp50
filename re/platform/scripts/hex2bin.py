# Usage: python3 -I hex2bin.py IN.hex OUTDIR
# Parses Intel HEX (types 00,01,02,04,05), prints segments, record stats, writes contiguous segment bins.
import sys, os
fn, out = sys.argv[1], sys.argv[2]
mem = {}
base = 0; start = None; types = {}; nrec = 0; lens = {}; bad = 0; eol = set()
raw = open(fn, 'rb').read()
for ln in raw.split(b'\n'):
    if ln.endswith(b'\r'): eol.add('crlf'); ln = ln[:-1]
    elif ln: eol.add('lf')
    if not ln: continue
    assert ln[:1] == b':', ln[:20]
    b = bytes.fromhex(ln[1:].decode())
    n, a, t = b[0], (b[1] << 8) | b[2], b[3]
    d = b[4:4 + n]
    if (sum(b) & 0xff) != 0: bad += 1
    nrec += 1; types[t] = types.get(t, 0) + 1; lens[n] = lens.get(n, 0) + 1
    if t == 0:
        for i, x in enumerate(d): mem[base + a + i] = x
    elif t == 4: base = ((d[0] << 8) | d[1]) << 16
    elif t == 2: base = ((d[0] << 8) | d[1]) << 4
    elif t == 5: start = int.from_bytes(d, 'big')
    elif t == 1: break
addrs = sorted(mem)
segs = []
s = addrs[0]; p = s
for a in addrs[1:]:
    if a != p + 1: segs.append((s, p + 1)); s = a
    p = a
segs.append((s, p + 1))
name = os.path.splitext(os.path.basename(fn))[0]
print(f'{fn}: records={nrec} types={types} reclens={lens} badsum={bad} eol={eol} start={start and hex(start)}')
for s, e in segs:
    print(f'  seg {s:08x}-{e:08x} len={e - s}')
lo, hi = addrs[0], addrs[-1] + 1
img = bytearray(b'\xff' * (hi - lo))
for a, x in mem.items(): img[a - lo] = x
open(os.path.join(out, f'{name}_{lo:08x}.bin'), 'wb').write(img)
print(f'  wrote {name}_{lo:08x}.bin {lo:08x}-{hi:08x}')
