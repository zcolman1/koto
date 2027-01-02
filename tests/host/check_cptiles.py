#!/usr/bin/env python3
"""Host check: the Control Panel's pages in Settings: the counts, tiles and widgets added, removed and dragged, and which
of the widgets chosen have room in the panel, as the panel itself then shows."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import sys
import tempfile

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tests/host"))
from check_buttons import Rig  # noqa: E402

NO_ROOM = "No room in this layout"


def dumps(out):
    """Each dumpg of a run: [(y, x, text)], top to bottom."""
    return [sorted((int(y), int(x), t) for x, y, t in re.findall(r"^dumpg: (-?\d+) (-?\d+) \d+ \d+ (.*)$", part, re.M))
            for part in out.split("dumpg: end\n")[:-1]]


def texts(dump):
    return [t for _, _, t in dump]


def beside(dump, name):
    """What is at the right of a row's name."""
    y = next(y for y, _, t in dump if t == name)
    return [t for y2, x, t in dump if abs(y2 - y) < 12 and x > 200 and t != name]


def pref(d, key):
    return next((l.split("=", 1)[1] for l in (d / "settings.ini").read_text().splitlines() if l.startswith(key + "=")), None)


def check_main(rig):
    """The counts lead to the two lists and follow the layout; Back shows them as they are now."""
    out, _ = rig.play(["go cptiles", "wait 500", "dumpg", "tapon Full screen", "wait 500", "dumpg", "tapon Volume slider", "wait 500",
                       "dumpg", "tapon Tiles", "wait 900", "tapon Night mode", "wait 500", "dumpg", "back", "wait 900", "dumpg",
                       "tapon Widgets", "wait 900", "dumpg"])
    drop, full, no_volume, tiles, back, widgets = dumps(out)
    assert "6 of 8" in beside(drop, "Tiles") and "1 of 2 fit" in beside(drop, "Widgets"), drop
    assert "Volume slider" not in texts(drop) and "Volume slider" in texts(full), (drop, full)
    assert "1 of 2 fit" in beside(full, "Widgets") and "2 shown" in beside(no_volume, "Widgets"), (full, no_volume)
    y = {t: y for y, _, t in tiles}  # scrolled to the row tapped: the count is above
    assert y["Night mode"] > y["MORE TILES"] and "5 of 8" in beside(back, "Tiles"), (tiles, back)
    assert "Up next" in texts(widgets) and NO_ROOM not in texts(widgets), widgets
    print("ok: the main page's counts, in each layout and after a change")


def check_tiles(rig):
    """A tap takes a tile off or adds it last, up to what the rows hold; the last one stays."""
    out, d = rig.play(["go cp-tiles", "wait 500", "tapon Lock now", "wait 500", "tapon Sleep timer", "wait 500"])
    assert pref(d, "cpanel.tiles_order") == "dark,bt,wifi,eq,night,locknow", out
    out, d = rig.play(["go cp-tiles", "wait 500", "dumpg", "tapon Shuffle", "wait 300", "dumpg"],
                      "cpanel.rows=1\ncpanel.tiles_order=dark,bt,wifi,eq\n")
    before, after = map(texts, dumps(out))
    assert "4 of 4" in before and any("shows up to 4 tiles" in t for t in after), (before, after)
    assert pref(d, "cpanel.tiles_order") == "dark,bt,wifi,eq", out
    out, d = rig.play(["go cp-tiles", "wait 500", "tapon Dark mode", "wait 300", "dumpg"], "cpanel.tiles_order=dark\n")
    assert "Keep at least one tile" in texts(dumps(out)[0]) and pref(d, "cpanel.tiles_order") == "dark", out
    out, d = rig.play(["go cp-tiles", "wait 500", "tapon Rows", "wait 500", "sheettap 1 row \u00b7 4 tiles", "wait 700", "dumpg"])
    assert "4 of 4" in texts(dumps(out)[0]) and pref(d, "cpanel.tiles_order") == "dark,bt,wifi,sleep", out
    print("ok: tiles added and removed, no more than fit and not the last")


def check_widgets(rig):
    """A widget without room says so, and so does adding one; dragged up, it is the one the panel shows."""
    first = dumps(rig.play(["go cp-widgets", "wait 500", "dumpg"])[0])[0]
    y = {t: y for y, _, t in first}
    assert "1 of 2 fit" in y and y["Battery"] < y[NO_ROOM] < y["Battery"] + 50, first
    drag = f"drag 436 {y['Battery'] + 20} 436 {y['Up next'] - 20} 500"
    out, d = rig.play(["go cp-widgets", "wait 500", drag, "wait 600", "dumpg", "tapon Storage", "wait 300", "dumpg",
                       "go home", "wait 500", "panel open", "wait 900", "dumpg"])
    moved, added, panel = dumps(out)
    y = {t: y for y, _, t in moved}
    assert y["Battery"] < y["Up next"] < y[NO_ROOM], moved
    assert pref(d, "cpanel.widgets") == "battery,upnext,storage", out
    assert "Up next" not in texts(added) and NO_ROOM in texts(added), added  # its row is out of view: a message
    assert "Battery" in texts(panel) and "Up next" not in texts(panel), panel
    out, d = rig.play(["go cp-widgets", "wait 500", "tapon Up next", "wait 500", "dumpg"], "cpanel.widgets=upnext\n")
    assert pref(d, "cpanel.widgets") == "none" and "Shown" not in texts(dumps(out)[0]), out
    print("ok: widgets with no room say so, and the order is what the panel shows")


def check_fit(rig):
    """The count is the panel's own, in every layout."""
    def one(layout):
        full, rows, bar, volume = layout
        prefs = f"cpanel.full={full}\ncpanel.rows={rows}\ncpanel.slider={bar}\ncpanel.volume={volume}\ncpanel.widgets=storage,battery,sleep,output\n"
        out, _ = rig.play(["go cptiles", "wait 500", "dumpg", "go home", "wait 500", "panel open", "wait 900", "dumpg"], prefs)
        page, panel = dumps(out)
        said = next(t for t in beside(page, "Widgets") if t[0].isdigit())
        shown = sum(t.split(" \u00b7 ")[0] in ("Storage", "Battery", "Sleep timer", "Output") for t in texts(panel))  # "Sleep timer \u00b7 Off"
        assert said == (f"{shown} of 4 fit" if shown < 4 else "4 shown"), (layout, said, shown, panel)
        return shown

    layouts = [(f, r, b, v) for f in (0, 1) for r in (1, 2, 3) for b in ("line", "bar") for v in ((0, 1) if f else (1,))]
    with ThreadPoolExecutor(max_workers=4) as pool:
        got = dict(zip(layouts, pool.map(one, layouts)))
    assert got[0, 2, "line", 1] == 1 and got[0, 3, "line", 1] == 0 and got[1, 1, "line", 0] >= 3, got
    print("ok: the widgets said to fit are those the panel shows, in", len(layouts), "layouts")


def main():
    with tempfile.TemporaryDirectory(prefix="r1cptiles-") as tmp:
        rig = Rig(Path(tmp))
        with ThreadPoolExecutor(4) as pool:
            for done in [pool.submit(c, rig) for c in (check_main, check_tiles, check_widgets, check_fit)]:
                done.result()


if __name__ == "__main__":
    main()
