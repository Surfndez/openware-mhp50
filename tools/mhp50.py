#!/usr/bin/env python3
"""Talk to the Miniware MHP50 over its USB serial port: its resident loader and application.

  mhp50.py info                    what the plate reports (loader or app, build id, what reset it last)
  mhp50.py read ADDR SIZE OUT      read memory (flash, option bytes, UID, RAM) into the file OUT
  mhp50.py spi-read ADDR SIZE OUT  app: read the external W25Q64 flash (8 MB) into the file OUT
  mhp50.py ls                      app: list the files on the plate's USB disk (name, size, profile or not)
  mhp50.py get NAME [-o FILE]      app: read one file off the plate's USB disk into FILE, or to stdout
  mhp50.py put FILE [--as NAME]    app: write FILE onto the plate's USB disk, under NAME if given
  mhp50.py format --delete-all-files
                                   app: rewrite the plate's USB disk empty; every file on it is lost
  mhp50.py dump DIR                app: read everything worth keeping into DIR: the bootloader 0x08000000-0x0800FFFF,
                                   the option bytes, the UID and the whole W25Q64
  mhp50.py flash FILE.hex          flash the application (0x08012000-0x08052FFF only), restart it, check it runs
  mhp50.py flash-loader FILE.hex   write the loader (0x08010000-0x08011FFF only) through the running application and
                                   compare all 8 KB of it; the new loader runs from the next reset
  mhp50.py reset [--loader]        reset; --loader stays in the loader
  mhp50.py log [-f]                print the application log; -f keeps following it
  mhp50.py fault [--clear]         print the recorded fault; --clear forgets it
  mhp50.py press a|b [--long]      app: press button A or B, short or long (held 1000 ms), as a hand would
  mhp50.py scpi LINE [LINE...] [-o FILE]
                                   send lines of the command channel, one or several commands each, ';' between
                                   them; a line with queries prints their answers one a line (a block answer its
                                   length, the blocks themselves going to FILE), and the errors when one of them
                                   failed; a line of commands prints the errors it left in SYSTem:ERRor?

ADDR and SIZE take 0x for hexadecimal. The plate is a serial port (CDC ACM, 1209:0003), found by its USB ids; the
commands it answers, in the loader and in the application, are in fw/app/scpi.h. The plate runs the loader or the
application; `flash` switches to the loader by itself, `flash-loader` to the application.
"""

import argparse
import codecs
import re
import struct
import sys
import time
from pathlib import Path

import serial
import serial.tools.list_ports

try:
    # What pyserial lets out of tcgetattr when the port goes away while it is being opened (a plate re-enumerating).
    from termios import error as TermiosError
except ImportError:                             # Windows: pyserial does not use termios there
    TermiosError = OSError

VID = 0x1209
PID = 0x0003                                    # USB_PID in fw/common/mhp50.h

W25Q64_SIZE = 0x800000                          # W25Q_SIZE in fw/app/spi.h
PUT_MAX_NAME = 64                               # DISK_PUT_MAX_NAME in fw/app/disk.h
PUT_MAX_SIZE = 4096                             # DISK_PUT_MAX_SIZE there: as long as a profile may be
# The longest the plate goes without a byte of an answer: a format is seven sectors of erases and page programs.
SCPI_WAIT_S = 15.0
SCPI_POLL_S = 0.02
WRITE_CHUNK = 64                                # one USB packet: the answers are read between them
LONG_PRESS_MS = 1000                            # SYSTem:KEY takes more than 700 ms for a long press

