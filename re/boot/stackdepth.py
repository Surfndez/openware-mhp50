# Usage: python3 -I stackdepth.py FUNC_HEX [FUNC_HEX ...]
# Static worst-case stack use of a bootloader function and its callees: prologue push/stmdb register count x4 plus
# 'sub sp' immediates found in the first 8 instructions, summed along the deepest path of the Ghidra call graph
# (out/functions.tsv). Indirect calls (blx rN) are not followed.
import re, sys, os
here = os.path.dirname(os.path.abspath(__file__))
ins = []
for l in open(os.path.join(here, 'out/objdump.txt')):
    m = re.match(r'\s*([0-9a-f]+):\t[0-9a-f ]+\s*\t(\S+)\s*(.*)', l)
    if m: ins.append((int(m.group(1), 16), m.group(2), m.group(3)))
idx = {a: i for i, (a, _, _) in enumerate(ins)}
calls = {}
for l in open(os.path.join(here, 'out/functions.tsv')):
    f = l.rstrip('\n').split('\t')
    calls[int(f[0], 16)] = [int(x, 16) for x in f[4].split()] if len(f) > 4 and f[4].strip() else []
def frame(a):
    i = idx.get(a); size = 0
    if i is None: return 0
    for a2, op, args in ins[i:i + 8]:
        if op.startswith('push') or (op.startswith('stmdb') and args.startswith('sp!')):
            regs = re.search(r'\{(.*)\}', args).group(1).split(',')
            n = 0
            for r in regs:
                r = r.strip()
                if '-' in r: x, y = r.split('-'); n += int(y[1:]) - int(x[1:]) + 1
                else: n += 1
            size += 4 * n
        m = re.match(r'sp, (?:sp, )?#(\d+)', args)
        if op.startswith('sub') and m: size += int(m.group(1))
    return size
memo = {}
def depth(a, seen=()):
    if a in memo: return memo[a]
    best = (0, [])
    for c in calls.get(a, []):
        if c in seen or c == a: continue
        d = depth(c, seen + (a,))
        if d[0] > best[0]: best = d
    r = (frame(a) + best[0], [a] + best[1]); memo[a] = r; return r
for f in sys.argv[1:]:
    d, path = depth(int(f, 16))
    print(f'{f}: {d} bytes; path ' + ' -> '.join(f'{p:08x}({frame(p)})' for p in path))
