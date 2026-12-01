#!/usr/bin/env python3
"""Follow the log the plate broadcasts over Bluetooth (a BTLOG=1 build, fw/app/ble_log.c).

  btlog.py                            Ctrl-C stops

Scans passively on hci0 through a raw HCI socket (root), with the controller's duplicate filter off, and
prints the log text the plate's advertising packets carry, in order, to stdout. Where packets were missed
it prints [lost N bytes], with ": ring overflow" when the plate itself had to skip bytes its ring had
overwritten. Positions jump back only when the plate starts again. A packet that says the ring was kept (a reset)
sends the ring again: the bytes already printed are dropped. One that says the ring was emptied (a power-up)
begins a new log: [power-up] is printed and the new log is printed from its start, with [lost N bytes] for
whatever of it was missed; when more of it was missed than the whole previous log, only [lost N bytes] shows. The packet layout is described in fw/app/ble_log.c.

bleak and BlueZ are not used: this BlueZ has no advertisement monitor, and the kernel scans with the
controller's duplicate filter on, which drops the later packets of an address. bluetoothd may still
reconfigure the scan: when nothing comes from the plate for SILENT_S, the scan is set up again.
"""

import codecs
import signal
import socket
import struct
import sys
import time

TAG = ord("M")                                      # TAG in fw/app/ble_log.c
TAG_SKIPPED = 0x80
COMPANY_ID = 0xFFFF
POS_MOD = 1 << 24
HEADER = 8                                          # AD type, company, tag, pos, new

HCI_DEV = 0
SOL_HCI = 0
HCI_FILTER = 2
HCI_COMMAND_PKT = 0x01
HCI_EVENT_PKT = 0x04
EVT_CMD_COMPLETE = 0x0E
EVT_LE_META = 0x3E
LE_ADVERTISING_REPORT = 0x02
OGF_LE = 0x08
OCF_LE_SET_SCAN_PARAMETERS = 0x000B
OCF_LE_SET_SCAN_ENABLE = 0x000C
SCAN_INTERVAL = 0x0010                              # 0.625 ms units: 10 ms, the window as long, so it never stops
AD_MANUFACTURER = 0xFF

SILENT_S = 2.0
COMMAND_TIMEOUT_S = 1.0


def hci_command(sock, ocf, params):
    """Send an LE command and wait for its Command Complete; returns the status, None without an answer."""
    opcode = OGF_LE << 10 | ocf
    sock.send(struct.pack("<BHB", HCI_COMMAND_PKT, opcode, len(params)) + params)
    deadline = time.monotonic() + COMMAND_TIMEOUT_S
    while time.monotonic() < deadline:
        try:
            event = sock.recv(260)
        except socket.timeout:
            continue
        # event: packet type, event code, length, then for Command Complete: ncmd, opcode, status
        if len(event) >= 7 and event[1] == EVT_CMD_COMPLETE and struct.unpack_from("<H", event, 4)[0] == opcode:
            return event[6]
    return None


def scan_start(sock):
    """Passive scan without the duplicate filter; scanning must be off while its parameters change."""
    hci_command(sock, OCF_LE_SET_SCAN_ENABLE, bytes([0, 0]))    # fails harmlessly when it is off already
    status = hci_command(sock, OCF_LE_SET_SCAN_PARAMETERS,
                         struct.pack("<BHHBB", 0, SCAN_INTERVAL, SCAN_INTERVAL, 0, 0))
    if status != 0:
        print(f"btlog: LE Set Scan Parameters: status {status}", file=sys.stderr, flush=True)
    status = hci_command(sock, OCF_LE_SET_SCAN_ENABLE, bytes([1, 0]))
    if status != 0:
        print(f"btlog: LE Set Scan Enable: status {status}", file=sys.stderr, flush=True)


def advertising_data(event):
    """The data of every report in an LE Advertising Report event."""
    if len(event) < 5 or event[1] != EVT_LE_META or event[3] != LE_ADVERTISING_REPORT:
        return
    at = 5                                          # type, code, length, subevent, number of reports
    for _ in range(event[4]):
        # event type, address type, address (6), data length, data, RSSI
        if at + 9 > len(event):
            return
        length = event[at + 8]
        yield event[at + 9:at + 9 + length]
        at += 9 + length + 1


