# Usage: python3 -I argemu.py APP.bin BASEHEX objdump.txt functions.tsv TARGET[,TARGET...] [NARGS]
# For every bl to TARGET, emulates a few preceding Thumb instructions (movs/mov.w/movw/movt/ldr pc-literal/adds/lsls/mov reg/
# add rX,pc) to recover constant r0..r3 arguments. Prints call site, containing function, args (hex or '?').
import re, sys, struct, bisect
binf, base, dump, ftsv = sys.argv[1], int(sys.argv[2], 16), sys.argv[3], sys.argv[4]
targets = [int(t, 16) for t in sys.argv[5].split(',')]
nargs = int(sys.argv[6]) if len(sys.argv) > 6 else 4
data = open(binf, 'rb').read()
def rd32(a):
    o = a - base
    return struct.unpack('<I', data[o:o + 4])[0] if 0 <= o <= len(data) - 4 else None
funcs = sorted((int(l.split('\t')[0], 16), l.split('\t')[1]) for l in open(ftsv))
fa = [f[0] for f in funcs]
def fof(a):
    i = bisect.bisect_right(fa, a) - 1
    return '%s' % (funcs[i][1]) if i >= 0 else '?'
lines = []
for l in open(dump):
    m = re.match(r'\s*([0-9a-f]+):\t([0-9a-f ]+?)\s*\t(\S+)\s*(.*)', l)
    if m: lines.append((int(m.group(1), 16), m.group(3), m.group(4)))
def emu(idx, fstart):
    regs = {}
    start = idx
    while start > 0 and idx - start < 24 and lines[start - 1][0] >= fstart:
        op = lines[start - 1][1]
        if op in ('b', 'b.n', 'b.w', 'pop', 'bx') or op.startswith('ldmia'): break
        start -= 1
    for a, op, args in lines[start:idx]:
        args = args.split('@')[0].strip(); args = args.split(';')[0].strip()
        op = op.replace('.w', '').replace('.n', '')
        m = re.match(r'(r\d+|ip|lr), #(-?\d+)$', args)
        if op in ('movs', 'mov', 'movw') and m: regs[m.group(1)] = int(m.group(2)) & 0xffffffff; continue
        if op == 'mvn' and m: regs[m.group(1)] = (~int(m.group(2))) & 0xffffffff; continue
        if op == 'movt' and m and m.group(1) in regs: regs[m.group(1)] = (regs[m.group(1)] & 0xffff) | (int(m.group(2)) << 16); continue
        m = re.match(r'(r\d+|ip), \[pc, #(\d+)\]', args)
        if op == 'ldr' and m:
            lit = ((a + 4) & ~3) + int(m.group(2)); v = rd32(lit)
            if v is not None: regs[m.group(1)] = v
            else: regs.pop(m.group(1), None)
            continue
        m = re.match(r'(r\d+), pc, #(\d+)$', args)
        if op in ('add', 'adr', 'addw') and m: regs[m.group(1)] = ((a + 4) & ~3) + int(m.group(2)); continue
        m = re.match(r'(r\d+), (r\d+), #(\d+)$', args)
        if m and m.group(2) in regs:
            v = regs[m.group(2)]; k = int(m.group(3))
            if op in ('lsls', 'lsl'): regs[m.group(1)] = (v << k) & 0xffffffff; continue
            if op in ('adds', 'add'): regs[m.group(1)] = (v + k) & 0xffffffff; continue
            if op in ('subs', 'sub'): regs[m.group(1)] = (v - k) & 0xffffffff; continue
            if op in ('orr',): regs[m.group(1)] = v | k; continue
        m = re.match(r'(r\d+), #(\d+)$', args)
        if op in ('adds', 'add') and m and m.group(1) in regs: regs[m.group(1)] = (regs[m.group(1)] + int(m.group(2))) & 0xffffffff; continue
        if op in ('subs', 'sub') and m and m.group(1) in regs: regs[m.group(1)] = (regs[m.group(1)] - int(m.group(2))) & 0xffffffff; continue
        m = re.match(r'(r\d+), (r\d+)$', args)
        if op in ('mov', 'movs') and m:
            if m.group(2) in regs: regs[m.group(1)] = regs[m.group(2)]
            else: regs.pop(m.group(1), None)
            continue
        if op in ('bl', 'blx'):
            for r in ('r0', 'r1', 'r2', 'r3', 'ip'): regs.pop(r, None)
            continue
        m = re.match(r'(r\d+)', args)
        if m and op not in ('str', 'strb', 'strh', 'cmp', 'cmn', 'push', 'tst', 'stmia', 'stmdb', 'strd') and not op.startswith('b') and not op.startswith('it'):
            regs.pop(m.group(1), None)
    return regs
for i, (a, op, args) in enumerate(lines):
    if op in ('bl', 'bl.w'):
        mt = re.match(r'(0x)?([0-9a-f]+)', args)
        if not mt: continue
        t = int(mt.group(2), 16)
        if t in targets:
            fi = bisect.bisect_right(fa, a) - 1
            r = emu(i, fa[fi] if fi >= 0 else 0)
            print('%08x %-14s %08x %s' % (a, fof(a), t, ' '.join(('%x' % r['r%d' % k]) if 'r%d' % k in r else '?' for k in range(nargs))))
