# Usage: python3 -I ui_check.py UI.bin [UI.bin ...]
# Prints UI image header (magic, version, length, field3) and tests checksum candidates for the trailing u32.
import sys, struct, zlib, binascii
for fn in sys.argv[1:]:
    d = open(fn, 'rb').read()
    magic, ver, ln, f3 = struct.unpack('<4I', d[:16])
    tail = struct.unpack('<I', d[ln:ln + 4])[0] if ln + 4 <= len(d) else None
    print(f'{fn}: size {len(d):#x} magic {magic:08x} ver {ver} len {ln:#x} f3 {f3:#x} tail@len {tail and hex(tail)}')
    cands = {}
    for lo in (0, 4, 8, 12, 16):
        body = d[lo:ln]
        cands[f'crc32[{lo:#x}:len]'] = zlib.crc32(body)
        cands[f'sum8[{lo:#x}:len]'] = sum(body) & 0xffffffff
        cands[f'sum32[{lo:#x}:len]'] = sum(struct.unpack('<%dI' % (len(body) // 4), body[:len(body) // 4 * 4])) & 0xffffffff
        cands[f'xor32[{lo:#x}:len]'] = 0
        x = 0
        for (w,) in struct.iter_unpack('<I', body[:len(body) // 4 * 4]): x ^= w
        cands[f'xor32[{lo:#x}:len]'] = x
        cands[f'~crc32[{lo:#x}:len]'] = zlib.crc32(body) ^ 0xffffffff
        cands[f'sum16[{lo:#x}:len]'] = sum(struct.unpack('<%dH' % (len(body) // 2), body[:len(body) // 2 * 2])) & 0xffffffff
    for k, v in cands.items():
        if v == tail: print('   MATCH', k, hex(v))
    print('   (no match)' if tail not in cands.values() else '')

def crc32_mpeg2_words(b):
    # STM32/CH32 CRC unit: poly 0x04C11DB7, init 0xFFFFFFFF, 32-bit words fed MSB-first, no reflection, no final xor
    crc = 0xffffffff
    for (w,) in struct.iter_unpack('<I', b):
        crc ^= w
        for _ in range(32):
            crc = ((crc << 1) ^ 0x04C11DB7) & 0xffffffff if crc & 0x80000000 else (crc << 1) & 0xffffffff
    return crc
print('--- APP-side check (FUN_0801de00): magic A5A55A5A @0, len=@8 <= 0x1E000, end marker 5A5AA5A5 @len-4, CRC unit over len/4 words == u32 @len')
for fn in sys.argv[1:]:
    d = open(fn, 'rb').read()
    w0, ver, ln, f3 = struct.unpack('<4I', d[:16])
    if w0 != 0xA5A55A5A: print(fn, 'no UI header (old format)'); continue
    endm = struct.unpack('<I', d[ln - 4:ln])[0]
    c = crc32_mpeg2_words(d[:ln]); stored = struct.unpack('<I', d[ln:ln + 4])[0]
    print(f'{fn}: ver {ver} len {ln:#x} endmark {endm:08x} crc {c:08x} stored {stored:08x} {"OK" if c == stored else "MISMATCH"}')
