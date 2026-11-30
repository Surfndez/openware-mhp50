#!/usr/bin/env python3
"""Talk to the Miniware MHP50 over USB: its resident loader and application.

  mhp50.py info                    what the plate reports (loader or app, build id)
  mhp50.py read ADDR SIZE OUT      read memory (flash, option bytes, UID, RAM) into the file OUT
  mhp50.py spi-read ADDR SIZE OUT  app: read the external W25Q64 flash (8 MB) into the file OUT
  mhp50.py dump DIR                app: read everything worth keeping into DIR: the bootloader 0x08000000-0x0800FFFF,
                                   the option bytes, the UID and the whole W25Q64
  mhp50.py flash FILE.hex          flash the application (0x08012000-0x08052FFF only), restart it, check it runs
  mhp50.py reset [--loader]        reset; --loader stays in the loader
  mhp50.py log [-f]                print the application log; -f keeps following it
  mhp50.py fault [--clear]         print the recorded fault; --clear forgets it
  mhp50.py press a|b [--long]      app: press button A or B, short or long, as a hand would

ADDR and SIZE take 0x for hexadecimal. The vendor protocol is described in fw/common/mhp50.h. The plate runs
the loader or the application; `flash` switches to the loader by itself.
"""

import argparse
import codecs
import struct
import sys
import time
from pathlib import Path

import usb.core
import usb.util

VID = 0x1209
PID = 0x0003                                    # USB_PID in fw/common/mhp50.h

REQ_INFO = 0x00
REQ_READ = 0x01
REQ_ERASE = 0x02
REQ_WRITE = 0x03
REQ_CLEAR_FAULT = 0x04
REQ_RESET = 0x06
REQ_SPI_READ = 0x09
REQ_BUTTON = 0x0A
BMREQ_VENDOR_IN = 0xC0
BMREQ_VENDOR_OUT = 0x40
CHUNK = 64

MODE_LOADER = 1
MODE_APP = 2
MODE_NAMES = {MODE_LOADER: "loader", MODE_APP: "app"}
W25Q64_SIZE = 0x800000

APP_BASE = 0x08012000
APP_END = 0x08053000                            # the writable range is [APP_BASE, APP_END)
PAGE = 0x100
IMAGE_MAGIC = 0x4D485035
MAGIC_ADDR = APP_BASE + 4 * 7                   # APP_MAGIC_ADDR and VECTOR_ID_WORD in fw/common/mhp50.h
ID_ADDR = APP_BASE + 4 * 8

# The Miniware bootloader runs about 0.7 s (logo, authenticity check; docs/mhp50.md 1.7) before it starts the loader;
# a hung app is reset by the watchdog within 9-16 s, and the loader stays after a watchdog reset.
WAIT_S = 20.0

# struct noinit in fw/common/mhp50.h
NOINIT_BASE = 0x2000F800
FAULT_ADDR = NOINIT_BASE + 0x04
FAULT_FORMAT = "<12I"                           # magic, image_id, ipsr, sp, r0-r3, r12, lr, pc, xpsr
FAULT_FIELDS = ("magic", "image_id", "ipsr", "sp", "r0", "r1", "r2", "r3", "r12", "lr", "pc", "xpsr")
FAULT_MAGIC = 0x464C5421
LOG_ADDR = NOINIT_BASE + 0x34                   # magic, head, then the buffer
LOG_BUF_ADDR = LOG_ADDR + 8
LOG_SIZE = 1024
LOG_MAGIC = 0x4C4F4731
EXCEPTION_NAMES = {2: "NMI", 3: "HardFault"}
LOG_POLL_S = 0.2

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
        sys.exit(f"no MHP50 on USB ({VID:04x}:{PID:04x}): is the loader or the app running?")
    return dev


def get_info(dev):
    raw = bytes(dev.ctrl_transfer(BMREQ_VENDOR_IN, REQ_INFO, 0, 0, 16))
    magic, mode, protocol, _, app_base, image_id = struct.unpack("<4sBB2sII", raw)
    if magic != b"MH50":
        raise usb.core.USBError(f"unexpected INFO reply {raw.hex()}")
    return {"mode": mode, "protocol": protocol, "app_base": app_base, "image_id": image_id}


