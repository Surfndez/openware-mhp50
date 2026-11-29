#!/usr/bin/env python3
"""Print printable ASCII strings (len>=N) with absolute addresses. Usage: strs.py BIN BASE_HEX [N]"""
import sys, re
data = open(sys.argv[1], 'rb').read(); base = int(sys.argv[2], 16)
n = int(sys.argv[3]) if len(sys.argv) > 3 else 4
for m in re.finditer(rb'[\x20-\x7e\t\r\n]{%d,}' % n, data):
    print('%08x %r' % (base + m.start(), m.group().decode()))
