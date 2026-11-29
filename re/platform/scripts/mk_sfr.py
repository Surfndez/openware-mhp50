# Usage: python3 -I mk_sfr.py ch32f20x.h OUT.csv
# Builds addr,name,size,comment labels for CH32F20x peripherals from typedef structs + *_BASE defines in the WCH EVT header.
import re, sys
src = open(sys.argv[1], encoding='utf-8', errors='replace').read()
src_nc = re.sub(r'/\*.*?\*/', '', src, flags=re.S)
src_nc = re.sub(r'//[^\n]*', '', src_nc)
sizes = {'uint8_t': 1, 'uint16_t': 2, 'uint32_t': 4, 'int8_t': 1, 'int16_t': 2, 'int32_t': 4}
structs = {}
for m in re.finditer(r'typedef\s+struct\s*\{(.*?)\}\s*(\w+)\s*;', src_nc, re.S):
    body, name = m.group(1), m.group(2)
    fields = []; off = 0; ok = True
    for fl in body.split(';'):
        fl = fl.strip()
        if not fl: continue
        fm = re.match(r'(?:__IO|__I|__O|volatile|const|\s)*\s*(\w+)\s+(\w+)\s*(?:\[\s*(\w+)\s*\])?$', fl)
        if not fm: ok = False; break
        t, fn, arr = fm.groups()
        if t not in sizes:
            if t in structs:
                ssz = structs[t][1]; n = int(arr, 0) if arr else 1
                for k in range(n):
                    for (o2, n2, s2) in structs[t][0]:
                        fields.append((off + k * ssz + o2, f'{fn}{k if arr else ""}_{n2}', s2))
                off += ssz * n; continue
            ok = False; break
        sz = sizes[t]
        off = (off + sz - 1) // sz * sz
        n = int(arr, 0) if arr else 1
        for k in range(n):
            nm = fn if not arr else f'{fn}{k}'
            if not fn.upper().startswith('RESERVED'): fields.append((off + k * sz, nm, sz))
        off += sz * n
    structs[name] = (fields, off)
defs = {}
for m in re.finditer(r'#define\s+(\w+)\s+\(\(uint32_t\)\s*(0x[0-9A-Fa-f]+)\)', src_nc): defs[m.group(1)] = int(m.group(2), 16)
for _ in range(5):
    for m in re.finditer(r'#define\s+(\w+_BASE)\s+\((\w+)\s*(?:\+\s*(0x[0-9A-Fa-f]+))?\)', src_nc):
        n, b, o = m.groups()
        if b in defs: defs[n] = defs[b] + (int(o, 16) if o else 0)
out = {}
for m in re.finditer(r'#define\s+(\w+)\s+\(\((\w+)\s*\*\)\s*(\w+)\)', src_nc):
    inst, t, base = m.groups()
    if t not in structs or base not in defs: continue
    if inst in ('TKey1', 'TKey2', 'USBHSH', 'USBFSH', 'DMA2_EXTEN'): continue
    for (o, fn, sz) in structs[t][0]:
        out.setdefault(defs[base] + o, (f'{inst}_{fn}', sz))
with open(sys.argv[2], 'w') as f:
    for a in sorted(out): f.write(f'{a:08X},{out[a][0]},{out[a][1]},\n')
print(len(out), 'labels;', 'structs parsed:', len(structs))