def describe(info):
    return (f"{MODE_NAMES.get(info['mode'], info['mode'])}, protocol {info['protocol']}, "
            f"app base 0x{info['app_base']:08X}, image id {info['image_id']}")


def request_in(dev, request, address, length):
    return bytes(dev.ctrl_transfer(BMREQ_VENDOR_IN, request, address & 0xFFFF, address >> 16, length))


def read_memory(dev, start, size, request=REQ_READ, progress=None):
    """Read size bytes from the given address in 64-byte control transfers."""
    data = bytearray()
    while len(data) < size:
        address = start + len(data)
        length = min(CHUNK, size - len(data))
        chunk = request_in(dev, request, address, length)
        if len(chunk) != length:
            sys.exit(f"short read at 0x{address:08X}: got {len(chunk)} of {length} bytes")
        data += chunk
        if progress:
            progress(len(data), size)
    return bytes(data)


def erase_page(dev, address):
    dev.ctrl_transfer(BMREQ_VENDOR_OUT, REQ_ERASE, address & 0xFFFF, address >> 16, None)


def write_memory(dev, address, data):
    dev.ctrl_transfer(BMREQ_VENDOR_OUT, REQ_WRITE, address & 0xFFFF, address >> 16, data)


def send_reset(dev, to_loader):
    # The plate resets right after the status stage; an error here is checked by waiting for it to come back.
    try:
        dev.ctrl_transfer(BMREQ_VENDOR_OUT, REQ_RESET, 1 if to_loader else 0, 0, None)
    except usb.core.USBError:
        pass


# ---- Waiting for the plate -------------------------------------------------------

