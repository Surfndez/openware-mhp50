# Usage: python3 -I idblock.py BOOT.bin UID.bin
# Re-implements the bootloader's obfuscated identity checks (0x0800391C id_check, 0x08001A6E/0x08001B06 service ops 0/1,
# 0x08005160 uid_key_check) on the dump: decodes the 38-byte block at 0x08002A00, checks its CRC, prints what ops 0/1
# return, the UID key at 0x0800FFF0, and the CRC32 table identity.
import sys, struct
B = 0x08000000
d = open(sys.argv[1], 'rb').read(); uid = open(sys.argv[2], 'rb').read()
def rd(a, n): return d[a - B:a - B + n]
def prime_below(n):            # 0x080018A4: largest odd prime < n
    r = 0
    for c in range(3, n, 2):
        if all(c % k for k in range(2, c // 2 + 1)): r = c
    return r
def xkey(k):                   # 0x08000EAE / 0x08000ED2: one XOR byte derived from a 16-bit key
    b = ((k << 21) & 0xffffffff) >> 24
    c = ((k << 19) & 0xffffffff) >> 24
    return (c & ~b & 0xff) ^ (k & 0xff) ^ b
def xor(buf, k): x = xkey(k); return bytes(v ^ x for v in buf)
tbl = [struct.unpack('<I', rd(0x0800BE3C + 4 * i, 4))[0] for i in range(256)]
def crc(buf):                  # 0x080008D4: table CRC32, init 0xFFFFFFFF, no final xor
    c = 0xffffffff
    for v in buf: c = tbl[(c ^ v) & 0xff] ^ (c >> 8)
    return c
def std(i):
    c = i
    for _ in range(8): c = (c >> 1) ^ (0xEDB88320 if c & 1 else 0)
    return c
print('CRC table at 0x0800BE3C equals the reflected 0xEDB88320 table:', tbl == [std(i) for i in range(256)])
p = {n: prime_below(n) for n in (0x14c, 0x23a, 0x1ae, 0x1d1, 0xf0, 0x214, 0x101, 0x17b, 0xec, 0x13b, 0xa1)}
src = (p[0x17b] << 13) ^ (p[0xec] << 10) ^ 0x82d2e00            # 0x08001850
uida = ((p[0x13b] << 17) ^ (p[0xa1] << 7) ^ 0x1d8db968) & 0xffffffff  # 0x08001870
K1 = (((p[0x14c] ^ 0xa3e6) & 0x3fff) << 2) & 0xffff
K2 = p[0x23a] ^ 0xc37a
K3 = p[0x1ae] ^ 0x76c6
KF = (p[0x1d1] - 0x22) & 0xffff
KCNT = ((p[0x101] << 1) ^ 0x9c72) & 0xffff
print(f'block address {src:#010x}, UID address {uida:#010x}')
print(f'keys: K1(block)={K1:#06x}->{xkey(K1):#04x} K2(block crc)={K2:#06x}->{xkey(K2):#04x} K3(chip crc)={K3:#06x}->{xkey(K3):#04x} '
      f'Kfield={KF:#06x}->{xkey(KF):#04x} K2c={(p[0xf0]<<3)&0xffff:#06x}->{xkey((p[0xf0]<<3)&0xffff):#04x} '
      f'K30={p[0x214]:#06x}->{xkey(p[0x214]):#04x} Kcnt={KCNT:#06x}->{xkey(KCNT):#04x}')
raw = rd(src, 0x26)
blk = xor(raw, K1)
crc_exp = struct.unpack('<I', xor(blk[0x22:0x26], K2))[0]
crc_got = crc(blk[:0x22])
print('block (decrypted K1):', blk.hex(' '))
print(f'block CRC stored {crc_exp:#010x} computed {crc_got:#010x} -> {"OK" if crc_exp == crc_got else "BAD"}')
k16 = struct.unpack('<I', xor(blk[0:4], KF))[0] & 0xffff
op0 = xor(blk[0x18:0x1d], k16); op1 = xor(blk[0x1d:0x22], k16)
print(f'field key k16 = {k16:#06x} -> xor byte {xkey(k16):#04x}')
print('op 0 returns', op0, ' op 1 returns', op1)
# other fields of the flash block, decoded with k16 just to show them
print('block[0x04:0x18] xor k16:', xor(blk[4:0x18], k16).hex(' '))
key = rd(0x0800FFF0, 12)
calc = b''.join(struct.pack('<I', struct.unpack('<I', uid[i:i+4])[0] ^ 0x0800FFF0) for i in (0, 4, 8))
print('UID', uid.hex(' '), '\nkey@0x0800FFF0', key.hex(' '), '\nUID^0x0800FFF0', calc.hex(' '), '->', 'match' if key == calc else 'MISMATCH')
def crc8_ow(b):                # Dallas/Maxim 1-Wire CRC8 (poly 0x31 reflected)
    c = 0
    for x in b:
        for _ in range(8):
            m = (c ^ x) & 1; c >>= 1; x >>= 1
            if m: c ^= 0x8C
    return c
rom = xor(blk[4:0x0c], k16)
print(f'block[0x04:0x0C] as a 1-Wire ROM: family {rom[0]:#04x}, serial {rom[1:7].hex(" ")}, crc {rom[7]:#04x}, '
      f'computed {crc8_ow(rom[:7]):#04x} -> {"valid" if crc8_ow(rom[:7]) == rom[7] else "not a ROM"}')
print('block[0x0C:0x18] equals this chip UID:', xor(blk[0x0c:0x18], k16) == uid)
