# Usage: python3 -I strs.py FILE.bin BASEHEX [MINLEN]
# Prints printable ASCII strings with absolute addresses (base + offset).
import sys, re
d = open(sys.argv[1], 'rb').read(); base = int(sys.argv[2], 16); n = int(sys.argv[3]) if len(sys.argv) > 3 else 6
for m in re.finditer(rb'[\x20-\x7e\t\r\n]{%d,}' % n, d):
    print('%08x %s' % (base + m.start(), m.group().decode().replace('\r', '\\r').replace('\n', '\\n')))