# fw/common/mhp50.h
LOADER_BASE = 0x08010000
APP_BASE = 0x08012000
APP_END = 0x08053000
PAGE = 0x100
IMAGE_MAGIC = 0x4D485035
MAGIC_WORD, ID_WORD = 7, 8                      # VECTOR_MAGIC_WORD and VECTOR_ID_WORD
COMMIT = 64                                     # the loader starts no application until these first bytes are in
# Erased flash of this chip reads 0xE339E339 (fw/common/flash.c); programmed 0xFF bytes read 0xFF.
ERASED_PAGE = bytes.fromhex("39e339e3") * (PAGE // 4)

# The Miniware bootloader runs about 0.7 s (logo, authenticity check; docs/mhp50.md 1.7) before it starts the loader;
# a hung app is reset by the watchdog within 9-16 s, and the loader stays after a watchdog reset.
WAIT_S = 20.0
LOG_POLL_S = 0.2
LOG_SIZE = 1024                                 # LOG_SIZE in fw/common/mhp50.h
EXCEPTION_NAMES = {2: "NMI", 3: "HardFault"}

# What `dump` reads of the chip's own memory: file name, start address, size; the W25Q64 follows.
DUMP = (
    ("boot_08000000_0800ffff.bin", 0x08000000, 0x10000),
    ("optbytes_1ffff800_1ffff80f.bin", 0x1FFFF800, 16),
    ("uid_1ffff7e8_1ffff7f3.bin", 0x1FFFF7E8, 12),
)
DUMP_W25Q64 = "w25q64_000000_7fffff.bin"


class Gone(Exception):
    """The port went away or stopped answering: the plate reset, was unplugged or hangs."""


# ---- The serial port -------------------------------------------------------------

def find_port():
    """The device node of the plate's serial port, None when it is not on USB."""
    for port in serial.tools.list_ports.comports():
        if port.vid == VID and port.pid == PID:
            return port.device
    return None


class Scpi:
    """The command channel on the plate's serial port (fw/app/scpi.h)."""

    def __init__(self, port, wait=SCPI_WAIT_S):
        self.port = port
        self.wait = wait                        # the plate silent this long is an error
        # One client at a time: two on one port would each take bytes of the other's answers.
        try:
            self.ser = serial.Serial(port, timeout=SCPI_POLL_S, write_timeout=wait, exclusive=True)
        except (serial.SerialException, OSError, TermiosError) as error:
            raise Gone(f"{port}: {error}") from error
        self.got = bytearray()                  # read and not yet taken
        self._drain()

    def close(self):
        try:
            self.ser.close()
        except (serial.SerialException, OSError):
            pass

    def _pull(self):
        """Whatever the plate has sent, waiting SCPI_POLL_S for a byte at most; True when anything came."""
        try:
            data = self.ser.read(self.ser.in_waiting or 1)
        except (serial.SerialException, OSError) as error:
            raise Gone(f"{self.port}: {error}") from error
        self.got += data
        return bool(data)

    def _drain(self):
        """An answer a client before this one left unread would be taken for the answer to this one's first query."""
        quiet = 0
        while quiet < 3:
            quiet = 0 if self._pull() else quiet + 1
        self.got.clear()

    def _wait(self, enough):
        """Read until enough() is true; the plate silent for self.wait raises Gone."""
        last = time.monotonic()
        while not enough():
            if self._pull():
                last = time.monotonic()
            elif time.monotonic() - last > self.wait:
                raise Gone(f"the plate has not answered for {self.wait:.0f} s")

    def _take(self, n, progress=None):
        shown = [None]

        def enough():
            done = min(len(self.got), n)
            if progress and n and done != shown[0]:
                progress(done, n)
                shown[0] = done
            return len(self.got) >= n
        self._wait(enough)
        data = bytes(self.got[:n])
        del self.got[:n]
        return data

    def send(self, data):
        """Bytes into the plate's input, a packet at a time. The plate takes no command while the answer of the last
        one waits to be read, so what it has sent is read (and kept) between the packets."""
        for offset in range(0, len(data), WRITE_CHUNK):
            try:
                if self.ser.in_waiting:
                    self.got += self.ser.read(self.ser.in_waiting)
                self.ser.write(data[offset:offset + WRITE_CHUNK])
            except serial.SerialTimeoutException as error:
                raise Gone(f"the plate has taken no input for {self.wait:.0f} s") from error
            except (serial.SerialException, OSError) as error:
                raise Gone(f"{self.port}: {error}") from error

    def command(self, text):
        self.send(text.encode() + b"\n")

    def _take_text(self):
        """A text answer, up to the ';' outside quotes or the LF after it: (the text, the ';' or the LF)."""
        def end():
            quoted = False
            for i, byte in enumerate(self.got):
                if byte == ord('"'):
                    quoted = not quoted
                elif byte == ord("\n") or (byte == ord(";") and not quoted):
                    return i
            return None
        self._wait(lambda: end() is not None)
        i = end()
        text, after = bytes(self.got[:i]), bytes(self.got[i:i + 1])
        del self.got[:i + 1]
        return text.decode(errors="replace"), after

    def answers(self, line, progress=None):
        """The answers of the queries of a line, in their order: a str for a text (empty for a query that failed),
        bytes for a block."""
        self.command(line)
        return self.read_answers(line, progress)

    def read_answers(self, what, progress=None):
        """The answers of a line already sent."""
        found = []
        while True:
            self._wait(lambda: len(self.got) >= 1)
            if self.got[:1] != b"#":
                text, after = self._take_text()
                found.append(text)
            else:
                self._take(1)
                digits = self._take(1)
                if not digits.isdigit() or digits == b"0":
                    sys.exit(f"{what}: a block with {digits!r} for its count of digits")
                length = int(self._take(int(digits)))
                found.append(self._take(length, progress))
                after = self._take(1)
            if after == b"\n":
                return found
            if after != b";":
                sys.exit(f"{what}: {after!r} after a block answer")

    def query(self, text, progress=None):
        """The answer of a line of one query, as answers() gives it."""
        found = self.answers(text, progress)
        if len(found) != 1:
            sys.exit(f"{text}: {len(found)} answers to one query")
        return found[0]

    def errors(self):
        """The entries of the error queue, oldest first, up to 0,"No error"."""
        entries = []
        while True:
            entry = self.query("SYST:ERR?")
            if entry.startswith("0,"):
                return entries
            entries.append(entry)

    def check(self, what):
        """The errors left by what was just sent, if any, end the tool."""
        entries = self.errors()
        if entries:
            sys.exit(f"{what}: " + "; ".join(entries))

    def info(self):
        """SYSTem:INFO? as a dict: MODE, IMAGE_ID (a number), RESET."""
        info = dict(pair.split("=", 1) for pair in must_answer(self, "SYST:INFO?").split(","))
        info["IMAGE_ID"] = int(info["IMAGE_ID"], 16)
        return info


def must_answer(scpi, query, progress=None):
    """The answer of a query that has to work: one that failed ends the tool with the errors it left."""
    answer = scpi.query(query, progress)
    if answer == "":
        scpi.check(query)
        sys.exit(f"{query}: an empty answer and no error")
    return answer


def connect():
    """The command channel of the plate as it runs now."""
    port = find_port()
    if port is None:
        sys.exit(f"no MHP50 on USB ({VID:04x}:{PID:04x}): is the loader or the app running?")
    try:
        return Scpi(port)
    except Gone as error:
        sys.exit(str(error))


def describe(info, port):
    return (f"{info['MODE'].lower()}, image id {info['IMAGE_ID']} (0x{info['IMAGE_ID']:08X}), "
            f"last reset {info['RESET'].lower()}, {port}")


def send_reset(scpi, to_loader):
    """The plate resets as soon as it takes the command; what follows is waiting for it to come back."""
    try:
        scpi.command("SYST:RES LOAD" if to_loader else "SYST:RES")
    except Gone:
        pass
    scpi.close()


def answering():
    """(the command channel, its SYSTem:INFO?) of the plate if it is on USB and answers within a second, else None:
    enumerating, resetting or a hung app."""
    port = find_port()
    if port is None:
        return None
    scpi = None
    try:
        scpi = Scpi(port, wait=1.0)
        info = scpi.info()
        scpi.wait = SCPI_WAIT_S
        return scpi, info
    except Gone:
        if scpi is not None:
            scpi.close()
        return None


def wait_for(mode, timeout):
    """(the command channel, its SYSTem:INFO?) once the plate runs mode (LOADER or APP); None on timeout."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        found = answering()
        if found is not None:
            if found[1]["MODE"] == mode:
                return found
            found[0].close()
        time.sleep(0.2)
    return None


def acquire(mode):
    """The plate in mode (LOADER or APP) whatever it runs now. Until WAIT_S: no answer (a hung app, a re-enumeration)
    - wait, the watchdog resets a hung app into the loader; the other image answers - ask it once to reset into this
    one; this one answers - done."""
    deadline = time.monotonic() + WAIT_S
    asked = False
    while time.monotonic() < deadline:
        found = answering()
        if found is not None:
            scpi, info = found
            if info["MODE"] == mode:
                return found
            if not asked:
                print(f"the {info['MODE'].lower()} is running: resetting into the {mode.lower()}")
                send_reset(scpi, to_loader=mode == "LOADER")
                asked = True
            else:
                scpi.close()
        time.sleep(0.2)
    sys.exit(f"the {mode.lower()} did not appear within {WAIT_S:.0f} s")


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
    """Split the image into {page address: 256 bytes}, unused bytes 0xFF. The 0xFF bytes are written too: erased
    flash of this chip does not read 0xFF."""
    pages = {}
    for address, byte in memory.items():
        page = address & ~(PAGE - 1)
        pages.setdefault(page, bytearray(b"\xFF" * PAGE))[address - page] = byte
    return {page: bytes(data) for page, data in pages.items()}


def image_word(memory, address):
    return struct.unpack("<I", bytes(memory[address + i] for i in range(4)))[0]


def load_image(path, base, end):
    """The pages of a hex image of the range [base, end) with the magic and the build id in its vector table."""
    memory = parse_hex(path)
    if not memory:
        sys.exit("no data in the hex file")
    low, high = min(memory), max(memory) + 1
    if low < base or high > end:
        sys.exit(f"image 0x{low:X}-0x{high:X} is outside the writable range 0x{base:X}-0x{end:X}")
    magic_addr, id_addr = base + 4 * MAGIC_WORD, base + 4 * ID_WORD
    if not all(address + i in memory for address in (base, magic_addr, id_addr) for i in range(4)):
        sys.exit(f"the image has no vector table with the magic and id words at 0x{base:X}")
    if image_word(memory, magic_addr) != IMAGE_MAGIC:
        sys.exit(f"the word at 0x{magic_addr:X} is not the image magic 0x{IMAGE_MAGIC:08X}")
    image_id = image_word(memory, id_addr)
    pages = image_pages(memory)
    print(f"image: 0x{low:X}-0x{high:X}, {len(pages)} pages, id {image_id}")
    return pages, image_id


# ---- Memory and flash ------------------------------------------------------------

def show_progress(label, file=sys.stdout):
    def progress(done, size):
        print(f"\r{label}: {done} of {size} bytes, {done * 100 // size}%", end="", flush=True, file=file)
    return progress


def read_memory(scpi, start, size, progress=None):
    data = must_answer(scpi, f"MEM:READ? {start},{size}", progress)
    if len(data) != size:
        sys.exit(f"MEM:READ? 0x{start:08X}: {len(data)} bytes of {size}")
    return data


def block(data):
    return f"#{len(str(len(data)))}{len(data)}".encode() + data


def flash_line(scpi, what, line):
    """One line of FLASh commands followed by SYSTem:ERRor?: the errors it left end the tool."""
    scpi.send(line + b";SYST:ERR?\n")
    entry = scpi.read_answers(what)
    if len(entry) != 1 or not entry[0].startswith("0,"):
        scpi.check(what)
        sys.exit(f"{what}: {entry}")


def program_page(scpi, page, data, start=0, erase=True):
    """Erase the page (unless told not to) and program data[start:] at page + start."""
    commands = [f"FLAS:ERAS {page}".encode()] if erase else []
    if data is not None and start < len(data):
        commands.append(f"FLAS:WRIT {page + start},".encode() + block(data[start:]))
    flash_line(scpi, f"page 0x{page:08X}", b";".join(commands))


def cmd_read(args):
    check_range(args.addr, args.size, 1 << 32)
    data = read_memory(connect(), args.addr, args.size, show_progress(f"0x{args.addr:08X}"))
    print()
    Path(args.output).write_bytes(data)


def cmd_flash(args):
    pages, image_id = load_image(args.file, APP_BASE, APP_END)
    scpi, info = acquire("LOADER")
    print(f"loader: {describe(info, scpi.port)}")

    # The loader starts no application whose first 64 bytes (initial SP, reset vector, magic, id) are not written:
    # the first page is erased at once and its first bytes go in last of all.
    rest = sorted(page for page in pages if page != APP_BASE)
    program_page(scpi, APP_BASE, None)
    for n, page in enumerate(rest, 1):
        program_page(scpi, page, pages[page])
        print(f"\rwritten {n} of {len(rest)} pages", end="", flush=True)
    print()
    if rest:
        span = read_memory(scpi, rest[0], rest[-1] + PAGE - rest[0], show_progress("verify"))
        print()
        for page in rest:
            if span[page - rest[0]:page - rest[0] + PAGE] != pages[page]:
                sys.exit(f"verify failed at page 0x{page:08X}")
    print(f"verified {len(rest)} pages")
    first = pages.get(APP_BASE)
    if first is None:
        sys.exit(f"the image has no page at 0x{APP_BASE:X}")
    program_page(scpi, APP_BASE, first, start=COMMIT, erase=False)
    if read_memory(scpi, APP_BASE + COMMIT, PAGE - COMMIT) != first[COMMIT:]:
        sys.exit(f"verify failed at page 0x{APP_BASE:08X}")
    print("commit: initial SP, reset vector, magic and id")
    flash_line(scpi, "commit", f"FLAS:WRIT {APP_BASE},".encode() + block(first[:COMMIT]))
    if read_memory(scpi, APP_BASE, PAGE) != first:
        sys.exit(f"verify failed at page 0x{APP_BASE:08X}")

    send_reset(scpi, to_loader=False)
    print("reset, waiting for the app")
    found = wait_for("APP", WAIT_S)
    if found is None:
        sys.exit("the app did not appear: the plate is still in the loader or hung")
    scpi, info = found
    if info["IMAGE_ID"] != image_id:
        sys.exit(f"the app reports image id {info['IMAGE_ID']}, expected {image_id}")
    print(f"ok: {describe(info, scpi.port)}")


def cmd_flash_loader(args):
    """The loader's 32 pages through the application, which may write nothing else. The first page is erased first
    and its initial SP goes in last: until then the Miniware bootloader, finding no valid SP, opens its DFU disk at
    the next reset instead of starting a loader cut in half. Nothing here resets the plate."""
    pages, image_id = load_image(args.file, LOADER_BASE, APP_BASE)
    expected = b"".join(pages.get(page, ERASED_PAGE) for page in range(LOADER_BASE, APP_BASE, PAGE))
    scpi, info = acquire("APP")
    print(f"app: {describe(info, scpi.port)}")
    old = read_memory(scpi, LOADER_BASE, APP_BASE - LOADER_BASE)
    if old == expected:
        print("the loader in flash is this image already")
        return

    first = pages.get(LOADER_BASE)
    for attempt in range(3):
        program_page(scpi, LOADER_BASE, None)
        for page in range(LOADER_BASE + PAGE, APP_BASE, PAGE):
            program_page(scpi, page, pages.get(page))
        program_page(scpi, LOADER_BASE, first, start=4, erase=False)
        flash_line(scpi, "initial SP", f"FLAS:WRIT {LOADER_BASE},".encode() + block(first[:4]))
        now = read_memory(scpi, LOADER_BASE, APP_BASE - LOADER_BASE, show_progress("verify"))
        print()
        if now == expected:
            print(f"ok: loader {image_id} written and read back, all 8 KB; it runs from the next reset")
            return
        bad = [LOADER_BASE + i for i in range(0, len(expected), PAGE) if now[i:i + PAGE] != expected[i:i + PAGE]]
        print(f"attempt {attempt + 1}: {len(bad)} pages read back wrong, from 0x{bad[0]:08X}: writing again")
    sys.exit("the loader did not read back right three times: do not reset or power the plate off, the application "
             "still runs and can write it again")


def cmd_info(_args):
    scpi = connect()
    print(describe(scpi.info(), scpi.port))
    print(must_answer(scpi, "*IDN?"))


def check_range(start, size, limit):
    if start < 0 or size <= 0 or start + size > limit:
        sys.exit(f"range 0x{start:X} + 0x{size:X} is outside 0x0-0x{limit:X}")


# ---- The command channel ------------------------------------------------------------

def scpi_string(text):
    """A string argument: double quotes around it, none inside (fw/app/scpi.h)."""
    if '"' in text:
        sys.exit(f"{text!r}: a name with a double quote cannot be said to the plate")
    return f'"{text}"'


def has_query(line):
    """Whether a command of the line, split at the ';' outside quotes, is a query: its header ends in '?'."""
    commands, command, quoted = [], "", False
    for ch in line:
        if ch == ";" and not quoted:
            commands.append(command)
            command = ""
            continue
        quoted = not quoted if ch == '"' else quoted
        command += ch
    commands.append(command)
    return any(c.split() and c.split()[0].endswith("?") for c in commands)


def cmd_scpi(args):
    scpi = connect()
    out = open(args.output, "wb") if args.output else None
    for line in args.lines:
        if has_query(line):
            found = scpi.answers(line)
            for answer in found:
                if isinstance(answer, bytes):
                    if out:
                        out.write(answer)
                    print(f"block of {len(answer)} bytes" + (f", written to {args.output}" if out else ""))
                else:
                    print(answer)
            if "" in found:
                for entry in scpi.errors():
                    print(entry)
        else:
            scpi.command(line)
            for entry in scpi.errors():
                print(entry)
    if out:
        out.close()


def cmd_spi_read(args):
    check_range(args.addr, args.size, W25Q64_SIZE)
    data = must_answer(connect(), f"SPI:READ? {args.addr},{args.size}", show_progress(f"W25Q64 0x{args.addr:06X}"))
    print()
    Path(args.output).write_bytes(data)


# ---- The plate's USB disk ---------------------------------------------------------

def catalog(scpi):
    """(used bytes, free bytes, [(name, size)]) of the root directory, from MMEMory:CATalog?."""
    text = must_answer(scpi, "MMEM:CAT?")
    used, free = (int(n) for n in text.split(",", 2)[:2])
    files = []
    for entry in re.findall(r'"([^"]*)"', text):
        name, _, size = entry.rsplit(",", 2)
        files.append((name, int(size)))
    return used, free, files


def is_profile(name):
    return name.lower().endswith(".gcode") and not name.startswith("._")


def cmd_ls(_args):
    used, free, files = catalog(connect())
    print(f"{used} bytes used, {free} free")
    print(f"{'size':>9}  profile  name")
    for name, size in files:
        print(f"{size:>9}  {'yes' if is_profile(name) else 'no':<7}  {name}")


def cmd_get(args):
    scpi = connect()
    data = must_answer(scpi, f"MMEM:DATA? {scpi_string(args.name)}", show_progress(args.name, sys.stderr))
    print(file=sys.stderr)
    if args.output:
        Path(args.output).write_bytes(data)
    else:
        sys.stdout.buffer.write(data)
        sys.stdout.buffer.flush()


def cmd_put(args):
    data = Path(args.file).read_bytes()
    name = args.name or Path(args.file).name
    if not 0 < len(name.encode()) <= PUT_MAX_NAME:
        sys.exit(f"the name is empty or longer than {PUT_MAX_NAME} bytes")
    if len(data) > PUT_MAX_SIZE:
        sys.exit(f"{args.file}: {len(data)} bytes, more than the {PUT_MAX_SIZE} the plate takes")
    scpi = connect()
    # The plate writes the file before it takes the next command, so the error queue right after says whether it is
    # on the disk: refused while a run goes or in the disk mode, or a name it will not take.
    scpi.send(f"MMEM:DATA {scpi_string(name)},".encode() + block(data) + b"\n")
    scpi.check(name)
    print(f"{name}: {len(data)} bytes on the disk")


def cmd_format(args):
    if not args.delete_all_files:
        sys.exit("format destroys every file on the plate's disk: pass --delete-all-files to go ahead")
    scpi = connect()
    scpi.command("MMEM:INIT")
    scpi.check("MMEM:INIT")
    used, free, files = catalog(scpi)
    if files or used:
        sys.exit(f"the disk still has {len(files)} files and {used} bytes used")
    print(f"the disk is empty, {free} bytes free")


def cmd_dump(args):
    scpi = connect()
    out_dir = Path(args.dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    for name, start, size in DUMP:
        data = read_memory(scpi, start, size, show_progress(name))
        print()
        (out_dir / name).write_bytes(data)
    data = must_answer(scpi, f"SPI:READ? 0,{W25Q64_SIZE}", show_progress(DUMP_W25Q64))
    print()
    (out_dir / DUMP_W25Q64).write_bytes(data)
    print(f"written to {out_dir}")


def cmd_reset(args):
    scpi = connect()
    send_reset(scpi, to_loader=args.loader)
    mode = "LOADER" if args.loader else "APP"
    found = wait_for(mode, WAIT_S)
    if found is None:
        sys.exit(f"the {mode.lower()} did not appear within {WAIT_S:.0f} s")
    print(describe(found[1], found[0].port))


def new_text(shown, text):
    """What of text has not been shown yet: text starts with lines already shown when it overlaps the end of shown
    (LOG? after a reconnect gives the whole ring again, after LOG:ALL? what came since the pipe's last LOG?)."""
    for k in range(min(len(shown), len(text)), 0, -1):
        if shown.endswith(text[:k]):
            return text[k:]
    return text


def cmd_log(args):
    decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")

    def show(data):
        sys.stdout.write(decoder.decode(data))
        sys.stdout.flush()

    if not args.follow:
        show(must_answer(connect(), "LOG:ALL?"))
        return
    # The plate may be hung or resetting right now: every read, the first one too, is in the retry loop.
    scpi = None
    shown = None                            # None: nothing shown yet, start with the whole ring
    try:
        while True:
            try:
                if scpi is None:
                    port = find_port()
                    scpi = Scpi(port) if port is not None else None
                if scpi is not None:
                    text = scpi.query("LOG:ALL?" if shown is None else "LOG?")
                    text = new_text(shown or b"", text)
                    show(text)
                    shown = ((shown or b"") + text)[-2 * LOG_SIZE:]
            except Gone:                    # resetting or gone: look for it again
                if scpi is not None:
                    scpi.close()
                scpi = None
            time.sleep(LOG_POLL_S)
    except KeyboardInterrupt:
        pass


def cmd_fault(args):
    scpi = connect()
    text = scpi.query("SYST:FAUL?")
    if text == "":
        scpi.check("SYST:FAUL?")
        print("no fault recorded")
        return
    record = dict(pair.split("=", 1) for pair in text.split(","))
    image_id, ipsr = int(record.pop("IMAGE_ID"), 16), int(record.pop("IPSR"))
    name = EXCEPTION_NAMES.get(ipsr, f"exception {ipsr}")
    flashed = struct.unpack("<I", read_memory(scpi, APP_BASE + 4 * ID_WORD, 4))[0]
    age = "the image in flash now" if image_id == flashed else f"not the image in flash now ({flashed})"
    print(f"fault: {name} in image {image_id}, {age}")
    for field, value in record.items():
        print(f"  {field.lower():<4} 0x{value}")
    if args.clear:
        scpi.command("SYST:FAUL:CLE")
        scpi.check("SYST:FAUL:CLE")
        print("cleared")


def cmd_press(args):
    scpi = connect()
    command = f"SYST:KEY {args.button.upper()}" + (f",{LONG_PRESS_MS}" if args.long else "")
    scpi.command(command)
    scpi.check(command)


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
    sub.add_parser("ls").set_defaults(func=cmd_ls)
    get = sub.add_parser("get")
    get.add_argument("name")
    get.add_argument("-o", "--output", help="write to this file instead of stdout")
    get.set_defaults(func=cmd_get)
    put = sub.add_parser("put")
    put.add_argument("file")
    put.add_argument("--as", dest="name", help="the name on the disk; the file's own name by default")
    put.set_defaults(func=cmd_put)
    fmt = sub.add_parser("format")
    fmt.add_argument("--delete-all-files", action="store_true",
                     help="required: formatting loses every file on the plate's disk")
    fmt.set_defaults(func=cmd_format)
    dump = sub.add_parser("dump")
    dump.add_argument("dir")
    dump.set_defaults(func=cmd_dump)
    flash = sub.add_parser("flash")
    flash.add_argument("file")
    flash.set_defaults(func=cmd_flash)
    flash_loader = sub.add_parser("flash-loader")
    flash_loader.add_argument("file")
    flash_loader.set_defaults(func=cmd_flash_loader)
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
    scpi = sub.add_parser("scpi")
    scpi.add_argument("lines", nargs="+", metavar="LINE", help="a line of fw/app/scpi.h, without its LF")
    scpi.add_argument("-o", "--output", help="write the block answers here, one after another")
    scpi.set_defaults(func=cmd_scpi)
    args = parser.parse_args()
    try:
        args.func(args)
    except Gone as error:
        sys.exit(str(error))


if __name__ == "__main__":
    main()
