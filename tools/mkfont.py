#!/usr/bin/env python3
"""Generate fw/app/fonts.c and fw/app/fonts.h, the screen fonts, from the sources in vendor/fonts/.

  python3 tools/mkfont.py          (make fonts)

Each font is a pixel-drawn BDF font taken as it is: the text font with every glyph of printable ASCII, the big font
of the temperature with the digits only. A glyph becomes a 1-bit bitmap cropped to its ink, with its offset from the
pen and the baseline and its advance. The font's ascent and descent are the BDF FONT_ASCENT and FONT_DESCENT: a line
of text is ascent + descent pixels high, its baseline ascent pixels down.
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'vendor', 'fonts')
OUT_C = os.path.join(ROOT, 'fw', 'app', 'fonts.c')
OUT_H = os.path.join(ROOT, 'fw', 'app', 'fonts.h')

ASCII = ''.join(chr(c) for c in range(0x20, 0x7F))
# The big font carries only what the big number of the screen is made of (docs/UI.md 2): no letters, no punctuation
# besides the minus and the dot.
DIGITS = '0123456789-. '

TER = 'SIL OFL 1.1, vendor/fonts/Terminus-OFL.TXT'

# name, file, character set, source and licence for the header comment
FONTS = [
    ('ter12b', 'ter-u12b.bdf', ASCII, 'Terminus Bold 6x12', TER),
    ('ter32b', 'ter-u32b.bdf', DIGITS, 'Terminus Bold 16x32', TER),
]


class Glyph:
    def __init__(self, w, h, xoff, yoff, adv, rows):
        self.w, self.h, self.xoff, self.yoff, self.adv, self.rows = w, h, xoff, yoff, adv, rows


def trim(rows):
    """Crops blank rows and columns; returns (rows, dx, dy) of the cropped box in the uncropped one."""
    h = len(rows)
    w = len(rows[0]) if rows else 0
    ys = [y for y in range(h) if '#' in rows[y]]
    if not ys:
        return [], 0, 0
    xs = [x for x in range(w) if any(rows[y][x] == '#' for y in range(h))]
    y0, y1, x0, x1 = ys[0], ys[-1], xs[0], xs[-1]
    return [rows[y][x0:x1 + 1] for y in range(y0, y1 + 1)], x0, y0


def load_bdf(path):
    """All glyphs of a BDF font by code point, cropped to their ink, and the font's ascent and descent."""
    glyphs = {}
    ascent = descent = None
    with open(path, encoding='latin-1') as f:
        lines = f.read().splitlines()
    i = 0
    while i < len(lines):
        if lines[i].startswith('FONT_ASCENT'):
            ascent = int(lines[i].split()[1])
        elif lines[i].startswith('FONT_DESCENT'):
            descent = int(lines[i].split()[1])
        elif lines[i].startswith('STARTCHAR'):
            enc = adv = bbx = None
            rows = []
            i += 1
            while not lines[i].startswith('ENDCHAR'):
                t = lines[i]
                if t.startswith('ENCODING'):
                    enc = int(t.split()[1])
                elif t.startswith('DWIDTH'):
                    adv = int(t.split()[1])
                elif t.startswith('BBX'):
                    bbx = tuple(int(v) for v in t.split()[1:5])
                elif t.startswith('BITMAP'):
                    i += 1
                    while not lines[i].startswith('ENDCHAR'):
                        hexrow = lines[i].strip()
                        nbits = len(hexrow) * 4
                        v = int(hexrow, 16)
                        rows.append(''.join('#' if (v >> (nbits - 1 - b)) & 1 else '.' for b in range(nbits)))
                        i += 1
                    break
                i += 1
            if enc is not None and enc >= 0 and bbx:
                w, h, xo, yo = bbx
                cropped, dx, dy = trim([r[:w] for r in rows])
                if cropped:
                    tw, th = len(cropped[0]), len(cropped)
                    glyphs[enc] = Glyph(tw, th, xo + dx, yo + (h - dy - th), adv, cropped)
                else:
                    glyphs[enc] = Glyph(0, 0, 0, 0, adv, [])
        i += 1
    return glyphs, ascent, descent