def wait_for(mode, timeout):
    """Return (device, info) once the plate reports the given mode; None on timeout."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        dev = find_device()
        if dev is not None:
            try:
                info = get_info(dev)
                if info["mode"] == mode:
                    return dev, info
            except usb.core.USBError:
                pass                    # enumerating or resetting: try again
            usb.util.dispose_resources(dev)
        time.sleep(0.1)
    return None


def acquire_loader():
    """Get the plate into the loader whatever it runs now. Until WAIT_S: no device or no answer (a hung app,
    with or without USB, or a re-enumeration) - wait, the watchdog resets a hung app into the loader; the app
    answers - ask it once to reset into the loader; the loader answers - done."""
    deadline = time.monotonic() + WAIT_S
    asked = False
    while time.monotonic() < deadline:
        dev = find_device()
        if dev is not None:
            try:
                if get_info(dev)["mode"] == MODE_LOADER:
                    return dev
                if not asked:
                    print("app is running: resetting into the loader")
                    send_reset(dev, to_loader=True)
                    asked = True
            except usb.core.USBError:
                pass
            usb.util.dispose_resources(dev)
        time.sleep(0.1)
    sys.exit(f"the loader did not appear within {WAIT_S:.0f} s")


# ---- Intel HEX -------------------------------------------------------------------

def parse_hex(path):
    """Return {address: byte} from an Intel HEX file (data, end, linear address and start records)."""
    memory = {}
    base = 0
    with open(path) as f:
        for number, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            try:
                raw = bytes.fromhex(line[1:]) if line[0] == ":" else b""
            except ValueError:
                raw = b""
            if len(raw) < 5 or sum(raw) & 0xFF:
                sys.exit(f"{path}:{number}: bad record")
            length, address, rtype = raw[0], (raw[1] << 8) | raw[2], raw[3]
            data = raw[4:4 + length]
            if rtype == 0x00:
                for i, byte in enumerate(data):
                    memory[base + address + i] = byte
            elif rtype == 0x04:
                base = int.from_bytes(data, "big") << 16
            elif rtype == 0x01:
                break
            elif rtype not in (0x03, 0x05):
                sys.exit(f"{path}:{number}: unsupported record type {rtype:02X}")
    return memory


def image_pages(memory):
    """Split the image into {page address: 256 bytes}, unused bytes 0xFF."""
    pages = {}
    for address, byte in memory.items():
        page = address & ~(PAGE - 1)
        pages.setdefault(page, bytearray(b"\xFF" * PAGE))[address - page] = byte
    return {page: bytes(data) for page, data in pages.items()}


def image_word(memory, address):
    return struct.unpack("<I", bytes(memory[address + i] for i in range(4)))[0]


# ---- Commands --------------------------------------------------------------------

def write_page(dev, page, data, start=0):
    """Program one erased page from byte `start` on in 64-byte chunks. The chunks of 0xFF are written too: erased
    flash of this chip reads 0xE339, not 0xFF (fw/common/flash.c)."""
    for offset in range(start, PAGE, CHUNK):
        write_memory(dev, page + offset, data[offset:offset + CHUNK])


def verify_page(dev, page, data):
    if read_memory(dev, page, PAGE) != data:
        sys.exit(f"verify failed at page 0x{page:08X}")


def cmd_flash(args):
    memory = parse_hex(args.file)
    if not memory:
        sys.exit("no data in the hex file")
    low, high = min(memory), max(memory) + 1
    if low < APP_BASE or high > APP_END:
        sys.exit(f"image 0x{low:X}-0x{high:X} is outside the writable range 0x{APP_BASE:X}-0x{APP_END:X}")
    if not all(address + i in memory for address in (MAGIC_ADDR, ID_ADDR) for i in range(4)):
        sys.exit(f"the image has no magic and id words at 0x{MAGIC_ADDR:X} and 0x{ID_ADDR:X}")
    if image_word(memory, MAGIC_ADDR) != IMAGE_MAGIC:
        sys.exit(f"the word at 0x{MAGIC_ADDR:X} is not the image magic 0x{IMAGE_MAGIC:08X}")
    image_id = image_word(memory, ID_ADDR)
    pages = image_pages(memory)
    print(f"image: 0x{low:X}-0x{high:X}, {len(pages)} pages, id {image_id}")

    dev = acquire_loader()
    print(f"loader: {describe(get_info(dev))}")

    # Erasing every page, the first one included, invalidates the old image: the loader stays put until
    # the first 64 bytes at APP_BASE (initial SP, reset vector, magic, id) are written, last of all.
    for page in sorted(pages):
        erase_page(dev, page)
    print(f"erased {len(pages)} pages")
    rest = [page for page in sorted(pages) if page != APP_BASE]
    for page in rest:
        write_page(dev, page, pages[page])
    print(f"written {len(rest)} pages")
    for page in rest:
        verify_page(dev, page, pages[page])
    print(f"verified {len(rest)} pages")
    first = pages[APP_BASE]
    write_page(dev, APP_BASE, first, start=CHUNK)
    if read_memory(dev, APP_BASE + CHUNK, PAGE - CHUNK) != first[CHUNK:]:
        sys.exit(f"verify failed at page 0x{APP_BASE:08X}")
    print("commit: initial SP, reset vector, magic and id")
    write_memory(dev, APP_BASE, first[:CHUNK])
    verify_page(dev, APP_BASE, first)

    send_reset(dev, to_loader=False)
    usb.util.dispose_resources(dev)
    print("reset, waiting for the app")
    found = wait_for(MODE_APP, WAIT_S)
    if found is None:
        sys.exit("the app did not appear: the plate is still in the loader or hung")
    info = found[1]
    if info["image_id"] != image_id:
        sys.exit(f"the app reports image id {info['image_id']}, expected {image_id}")
    print(f"ok: {describe(info)}")


def cmd_info(_args):
    print(describe(get_info(require_device())))


def show_progress(label):
    def progress(done, size):
        print(f"\r{label}: {done} of {size} bytes, {done * 100 // size}%", end="", flush=True)
    return progress


def read_to_file(dev, request, start, size, path, label):
    data = read_memory(dev, start, size, request, show_progress(label))
    print()
    Path(path).write_bytes(data)


def check_range(start, size, limit):
    if start < 0 or size <= 0 or start + size > limit:
        sys.exit(f"range 0x{start:X} + 0x{size:X} is outside 0x0-0x{limit:X}")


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


def cmd_reset(args):
    dev = require_device()
    send_reset(dev, to_loader=args.loader)
    usb.util.dispose_resources(dev)
    mode = MODE_LOADER if args.loader else MODE_APP
    found = wait_for(mode, WAIT_S)
    if found is None:
        sys.exit(f"the {MODE_NAMES[mode]} did not appear within {WAIT_S:.0f} s")
    print(describe(found[1]))


def read_log_head(dev):
    """Total bytes written to the log ring, None while the application has not set it up since power-on."""
    magic, head = struct.unpack("<II", read_memory(dev, LOG_ADDR, 8))
    return head if magic == LOG_MAGIC else None


def read_log_bytes(dev, start, end):
    """The log bytes numbered [start, end) since the ring was emptied; end - start <= LOG_SIZE."""
    data = b""
    while start != end:
        offset = start % LOG_SIZE
        length = min(end - start, LOG_SIZE - offset)
        data += read_memory(dev, LOG_BUF_ADDR + offset, length)
        start += length
    return data


def cmd_log(args):
    decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")

    def show(data):
        sys.stdout.write(decoder.decode(data))
        sys.stdout.flush()

    if not args.follow:
        dev = require_device()
        head = read_log_head(dev)
        if head is None:
            sys.exit("no log in the plate RAM: the application has not started since power-on")
        show(read_log_bytes(dev, max(head - LOG_SIZE, 0), head))
        return
    # The plate may be hung or resetting right now: every read, the first one too, is in the retry loop.
    dev = None
    seen = None                             # None: nothing shown yet, start with the last LOG_SIZE bytes
    try:
        while True:
            try:
                if dev is None:
                    dev = find_device()
                if dev is not None:
                    head = read_log_head(dev)
                    if head is not None:
                        if seen is None or head < seen:     # first read, or a power cycle emptied the ring
                            seen = 0
                        seen = max(seen, head - LOG_SIZE)
                        show(read_log_bytes(dev, seen, head))
                        seen = head
            except usb.core.USBError:       # resetting or gone: look for it again
                if dev is not None:
                    usb.util.dispose_resources(dev)
                dev = None
            time.sleep(LOG_POLL_S)
    except KeyboardInterrupt:
        pass


def cmd_fault(args):
    dev = require_device()
    raw = read_memory(dev, FAULT_ADDR, struct.calcsize(FAULT_FORMAT))
    record = dict(zip(FAULT_FIELDS, struct.unpack(FAULT_FORMAT, raw)))
    if record["magic"] != FAULT_MAGIC:
        print("no fault recorded")
        return
    name = EXCEPTION_NAMES.get(record["ipsr"], f"exception {record['ipsr']}")
    flashed = struct.unpack("<I", read_memory(dev, ID_ADDR, 4))[0]
    age = "the image in flash now" if record["image_id"] == flashed else f"not the image in flash now ({flashed})"
    print(f"fault: {name} in image {record['image_id']}, {age}")
    for field in FAULT_FIELDS[3:]:
        print(f"  {field:<4} 0x{record[field]:08X}")
    if args.clear:
        dev.ctrl_transfer(BMREQ_VENDOR_OUT, REQ_CLEAR_FAULT, 0, 0, None)
        print("cleared")


BUTTON_EVENTS = {("a", False): 0x01, ("a", True): 0x02, ("b", False): 0x04, ("b", True): 0x08}     # BUTTON_* in fw/app/buttons.h


def cmd_press(args):
    dev = require_device()
    dev.ctrl_transfer(BMREQ_VENDOR_OUT, REQ_BUTTON, BUTTON_EVENTS[(args.button, args.long)], 0, None)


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
    flash = sub.add_parser("flash")
    flash.add_argument("file")
    flash.set_defaults(func=cmd_flash)
    reset = sub.add_parser("reset")
    reset.add_argument("--loader", action="store_true", help="stay in the loader")
    reset.set_defaults(func=cmd_reset)
    log = sub.add_parser("log")
    log.add_argument("-f", "--follow", action="store_true", help="keep polling for new text")
    log.set_defaults(func=cmd_log)
    fault = sub.add_parser("fault")
    fault.add_argument("--clear", action="store_true", help="forget the record")
    fault.set_defaults(func=cmd_fault)
    press = sub.add_parser("press")
    press.add_argument("button", choices=("a", "b"))
    press.add_argument("--long", action="store_true", help="a long press")
    press.set_defaults(func=cmd_press)
    args = parser.parse_args()
    try:
        args.func(args)
    except usb.core.USBError as error:
        sys.exit(f"USB error: {error}")


if __name__ == "__main__":
    main()
