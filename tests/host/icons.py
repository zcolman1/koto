"""Phosphor icon glyphs for the host checks: the same strings the app draws.

glyph("caret-left") returns the character the ICON_CARET_LEFT macro in
src/ui/fonts/icons.h holds (U+E138). The checks compare it against label text,
so an icon changed in tools/fonts/icons.txt reaches them without an edit.
"""
from functools import lru_cache
from pathlib import Path
import re

ICONS_H = Path(__file__).resolve().parents[2] / "src/ui/fonts/icons.h"
DEFINE = re.compile(r'^#define ICON_([A-Z0-9_]+) "((?:[^"\\]|\\.)*)"', re.MULTILINE)


@lru_cache(maxsize=1)
def _table():
    table = {}
    for name, escapes in DEFINE.findall(ICONS_H.read_text()):
        # The C string is UTF-8 bytes written as \xNN escapes: unescape to one
        # character per byte, then decode the bytes.
        raw = bytes(escapes, "latin1").decode("unicode_escape").encode("latin1")
        table[name] = raw.decode("utf-8")
    return table


def glyph(name):
    """The icon for a Phosphor name such as "caret-left" or "skip-forward"."""
    key = name.upper().replace("-", "_")
    try:
        return _table()[key]
    except KeyError:
        raise KeyError(f"no icon '{name}' in {ICONS_H}") from None
