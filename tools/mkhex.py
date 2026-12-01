#!/usr/bin/env python3
"""Rewrite an objcopy Intel HEX file the way the stock Miniware hex is written.

The stock MHP50 hex (MHP50APPV302_Part1.hex and the others) has records of 16
data bytes, each inside one 16-byte-aligned row, type 04 for the upper address
bits, type 05 for the start address and CRLF line ends. The rows matter: the
bootloader collects records in a 256-byte page buffer and silently drops a
record that does not fit the rest of it, together with the records after it,
and still renames the file .rdy (docs/mhp50.md 1.7). objcopy splits rows at
section boundaries (an 8-byte record at 0x08010110, the end of the vector
table, is followed by rows starting at 0x08010118); left as it was, the first
probe image would have lost 1711 bytes.

Several inputs are merged into one file, in the order they are given: that is
how the loader and the application become the one hex the stock DFU disk takes
in a single pass (make full).

Usage: mkhex.py OUTPUT.hex INPUT.hex [INPUT.hex ...]
"""

import sys

RECORD_BYTES = 16


def record(rtype, address, data):
    body = bytes([len(data), address >> 8, address & 0xFF, rtype]) + bytes(data)
    checksum = (-sum(body)) & 0xFF
    return ":" + (body + bytes([checksum])).hex().upper() + "\r\n"


def parse(path):
    """Return ({address: byte}, entry address or None) from an Intel HEX file."""
    memory = {}
    entry = None
    base = 0
    with open(path) as f:
        for line in f:
            raw = bytes.fromhex(line.strip()[1:])
            length, address, rtype = raw[0], (raw[1] << 8) | raw[2], raw[3]
            data = raw[4:4 + length]
            if rtype == 0x00:
                for i, byte in enumerate(data):
                    memory[base + address + i] = byte
            elif rtype == 0x04:                         # extended linear address
                base = int.from_bytes(data, "big") << 16
            elif rtype == 0x05:                         # start linear address
                entry = int.from_bytes(data, "big")
    return memory, entry


def main():
    memory, entry = {}, None
    for path in sys.argv[2:]:
        part, part_entry = parse(path)
        memory.update(part)
        if entry is None:                               # the first image's entry, the loader's when both are given
            entry = part_entry
    out = []
    upper = None
    address = min(memory)
    end = max(memory) + 1
    while address < end:
        if address not in memory:
            address += 1
            continue
        # One record covers a run of bytes that stays inside one 16-byte-aligned row.
        row_end = min((address // RECORD_BYTES + 1) * RECORD_BYTES, end)
        run = []
        while address < row_end and address in memory:
            run.append(memory[address])
            address += 1
        start = address - len(run)
        if start >> 16 != upper:
            upper = start >> 16
            out.append(record(0x04, 0, upper.to_bytes(2, "big")))
        out.append(record(0x00, start & 0xFFFF, run))
    if entry is not None:
        out.append(record(0x05, 0, entry.to_bytes(4, "big")))
    out.append(record(0x01, 0, b""))
    with open(sys.argv[1], "w", newline="") as f:
        f.writelines(out)


if __name__ == "__main__":
    main()
