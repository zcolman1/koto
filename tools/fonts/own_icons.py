#!/usr/bin/env python3
"""The icons Phosphor has no glyph for, or none we use, as a font on Phosphor's own metrics (gen.sh converts both into
one; a name here wins over Phosphor's in every weight).

    own_icons.py <out.ttf> <out cp.txt>

cp.txt gets a "name HEX" line for each icon, as gen.sh's Phosphor lists. The code points are above Phosphor's.
tidal-logo: TIDAL's mark, four touching diamonds, three in a row and one under the middle one.
spotify-logo: Spotify's own icon (the disc and its three tapered waves), from Spotify's design guidelines
(https://developer.spotify.com/documentation/design, as Simple Icons 16.41.0 has it), in place of Phosphor's
drawing, on the square Phosphor's disc had.
"""
import sys

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.svgLib.path import parse_path

EM, ASCENT, DESCENT = 1024, 960, -64  # Phosphor's: an icon's square is 0..1024 by -64..960


def diamonds(centres, r):
    pen = TTGlyphPen(None)
    for x, y in centres:
        pen.moveTo((x, y + r))
        for p in ((x + r, y), (x, y - r), (x - r, y)):
            pen.lineTo(p)
        pen.closePath()
    return pen.glyph()


def svg(d, box, left, top, size):
    """An SVG path on a box x box view (y down), drawn as a size x size square whose top left is (left, top)."""
    pen = TTGlyphPen(None)
    s = size / box
    parse_path(d, TransformPen(Cu2QuPen(pen, max_err=1, reverse_direction=True), (s, 0, 0, -s, left, top)))
    return pen.glyph()


SPOTIFY = ("M12 0C5.4 0 0 5.4 0 12s5.4 12 12 12 12-5.4 12-12S18.66 0 12 0zm5.521 17.34c-.24.359-.66.48-1.021.24"
           "-2.82-1.74-6.36-2.101-10.561-1.141-.418.122-.779-.179-.899-.539-.12-.421.18-.78.54-.9 4.56-1.021 8.52-.6 "
           "11.64 1.32.42.18.479.659.301 1.02zm1.44-3.3c-.301.42-.841.6-1.262.3-3.239-1.98-8.159-2.58-11.939-1.38-.479"
           ".12-1.02-.12-1.14-.6-.12-.48.12-1.021.6-1.141C9.6 9.9 15 10.561 18.72 12.84c.361.181.54.78.241 1.2zm.12-3.36"
           "C15.24 8.4 8.82 8.16 5.16 9.301c-.6.179-1.2-.181-1.38-.721-.18-.601.18-1.2.72-1.381 4.26-1.26 11.28-1.02 "
           "15.721 1.621.539.3.719 1.02.419 1.56-.299.421-1.02.599-1.559.3z")

R = 128
ICONS = {
    "tidal-logo": (0xF8E0, diamonds([(512 - 2 * R, 448 + R), (512, 448 + R), (512 + 2 * R, 448 + R), (512, 448 - R)], R)),
    "spotify-logo": (0xF8E1, svg(SPOTIFY, 24, 96, 864, 832)),  # Phosphor's disc: x 96..928, y 32..864
}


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