def log_packet(data, tag):
    """(skipped, pos, new, bytes) of our packet in advertising data, or None."""
    at = 0
    while at + 1 < len(data):
        length = data[at]
        if length == 0:
            return None
        field = data[at + 1:at + 1 + length]
        if (len(field) == length and length >= HEADER and field[0] == AD_MANUFACTURER
                and struct.unpack_from("<H", field, 1)[0] == COMPANY_ID and (field[3] & ~TAG_SKIPPED) == tag):
            pos = field[4] | field[5] << 8 | field[6] << 16
            return bool(field[3] & TAG_SKIPPED), pos, field[7] != 0, field[HEADER:]
        at += 1 + length
    return None


class Log:
    """The plate's log put back together from packets: each carries bytes from a position in its ring."""

    def __init__(self):
        self.expected = None                        # the position of the next byte to print
        self.last = None                            # (pos, new) of the last packet: each one is heard several times
        self.decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
        self.line_start = True

    def write(self, text):
        sys.stdout.write(text)
        sys.stdout.flush()
        if text:
            self.line_start = text.endswith("\n")

    def mark(self, text):
        self.write(("" if self.line_start else "\n") + f"[{text}]\n")

    def add(self, skipped, pos, new_log, data):
        if self.expected is None:
            self.expected = pos
        diff = (pos - self.expected + POS_MOD // 2) % POS_MOD - POS_MOD // 2
        # Back to another position than the last packet's: the plate started again. A start that emptied the ring
        # (so also the first packet that says so after packets of a kept one) began a new log, counted from 0.
        if new_log and self.last is not None and (not self.last[1] or (diff < 0 and pos != self.last[0])):
            self.mark("power-up")
            self.decoder.reset()
            self.expected, diff = 0, pos
        self.last = (pos, new_log)
        if diff > 0:
            self.mark(f"lost {diff} bytes" + (": ring overflow" if skipped else ""))
            self.expected, diff = pos, 0
        fresh = data[-diff:] if diff < 0 else data  # behind with the ring kept: the bytes already printed are dropped
        if fresh:
            self.write(self.decoder.decode(fresh))
            self.expected = (self.expected + len(fresh)) % POS_MOD


def main():
    # ssh closes the session with SIGHUP: leave through finally, so that the scan is switched off.
    signal.signal(signal.SIGHUP, lambda *_: sys.exit(0))
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))

    sock = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_RAW, socket.BTPROTO_HCI)
    sock.bind((HCI_DEV,))
    # struct hci_ufilter: packet types, events 0-63, opcode (0: any), padded to 16 bytes; the kernel wants all 16
    events = 1 << EVT_CMD_COMPLETE | 1 << EVT_LE_META
    sock.setsockopt(SOL_HCI, HCI_FILTER,
                    struct.pack("<IIIH2x", 1 << HCI_EVENT_PKT, events & 0xFFFFFFFF, events >> 32, 0))
    sock.settimeout(0.5)

    log = Log()
    print(f"btlog: listening on hci{HCI_DEV} for the plate", file=sys.stderr, flush=True)
    try:
        scan_start(sock)
        heard = time.monotonic()
        silent = False
        while True:
            try:
                event = sock.recv(260)
            except socket.timeout:
                event = b""
            for data in advertising_data(event):
                packet = log_packet(data, TAG)
                if packet is not None:
                    log.add(*packet)
                    heard, silent = time.monotonic(), False
            if time.monotonic() - heard >= SILENT_S:
                if not silent:
                    print(f"btlog: nothing from the plate for {SILENT_S:.0f} s, setting the scan up again",
                          file=sys.stderr, flush=True)
                silent = True
                scan_start(sock)
                heard = time.monotonic()
    except KeyboardInterrupt:
        pass
    finally:
        try:
            hci_command(sock, OCF_LE_SET_SCAN_ENABLE, bytes([0, 0]))
        except OSError:
            pass


if __name__ == "__main__":
    main()
