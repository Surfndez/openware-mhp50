#!/usr/bin/env python3
"""Talk to the Miniware MHP50 running the probe image (fw/probe/) over USB.

  mhp50.py info                    what the probe reports
  mhp50.py read ADDR SIZE OUT      read memory (flash, option bytes, UID, RAM) into the file OUT
  mhp50.py spi-read ADDR SIZE OUT  read the external W25Q64 flash (8 MB) into the file OUT
  mhp50.py dump DIR                read everything worth keeping into DIR: the bootloader 0x08000000-0x0800FFFF,
                                   the option bytes, the UID and the whole W25Q64

ADDR and SIZE take 0x for hexadecimal. The vendor protocol is described in fw/probe/probe.h.
"""

import argparse
import struct
import sys
from pathlib import Path

import usb.core

VID = 0x1209
PID = 0x0003                                    # USB_PID in fw/probe/probe.h

REQ_INFO = 0x00
REQ_READ = 0x01
REQ_SPI_READ = 0x09
BMREQ_VENDOR_IN = 0xC0
CHUNK = 64

MODE_PROBE = 3
W25Q64_SIZE = 0x800000

# What `dump` reads: file name, request, start address, size.
DUMP = (
    ("boot_08000000_0800ffff.bin", REQ_READ, 0x08000000, 0x10000),
    ("optbytes_1ffff800_1ffff80f.bin", REQ_READ, 0x1FFFF800, 16),
    ("uid_1ffff7e8_1ffff7f3.bin", REQ_READ, 0x1FFFF7E8, 12),
    ("w25q64_000000_7fffff.bin", REQ_SPI_READ, 0x000000, W25Q64_SIZE),
)


def find_device():
    return usb.core.find(idVendor=VID, idProduct=PID)


def require_device():
    dev = find_device()
    if dev is None:
        sys.exit(f"no probe on USB ({VID:04x}:{PID:04x}): is the probe image running?")
    return dev


def get_info(dev):
    raw = bytes(dev.ctrl_transfer(BMREQ_VENDOR_IN, REQ_INFO, 0, 0, 16))
    magic, mode, protocol, _, app_base, image_id = struct.unpack("<4sBB2sII", raw)
    if magic != b"MH50":
        sys.exit(f"not the probe: INFO reply {raw.hex()}")
    return {"mode": mode, "protocol": protocol, "app_base": app_base, "image_id": image_id}


def fetch(dev, request, start, size, out, label):
    """Read size bytes from the given address in 64-byte control transfers into the open file out."""
    done = 0
    shown = -1
    while done < size:
        address = start + done
        length = min(CHUNK, size - done)
        chunk = dev.ctrl_transfer(BMREQ_VENDOR_IN, request, address & 0xFFFF, address >> 16, length)
        if len(chunk) != length:
            sys.exit(f"short read at 0x{address:08X}: got {len(chunk)} of {length} bytes")
        out.write(bytes(chunk))
        done += length
        percent = done * 100 // size
        if percent != shown:
            shown = percent
            print(f"\r{label}: {done} of {size} bytes, {percent}%", end="", flush=True)
    print()


def read_to_file(dev, request, start, size, path, label):
    with open(path, "wb") as out:
        fetch(dev, request, start, size, out, label)


def check_range(start, size, limit):
    if start < 0 or size <= 0 or start + size > limit:
        sys.exit(f"range 0x{start:X} + 0x{size:X} is outside 0x0-0x{limit:X}")


def cmd_info(args):
    info = get_info(require_device())
    if info["mode"] != MODE_PROBE:
        sys.exit(f"unexpected mode {info['mode']}")
    print(f"probe, protocol {info['protocol']}, app base 0x{info['app_base']:08X}, image id {info['image_id']}")


def cmd_read(args):
    check_range(args.addr, args.size, 1 << 32)
    read_to_file(require_device(), REQ_READ, args.addr, args.size, args.output, f"0x{args.addr:08X}")


def cmd_spi_read(args):
    check_range(args.addr, args.size, W25Q64_SIZE)
    read_to_file(require_device(), REQ_SPI_READ, args.addr, args.size, args.output, f"W25Q64 0x{args.addr:06X}")


def cmd_dump(args):
    dev = require_device()
    out_dir = Path(args.dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    for name, request, start, size in DUMP:
        read_to_file(dev, request, start, size, out_dir / name, name)
    print(f"written to {out_dir}")


def number(text):
    return int(text, 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("info").set_defaults(func=cmd_info)
    for name, func in (("read", cmd_read), ("spi-read", cmd_spi_read)):
        read = sub.add_parser(name)
        read.add_argument("addr", type=number)
        read.add_argument("size", type=number)
        read.add_argument("output")
        read.set_defaults(func=func)
    dump = sub.add_parser("dump")
    dump.add_argument("dir")
    dump.set_defaults(func=cmd_dump)
    args = parser.parse_args()
    try:
        args.func(args)
    except usb.core.USBError as error:
        sys.exit(f"USB error: {error}")


if __name__ == "__main__":
    main()
