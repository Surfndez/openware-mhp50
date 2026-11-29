#!/usr/bin/env python3
"""Parse WCH ch32f20x.h (typedef structs + *_BASE + instance macros) into CSV addr,name,size.
Usage: sfr_csv.py ch32f20x.h > sfr.csv"""
import sys, re
src = open(sys.argv[1], encoding='utf-8', errors='replace').read()
src = re.sub(r'/\*.*?\*/', '', src, flags=re.S)
# union { u32 X_R32; struct { u16 X; u16 RESERVEDn; }; };  ->  u32 X
src = re.sub(r'union\s*\{\s*__IO\s+uint32_t\s+(\w+?)_R32\s*;\s*struct\s*\{\s*__IO\s+uint16_t\s+\w+\s*;\s*uint16_t\s+\w+\s*;\s*\}\s*;\s*\}\s*;', r'__IO uint32_t \1;', src)
sizes = {'uint32_t': 4, 'uint16_t': 2, 'uint8_t': 1, 'int32_t': 4, 'int16_t': 2}
structs = {}
for m in re.finditer(r'typedef\s+struct\s*\{(.*?)\}\s*(\w+)\s*;', src, re.S):
    body, name = m.group(1), m.group(2)
    off = 0; fields = []
    ok = True
    for fm in re.finditer(r'(?:__IO\s+|__I\s+|__O\s+|volatile\s+)?(uint32_t|uint16_t|uint8_t|int32_t|int16_t|\w+_TypeDef)\s+(\w+)\s*(?:\[\s*(\w+)\s*\])?\s*;', body):
        t, f, n = fm.group(1), fm.group(2), fm.group(3)
        if t in sizes: sz = sizes[t]
        elif t in structs: sz = structs[t][1]
        else: ok = False; break
        cnt = int(n, 0) if n and n.isdigit() or (n and n.startswith('0x')) else (1 if not n else None)
        if cnt is None: ok = False; break
        al = min(sz, 4)
        off = (off + al - 1) // al * al
        if not f.startswith('RESERVED') and t in sizes:
            for i in range(cnt):
                fields.append((off + i * sz, f + (str(i) if cnt > 1 else ''), sz))
        off += sz * cnt
    if ok: structs[name] = (fields, off)
base = {'PERIPH_BASE': 0x40000000}
for m in re.finditer(r'#define\s+(\w+_BASE)\s+\(\(uint32_t\)(0x[0-9A-Fa-f]+)\)', src): base[m.group(1)] = int(m.group(2), 16)
for _ in range(3):
    for m in re.finditer(r'#define\s+(\w+_BASE)\s+\((\w+)\s*\+\s*(0x[0-9A-Fa-f]+)\)', src):
        if m.group(2) in base: base[m.group(1)] = base[m.group(2)] + int(m.group(3), 16)
    for m in re.finditer(r'#define\s+(\w+_BASE)\s+\((\w+)\)', src):
        if m.group(2) in base: base[m.group(1)] = base[m.group(2)]
seen = set()
for m in re.finditer(r'#define\s+(\w+)\s+\(\((\w+)\s*\*\)\s*(\w+)\)', src):
    inst, typ, b = m.groups()
    if typ not in structs or b not in base: continue
    for off, f, sz in structs[typ][0]:
        a = base[b] + off
        key = (a, inst)
        if key in seen: continue
        seen.add(key)
        print('%08x,%s_%s,%d' % (a, inst, f, sz))
