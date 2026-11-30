#!/usr/bin/env python3
"""Turn the pictures of the screen renderer into PNG, as it is and four times bigger (make screens).

  python3 tools/screens/png.py build/screens

Every .ppm in the directory becomes <name>.png, 160 x 80, one pixel of the plate's panel to one pixel of the image,
and <name>-4x.png, the same pixels four times wider and taller, which is the size the clickable prototype
(tools/ui-prototype.html) draws them at.
"""

import glob
import os
import struct
import sys
import zlib

SCALE = 4


def read_ppm(path):
    """Width, height and the rows of an 8-bit binary PPM, as tools/screens/screens.c writes it."""
    with open(path, 'rb') as f:
        data = f.read()
    fields = []
    i = 0
    while len(fields) < 4:                      # P6, width, height, maximum value
        while data[i:i + 1].isspace():
            i += 1
        j = i
        while not data[j:j + 1].isspace():
            j += 1
        fields.append(data[i:j])
        i = j
    if fields[0] != b'P6' or fields[3] != b'255':
        sys.exit('%s is not an 8-bit binary PPM' % path)
    w, h = int(fields[1]), int(fields[2])
    pixels = data[i + 1:]
    if len(pixels) != w * h * 3:
        sys.exit('%s: %d bytes of pixels, not %d' % (path, len(pixels), w * h * 3))
    return w, h, [pixels[y * w * 3:(y + 1) * w * 3] for y in range(h)]


def write_png(path, w, h, rows):
    """Truecolour 8-bit PNG; every row is filtered as it is, which the deflate below packs well enough."""
    def chunk(tag, body):
        return struct.pack('>I', len(body)) + tag + body + struct.pack('>I', zlib.crc32(tag + body))

    raw = b''.join(b'\x00' + row for row in rows)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n'
                + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(raw, 9))
                + chunk(b'IEND', b''))


def main():
    directory = sys.argv[1] if len(sys.argv) > 1 else '.'
    names = sorted(glob.glob(os.path.join(directory, '*.ppm')))
    if not names:
        sys.exit('no .ppm in %s' % directory)
    for ppm in names:
        w, h, rows = read_ppm(ppm)
        base = ppm[:-len('.ppm')]
        write_png(base + '.png', w, h, rows)
        big = [b''.join(row[x * 3:x * 3 + 3] * SCALE for x in range(w)) for row in rows]
        write_png(base + '-4x.png', w * SCALE, h * SCALE, [row for row in big for _ in range(SCALE)])
        print('%s.png, %s-4x.png: %u x %u' % (base, base, w, h))


if __name__ == '__main__':
    main()
