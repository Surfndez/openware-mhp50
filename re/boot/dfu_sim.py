# Usage: python3 -I dfu_sim.py FILE.hex [FILE.hex ...]
# Replays the stock MHP50 bootloader's HEX handling on each file, in order, against one simulated flash
# (0x08000000..0x0807FFFF, initially 0xFF): pass 1 = 0x08002CD0/0x08002C14/0x08002E52 (syntax, length, type, checksum,
# CRLF), pass 2 = 0x08002EFC/0x08002A28/0x08002D7C (256-byte buffer, flush rules, address window, 256-byte page
# read-modify-write 0x080033D6). Files are read in 4096-byte chunks like f_read in 0x08002EFC. Prints the result the
# loader would give (.rdy / .err and the internal code), records it dropped, compares the flash with a plain parse and
# counts 256-byte page erase+program operations (CH32F20x datasheet Table 4-18: 16 ms erase + 2 ms program, typical).
import sys
FLASH_BASE, FLASH_SIZE = 0x08000000, 0x80000
flash = bytearray(b'\xff' * FLASH_SIZE)
page_ops = [0]                                   # 256-byte erase+program operations of the current file
state = {'bufaddr': 0xFFFFFFFF, 'buflen': 0}       # 0x2000009C / 0x2000009A, kept across files (RW data)
def hx(s):
    try: return int(s, 16)
    except ValueError: return None
def lines_crlf(data):
    out, cur = [], bytearray()
    for b in data:
        cur.append(b)
        if len(cur) >= 2 and cur[-2:] == b'\r\n':
            out.append(bytes(cur)); cur = bytearray()
        elif len(cur) > 0x226: return out, 'line>0x226'
    return out, (bytes(cur) if cur else None)
def pass1(data):
    lines, tail = lines_crlf(data)
    if tail == 'line>0x226': return 2
    for ln in lines:
        s = ln.decode('latin1')
        if s[0] != ':': return 1
        n = hx(s[1:3]) or 0
        if len(s) != n * 2 + 13: return 2
        t = hx(s[7:9])
        if t is None or t > 5: return 4
        if t == 1: return 0
        sm = 0
        for i in range(1, n * 2 + 9, 2): sm = (sm + (hx(s[i:i + 2]) or 0)) & 0xff
        if (-sm) & 0xff != (hx(s[n * 2 + 9:n * 2 + 11]) or 0): return 6
        if s[n * 2 + 11:n * 2 + 13] != '\r\n': return 7
    return 1                                     # file ended without a type 01 record
def flash_write(addr, buf):                      # 0x080033D6: erase + program whole 256-byte pages, merging old bytes
    end = addr + len(buf)
    page = addr & ~0xff
    while page < end:
        old = bytearray(flash[page - FLASH_BASE:page - FLASH_BASE + 256])
        for a in range(max(addr, page), min(end, page + 256)): old[a - page] = buf[a - addr]
        flash[page - FLASH_BASE:page - FLASH_BASE + 256] = old
        page_ops[0] += 1
        page += 256
def pass2(data, log):
    st = state; ext = None; buf = bytearray(256); dropped = 0; written = 0
    lines, _ = lines_crlf(data)
    for ln in lines:
        s = ln.decode('latin1')
        t = hx(s[7:9])
        if t is None or t > 5: return 4, dropped
        n = hx(s[1:3]); a16 = hx(s[3:7])
        if t == 4: ext = hx(s[9:13]) << 16; continue
        if t == 1:
            if 1 <= st['buflen'] <= 256:
                a = (ext or 0) + st['bufaddr']
                if a >= 0x08010000 and a + st['buflen'] < 0x08072000: flash_write(a, bytes(buf[:st['buflen']]))
                else: log.append(f'EOF flush {a:#010x}+{st["buflen"]} outside window, silently skipped')
                st['buflen'] = 0; st['bufaddr'] = 0
            return 9, dropped
        if t != 0: continue
        dat = bytes.fromhex(s[9:9 + 2 * n])
        if n + st['buflen'] > 256:
            dropped += 1
            if dropped <= 3: log.append(f'record {(ext or 0) + a16:#010x} len {n} dropped (buffer {st["buflen"]} + {n} > 256)')
            continue
        buf[st['buflen']:st['buflen'] + n] = dat
        disc = False
        if st['bufaddr'] == 0xFFFFFFFF: st['buflen'] = n; st['bufaddr'] = a16
        elif a16 == st['bufaddr'] + st['buflen']: st['buflen'] += n
        else: disc = True
        L = st['buflen']
        aligned = L != 0 and ((st['bufaddr'] & 0xff) + L + (ext or 0)) & 0xff == 0
        if aligned or (disc and L != 0):
            a = (ext or 0) + st['bufaddr']
            if a < 0x08010000 or a + L >= 0x08072000:
                log.append(f'flush {a:#010x}+{L} outside 0x08010000..0x08071FFF -> code 10'); return 10, dropped
            flash_write(a, bytes(buf[:L]))
        if aligned or disc:
            st['bufaddr'] = a16 + n; st['buflen'] = 0
            if disc: st['bufaddr'] = a16; st['buflen'] = n; buf[:n] = dat
    return 12, dropped
def plain(data):
    mem = {}; ext = 0
    for ln in data.split(b'\n'):
        s = ln.strip().decode('latin1')
        if not s.startswith(':'): continue
        n = int(s[1:3], 16); a = int(s[3:7], 16); t = int(s[7:9], 16)
        if t == 0:
            for i in range(n): mem[ext + a + i] = int(s[9 + 2 * i:11 + 2 * i], 16)
        elif t == 4: ext = int(s[9:13], 16) << 16
        elif t == 1: break
    return mem
for path in sys.argv[1:]:
    data = open(path, 'rb').read()
    log = []
    page_ops[0] = 0
    r1 = pass1(data)
    if r1 != 0: res, code, dropped = '.err', f'pass1 {r1}', 0
    else:
        r2, dropped = pass2(data, log)
        res, code = ('.rdy', 'pass2 9') if r2 == 9 else ('.err', f'pass2 {r2}')
    mem = plain(data)
    bad = sum(1 for a, v in mem.items() if FLASH_BASE <= a < FLASH_BASE + FLASH_SIZE and flash[a - FLASH_BASE] != v)
    lo, hi = (min(mem), max(mem) + 1) if mem else (0, 0)
    print(f'{path.split("/")[-1]}: {len(data)} B text, data {lo:#010x}..{hi:#010x} ({len(mem)} B) -> {res} ({code}); '
          f'records dropped {dropped}; bytes not as in file {bad}; page erase+program ops {page_ops[0]} '
          f'(x 18 ms datasheet typ = {page_ops[0] * 0.018:.1f} s)')
    for l in log: print('   ', l)
