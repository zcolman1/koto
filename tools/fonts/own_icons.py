#!/usr/bin/env python3
"""The icons Phosphor has no glyph for, as a font on Phosphor's own metrics (gen.sh converts both into one).

    own_icons.py <out.ttf> <out cp.txt>

cp.txt gets a "name HEX" line for each icon, as gen.sh's Phosphor lists. The code points are above Phosphor's.
tidal-logo: TIDAL's mark, four touching diamonds, three in a row and one under the middle one.
"""
import sys

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

EM, ASCENT, DESCENT = 1024, 960, -64  # Phosphor's: an icon's square is 0..1024 by -64..960


def diamonds(centres, r):
    pen = TTGlyphPen(None)
    for x, y in centres:
        pen.moveTo((x, y + r))
        for p in ((x + r, y), (x, y - r), (x - r, y)):
            pen.lineTo(p)
        pen.closePath()
    return pen.glyph()


R = 128
ICONS = {"tidal-logo": (0xF8E0, diamonds([(512 - 2 * R, 448 + R), (512, 448 + R), (512 + 2 * R, 448 + R), (512, 448 - R)], R))}


def main(ttf, cp):
    names = [".notdef", *ICONS]
    fb = FontBuilder(EM, isTTF=True)
    fb.setupGlyphOrder(names)
    fb.setupCharacterMap({code: name for name, (code, _) in ICONS.items()})
    glyphs = {".notdef": TTGlyphPen(None).glyph(), **{name: g for name, (_, g) in ICONS.items()}}
    fb.setupGlyf(glyphs)
    fb.setupHorizontalMetrics({n: (EM, getattr(glyphs[n], "xMin", 0)) for n in names})
    fb.setupHorizontalHeader(ascent=ASCENT, descent=DESCENT)
    fb.setupNameTable({"familyName": "koto icons", "styleName": "Regular"})
    fb.setupOS2(sTypoAscender=ASCENT, sTypoDescender=DESCENT, usWinAscent=ASCENT, usWinDescent=-DESCENT)
    fb.setupPost()
    fb.save(ttf)
    with open(cp, "w") as f:
        f.writelines(f"{name} {code:X}\n" for name, (code, _) in ICONS.items())


if __name__ == "__main__":
    main(*sys.argv[1:])
