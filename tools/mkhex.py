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

Several inputs are merged, in the order they are given: that is how the loader
and the application become the files of the stock DFU disk (make full). With
--dfu the merged image is cut into OUTPUT_1.hex, OUTPUT_2.hex, ... in address
order, each touching at most DFU_PAGES pages: the bootloader erases and
programs one file in a single call without feeding the watchdog it started
(docs/mhp50.md 1.6), so a larger file is cut off by a reset halfway.

Usage: mkhex.py OUTPUT.hex INPUT.hex [INPUT.hex ...]
       mkhex.py --dfu OUTPUT INPUT.hex [INPUT.hex ...]
"""

import sys

RECORD_BYTES = 16
PAGE_BYTES = 256
# The bootloader's watchdog runs out after 8.9 s at the fastest LSI of the CH32F208 (45 kHz, /128, reload 3125); a
# page takes 16 ms to erase and 2 ms to program (datasheet, typical), so 400 pages are 7.2 s.
DFU_PAGES = 400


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


def rows(memory):
    """Return [(address, bytes)] in address order, one per run of bytes inside one 16-byte-aligned row."""
    out = []
    address = min(memory)
    end = max(memory) + 1
    while address < end:
        if address not in memory:
            address += 1
            continue
        row_end = min((address // RECORD_BYTES + 1) * RECORD_BYTES, end)
        run = []
        while address < row_end and address in memory:
            run.append(memory[address])
            address += 1
        out.append((address - len(run), run))
    return out


def write(path, part, entry):
    out = []
    upper = None
    for start, run in part:
        if start >> 16 != upper:
            upper = start >> 16
            out.append(record(0x04, 0, upper.to_bytes(2, "big")))
        out.append(record(0x00, start & 0xFFFF, run))
    if entry is not None:
        out.append(record(0x05, 0, entry.to_bytes(4, "big")))
    out.append(record(0x01, 0, b""))
    with open(path, "w", newline="") as f:
        f.writelines(out)


def main():
    args = sys.argv[1:]
    dfu = args[0] == "--dfu"
    if dfu:
        args = args[1:]
    memory, entry = {}, None
    for path in args[1:]:
        part, part_entry = parse(path)
        memory.update(part)
        if entry is None:                               # the first image's entry, the loader's when both are given
            entry = part_entry
    if not dfu:
        write(args[0], rows(memory), entry)
        return
    # A row never crosses a page, as 16 divides 256: a part ends before the row that would open its page DFU_PAGES + 1.
    parts, pages, last = [[]], 0, None
    for start, run in rows(memory):
        page = start // PAGE_BYTES
        if page != last:
            if pages == DFU_PAGES:
                parts.append([])
                pages = 0
            pages += 1
            last = page
        parts[-1].append((start, run))
    for number, part in enumerate(parts, 1):
        write(f"{args[0]}_{number}.hex", part, entry if number == 1 else None)


if __name__ == "__main__":
    main()
