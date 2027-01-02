#!/usr/bin/env python3
"""Host check: settings for how playback and the bars behave: the volume step (a press, not a hold), Previous without its
restart, Pause on unplug, the rewind after a pause, the time left on Now Playing and what the status bar shows."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import shutil
import sqlite3
import sys
import tempfile
import time

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tests/host"))
from check_buttons import PLAY, Rig, press, values as lines  # noqa: E402


def values(out, name):
    """As check_buttons', without the mixer's own "volume: write ..." lines (a computer has none of the R1's)."""
    return [v for v in lines(out, name) if not v.startswith("write ")]


def ini(d):
    return (d / "settings.ini").read_text().splitlines()


def check_volume_step(rig):
    script = [*press("volup"), "wait 200", "volume", *press("voldown"), "wait 200", "volume"]
    assert values(rig.play(script)[0], "volume") == ["31", "30"]
    out, d = rig.play(["go sound", "wait 500", "tapon Volume step", "wait 500", "sheettap 5", "wait 500", "dump", *script])
    assert "volume.step=5" in ini(d) and values(out, "volume") == ["35", "30"], out
    # Held: 5 for the press, then 1 at each repeat, some 11 in 700 ms (by 5 they would be at 85).
    out, _ = rig.play([*press("volup", 700), "wait 200", "volume"], "volume.step=5\n")
    assert 38 < int(values(out, "volume")[0]) < 60, out
    # Neither past the cap nor under 0.
    out, _ = rig.play(["sound-set max 32", *script[:4], "volume"], "volume.step=5\n")
    assert values(out, "volume")[0] == "32", out
    out, _ = rig.play([*press("voldown") * 7, "wait 200", "volume"], "volume.step=5\n")
    assert values(out, "volume") == ["0"], out
    print("ok: a press moves the volume by the step chosen, a hold by 1, within 0 and the most allowed")


def check_previous(rig):
    script = [*PLAY, *press("next"), "wait 1000", "mini", "seek 60000", "wait 800", *press("prev"), "wait 1200", "mini"]
    assert values(rig.play(script)[0], "mini") == ["Track 2", "Track 2"]
    out, d = rig.play(["go controls", "wait 500", "tapon Previous restarts song", "wait 300", *script])
    assert "player.prev_restart=0" in ini(d) and values(out, "mini") == ["Track 2", "Track 1"], out
    # Now Playing's button too.
    out, _ = rig.play([*script[:-5], "np", "wait 700", "tap 148 644", "wait 1200", "mini"], "player.prev_restart=0\n")
    assert values(out, "mini") == ["Track 2", "Track 1"], out
    print("ok: Previous restarts a song after a few seconds, and always goes back with that off")


def check_unplug(rig):
    script = ["jack 1", "wait 200", *PLAY, "jack 0", "wait 700", "playing", "jack 1", "wait 900", "playing"]
    assert values(rig.play(script)[0], "playing") == ["0", "1"]
    out, d = rig.play(["go sound", "wait 500", "setthere", "tapon Pause on unplug", "wait 300", "setthere", *script])
    assert "audio.pause_on_unplug=0" in ini(d) and values(out, "playing") == ["1", "1"], out
    resume = re.findall(r"^setthere: \d+ (\d) (\d) Resume on plug in$", out, re.M)
    assert resume == [("1", "1"), ("0", "0")], out  # nothing to resume: dim, and the search leaves it out
    # Require output pauses all the same, and then it resumes.
    out, _ = rig.play(script, "audio.pause_on_unplug=0\naudio.require_output=1\n")
    assert values(out, "playing") == ["0", "1"], out
    print("ok: unplugging goes on playing with Pause on unplug off, unless an output is required")


def check_time_left(rig):
    np = ["np", "wait 900", "dump", "back", "wait 600"]
    out, d = rig.play([*PLAY, "seek 60000", "wait 300", *press("play"), "wait 600", *np, "go npset", "wait 500",
                       "tapon Show time left", "wait 300", *np])
    times = re.findall(r"^dump: \d+ (\u2212?\d+:\d\d)$", out, re.M)
    assert "np.time_left=1" in ini(d), out
    assert "3:00" in times and [t for t in times if re.fullmatch("\u2212(2:00|1:5\\d)", t)], (times, out)
    assert times.index("3:00") < next(i for i, t in enumerate(times) if t[0] == "\u2212"), times
    assert times.count("3:00") == 1, times
    print("ok: Now Playing shows a song's length, or what is left of it")


def check_status_bar(rig):
    # The panel's dump has the bar on it: its labels are in its first 50 rows.
    bar = ["battery 73 0", "wait 100", "panel open", "wait 900", "dumpg", "panel close", "wait 700"]

    def shown(out):
        return [[t for y, t in re.findall(r"^dumpg: -?\d+ (-?\d+) -?\d+ -?\d+ (.*)$", part, re.M) if int(y) < 50]
                for part in out.split("dumpg: end")[:-1]]
    out, d = rig.play([*bar, "go display", "wait 500", "tapon Battery percentage", "wait 300", *bar,
                       "reveal Status bar", "wait 200", "dumpg", "reveal Appearance", "wait 200"])
    first, second = shown(out)[:2]
    assert "73" in first and "30" in first and "73" not in second and "30" in second, (first, second)
    assert "status.battery_pct=0" in ini(d), ini(d)
    out, _ = rig.play(bar, "status.battery_pct=0\nstatus.volume=0\n")
    assert "73" not in shown(out)[0] and "30" not in shown(out)[0], shown(out)
    print("ok: the battery's percentage and the volume leave the status bar, at once and from the start")


def check_rewind(rig):
    """A book paused over an hour ago goes back 10 s, 30 s or not at all. Last: it leaves a book's place in the library."""
    book = ["go books", "wait 500", "tapon The Book", "await playing 1 30000", "wait 300", *press("play"),
            "await playing 0 30000", "wait 500"]

    def db(d):
        return next(d.rglob("user.db"))
    _, d = rig.play(book)
    home = rig.base / db(d).relative_to(d)
    shutil.copy(db(d), home)
    for choice, want in ((None, 90000), ("30 s", 70000), ("Off", 100000)):
        with sqlite3.connect(home) as c:
            c.execute("update books set pos_ms = 100000, paused_at = ?", (int(time.time()) - 4000,))
        pick = ["go controls", "wait 500", "tapon Rewind after a pause", "wait 500", f"sheettap {choice}", "wait 500"]
        out, d = rig.play([*(pick if choice else []), *book])
        with sqlite3.connect(db(d)) as c:
            at = c.execute("select pos_ms from books").fetchone()[0]
        assert want <= at < want + 9000, (choice, at, out)
    assert "book.rewind=off" in ini(d), ini(d)
    print("ok: a book goes back as far as chosen after a pause")


def main():
    with tempfile.TemporaryDirectory(prefix="r1options-") as tmp:
        rig = Rig(Path(tmp))
        with ThreadPoolExecutor(5) as pool:
            for done in [pool.submit(c, rig) for c in (check_volume_step, check_previous, check_unplug, check_time_left, check_status_bar)]:
                done.result()
        check_rewind(rig)


if __name__ == "__main__":
    main()