def pack(rows, w, h):
    """Row-major bits, the first pixel in bit 0 of the first byte."""
    bits = [1 if rows[y][x] == '#' else 0 for y in range(h) for x in range(w)]
    out = []
    for k in range(0, len(bits), 8):
        out.append(sum(b << j for j, b in enumerate(bits[k:k + 8])))
    return out


def main():
    c = []
    h = []
    total = 0
    for name, file, chars, desc, lic in FONTS:
        glyphs, ascent, descent = load_bdf(os.path.join(SRC, file))
        missing = [ch for ch in chars if ord(ch) not in glyphs]
        if missing:
            sys.exit('%s has no glyph for %r' % (file, ''.join(missing)))
        bitmap = []
        entries = []
        for ch in chars:
            g = glyphs[ord(ch)]
            if not -128 <= g.xoff <= 127 or not -128 <= g.yoff <= 127 or g.w > 255 or g.h > 255 or g.adv > 255:
                sys.exit('%s %r: metrics out of range' % (name, ch))
            entries.append((ch, g.w, g.h, g.xoff, g.yoff, g.adv, len(bitmap)))
            bitmap += pack(g.rows, g.w, g.h)
        size_b = len(bitmap) + len(entries) * 8
        total += size_b
        c.append('/* %s (%s): %d glyphs, %d bytes of bitmap */' % (desc, lic, len(entries), len(bitmap)))
        c.append('static const uint8_t %s_bits[] = {' % name)
        for k in range(0, len(bitmap), 16):
            c.append('    ' + ', '.join('0x%02x' % b for b in bitmap[k:k + 16]) + ',')
        c.append('};')
        c.append('')
        c.append('static const struct font_glyph %s_glyphs[] = {' % name)
        for ch, w, gh, xo, yo, adv, off in entries:
            c.append("    { %-6s %2d, %2d, %3d, %3d, %2d, %4d },"
                     % ("'\\''," if ch == "'" else ("'\\\\'," if ch == '\\' else "'%s'," % ch), w, gh, xo, yo, adv, off))
        c.append('};')
        c.append('')
        c.append('const struct font font_%s = { %s_glyphs, %s_bits, %d, %d, %d };'
                 % (name, name, name, len(entries), ascent, descent))
        c.append('')
        h.append('extern const struct font font_%s;%s/* %s */' % (name, ' ' * (8 - len(name)), desc))

    header = '/* Generated by tools/mkfont.py from vendor/fonts/ (make fonts): do not edit. */\n'
    with open(OUT_H, 'w') as f:
        f.write(header + '''
/*
 * The screen fonts: 1-bit glyphs cropped to their ink. A glyph's bitmap is its w x h box row by
 * row, the first pixel in bit 0 of its first byte; its top left pixel is xoff right of the pen and its bottom row yoff
 * above the baseline (the BDF convention). A line of text is ascent + descent pixels high.
 */

#ifndef FONTS_H
#define FONTS_H

#include <stdint.h>

struct font_glyph {
    char ch;
    uint8_t w, h;
    int8_t xoff, yoff;
    uint8_t adv;                /* the pen moves this far after the glyph */
    uint16_t offset;            /* of the glyph's first byte in the font's bitmap */
};

struct font {
    const struct font_glyph *glyphs;
    const uint8_t *bitmap;
    uint8_t count;
    uint8_t ascent;             /* the baseline below the top of a line */
    uint8_t descent;            /* the bottom of a line below the baseline */
};

''' + '\n'.join(h) + '''

#endif
''')
    with open(OUT_C, 'w') as f:
        f.write(header + '''
/*
 * Sources and licences: vendor/fonts/. Terminus Bold is under the SIL Open Font License 1.1 (the glyphs below are
 * bitmaps of the Font Software, and the licence text is kept with it).
 */

#include "fonts.h"

''' + '\n'.join(c))
    print('%s, %s: %d bytes of glyph data'
          % (os.path.relpath(OUT_C, ROOT), os.path.relpath(OUT_H, ROOT), total))


if __name__ == '__main__':
    main()
