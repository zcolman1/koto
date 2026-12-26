#!/usr/bin/env python3
"""Host check: what the side buttons and the headphone remote do (Settings > Controls > Button actions): as they come,
a hold and a double press, a volume action moved to another button, the actions that are not a key's own, choices made
on the page and in the remote's sheet, and the reset. The timing's edges are in the unit suite's test_keybind.c."""
import os
from pathlib import Path
import re
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from concurrent.futures import ThreadPoolExecutor

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tests/host"))
from paced_pcm import PacedFifo  # noqa: E402

BIN = REPO / "build/host/koto"
RATE_44K = 44100 * 4
PLAY = ["go tracks", "wait 500", "tapon Track 1", "await playing 1 5000", "wait 300"]



def press(name, ms=60):
    return [f"key {name} down", f"wait {ms}", f"key {name} up"]


KEY_Y = {"power": 106, "volup": 257, "voldown": 349, "play": 500, "next": 592}  # the drawn buttons' middles


def drawn(png):
    """The drawn buttons in the accent colour, in a shot (8-bit RGB, no filters)."""
    data = Path(png).read_bytes()
    at = data.index(b"IDAT")
    raw = zlib.decompress(data[at + 4:at + 4 + int.from_bytes(data[at - 4:at], "big")])

    def lit(y):
        r, _, b = raw[y * 1441 + 1 + 3 * 476:][:3]
        return b > r + 40
    return [name for name, y in KEY_Y.items() if lit(y)]


def values(out, name):
    return re.findall(rf"^{name}: (.*)$", out, re.M)


class Rig:
    """A library of three long tracks and a book; more: an album by someone else, a playlist and a station too; loose: a
    song with no tags in a folder of its own. Each run
    has its own state directory and copy of the databases."""

    def __init__(self, base, more=False, loose=False):
        self.base = base
        self.music = base / "music"
        self.music.mkdir()
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_KEYS="/nonexistent", R1_NO_REEXEC="1", R1_PCM="null",
                        R1_LIBRARY_ROOT=str(self.music), R1_LIBRARY_DB=str(base / "db/library.db"),
                        R1_STATE_DIR=str(base))
        for i in range(1, 4):
            subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-y", "-f", "lavfi", "-i",
                            f"sine=frequency={220 * i}:duration=180", "-ac", "2", "-ar", "44100", "-b:a", "64k",
                            "-metadata", f"title=Track {i}", "-metadata", "artist=A", "-metadata", "album=B",
                            "-metadata", f"track={i}", str(self.music / f"{i}.mp3")], check=True)
        (self.music / "Audiobooks").mkdir()
        subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-y", "-f", "lavfi", "-i", "sine=frequency=150:duration=600",
                        "-ac", "1", "-ar", "22050", "-c:a", "aac", "-b:a", "32k", "-metadata", "title=The Book",
                        "-metadata", "album=The Book", "-metadata", "artist=An Author", "-metadata", "genre=Audiobook",
                        "-f", "ipod", str(self.music / "Audiobooks/book.m4b")], check=True)
        if more:
            for i in range(1, 4):
                subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-y", "-f", "lavfi", "-i",
                                f"sine=frequency={300 * i}:duration=120", "-ac", "2", "-ar", "44100", "-b:a", "64k",
                                "-metadata", f"title=Horn {i}", "-metadata", "artist=Bee", "-metadata", "album=Brass",
                                "-metadata", "genre=Jazz", "-metadata", f"track={i}", str(self.music / f"h{i}.mp3")],
                               check=True)
            (self.music / "Playlists").mkdir()
            (self.music / "Playlists/Mix.m3u8").write_text("#EXTM3U\n../h2.mp3\n../3.mp3\n")
            (self.music / "Playlists/Old.m3u8").write_text("#EXTM3U\n../h3.mp3\n")
        if loose:
            (self.music / "Loose").mkdir()
            subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-y", "-f", "lavfi", "-i", "sine=duration=60", "-ac", "2",
                            "-ar", "44100", "-b:a", "64k", "-map_metadata", "-1", str(self.music / "Loose/tone.mp3")], check=True)
        subprocess.run([str(BIN), "--scan"], env=self.env, check=True, capture_output=True, timeout=60)

    def loose(self):
        """The identity of the album with no tags, in the folder Loose."""
        with sqlite3.connect(self.base / "db/library.db") as c:
            return next(i for (i,) in c.execute("select identity from albums") if "Loose" in i)

    def play(self, script, settings="", keys=None):
        """keys: what a FIFO in place of the buttons gets in each "stall" of the script: (code, down, ms into it)."""
        d = Path(tempfile.mkdtemp(prefix="run", dir=self.base))
        shutil.copytree(self.base / "db", d / "db")
        (d / "settings.ini").write_text("setup.done=1\nvolume.max=100\n" + settings)
        (d / "state").write_text("r1player-state 1\nfolder=\nindex=0\nposition_ms=0\nshuffle=0\nseed=1\n"
                                 "shuffle_first=0\nrepeat=0\nvolume=30\ncount=0\nend\n")
        (d / "verify.txt").write_text("\n".join(["wait 500", *script, "quit"]) + "\n")
        pcm = PacedFifo(d / "pcm", RATE_44K)
        env = dict(self.env, R1_STATE_DIR=str(d), R1_PCM=pcm.pcm, R1_LIBRARY_DB=str(d / "db/library.db"),
                   R1_VERIFY=str(d / "verify.txt"))
        try:
            if keys is None:
                r = subprocess.run([str(BIN)], env=env, text=True, capture_output=True, timeout=60)
            else:
                r = self.run_with_keys(d, env, keys)
        finally:
            pcm.close()
        out = r.stdout + r.stderr
        assert r.returncode == 0, out
        assert not re.search(r"^verify: (cannot|no|key)|timed out|^(tapon|sheettap): none", out, re.M), out
        return out, d

    def run_with_keys(self, d, env, keys):
        os.mkfifo(d / "keys")
        fd = os.open(d / "keys", os.O_RDWR | os.O_NONBLOCK)
        p = subprocess.Popen([str(BIN)], env=dict(env, R1_KEYS=str(d / "keys")), text=True, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT)
        guard = threading.Timer(60, p.kill)
        guard.start()
        out, left = [], list(keys)
        try:
            for line in p.stdout:
                out.append(line)
                if line.startswith("stall: "):
                    start = time.monotonic()
                    for code, down, at in left.pop(0):  # each at its own moment of the stall
                        time.sleep(max(0, start + at / 1000 - time.monotonic()))
                        t = time.monotonic()
                        os.write(fd, struct.pack("@qqHHi", int(t), int(t % 1 * 1e6), 1, code, down))
            return subprocess.CompletedProcess(p.args, p.wait(), "".join(out), "")
        finally:
            guard.cancel()
            p.kill()
            os.close(fd)


def levels(out):
    return [int(v) for v in re.findall(r"^volume: (\d+)$", out, re.M)]


def state(d, key):
    return re.search(rf"^{key}=(.*)$", (d / "state").read_text(), re.M).group(1)


def saved(d):
    return [x for x in (d / "settings.ini").read_text().splitlines() if x.startswith("buttons.")]


def check_standard(rig):
    out, _ = rig.play([*PLAY, "mini", *press("next"), "wait 1200", "mini", *press("next", 700),
                       "wait 900", "mini", *press("next"), "wait 60", *press("next"), "wait 1200", "mini", *press("next", 700), "wait 900", "mini",
                       "key play down", "await playing 0 2000", "key play up", "wait 300", "playing",
                       "key volup down", "volume", "key volup up", "key volup down", "wait 700", "key volup up", "volume",
                       "key remote-play down", "key remote-play up", "await playing 1 2000",
                       *(["key remote-play down", "key remote-play up", "wait 80"] * 2), "wait 1500", "mini"])
    assert values(out, "mini") == ["Track 1", "Track 2", "Track 1", "Track 3", "Track 2", "Track 3"], out
    assert values(out, "playing") == ["0"], out  # it paused while down (the await), and letting go did nothing
    one, held = levels(out)
    assert one == 31 and held > 36, out
    print("ok: as they come: the buttons and the remote, next held for the previous track and pressed twice for two on, a held volume button")


def check_hold(rig):
    out, d = rig.play([*PLAY, *press("play"), "await playing 0 2000", *press("play"), "await playing 1 2000",
                       *press("play", 700), "wait 900", "playing"], "buttons.play.hold=favourite\n")
    assert values(out, "playing") == ["1"], out
    db = next(d.rglob("user.db"))
    with sqlite3.connect(db) as c:
        tables = [t for (t,) in c.execute("select name from sqlite_master where type='table'") if "fav" in t]
        assert any("1.mp3" in str(row) for t in tables for row in c.execute(f"select * from {t}")), (tables, out)
    print("ok: a hold makes the song a favourite and does not pause it; a short press still pauses")


def check_double(rig):
    out, d = rig.play([*PLAY, *press("next"), "wait 60", *press("next"), "wait 1200", "mini",
                       *press("next"), "wait 1800", "mini"], "buttons.next.double=shuffle\n")
    first, second = values(out, "mini")
    assert first == "Track 1" and second in ("Track 2", "Track 3"), out
    assert state(d, "shuffle") == "1", out
    print("ok: a double press shuffles and skips nothing; one press still skips")


def check_moved(rig):
    out, _ = rig.play([*PLAY, "key next down", "wait 800", "key next up", "volume", "wait 300", "volume", "mini",
                       *press("volup"), "wait 1200", "mini", "volume"],
                      "buttons.next.press=volup\nbuttons.next.hold=none\nbuttons.volup.press=next\nbuttons.voldown.press=none\n")
    held, after, end = levels(out)
    assert held > 36 and held == after == end, out  # repeats while held, and ends with it
    assert values(out, "mini") == ["Track 1", "Track 2"], out
    print("ok: a volume action on another button repeats while that one is held; the volume button skips")


def check_seek(rig):
    out, d = rig.play([*PLAY, *press("next"), "wait 300", *press("next"), "wait 300", *press("voldown"), "wait 300",
                       "mini"], "buttons.next.press=forward\nbuttons.voldown.press=back\n")
    assert values(out, "mini") == ["Track 1"], out
    at = int(state(d, "position_ms"))
    assert 44000 < at < 50000, (at, out)
    print("ok: forward and back move within the track")


def check_power(rig):
    hold = [*press("power", 1200), "wait 500"]
    dark = [*press("power"), "wait 500"]
    page = "Press and hold"
    out, _ = rig.play([*PLAY, *dark, *hold, "dump", "lit"])
    assert page in out and values(out, "lit") == ["1"], out  # as it comes, and from the dark
    keys = "buttons.power.hold=next\n"
    out, _ = rig.play([*PLAY, *hold, "wait 800", "mini", *dark, "lit", *hold, "wait 800", "mini", "lit", *dark, "lit", "dump"], keys)
    assert values(out, "mini") == ["Track 2", "Track 3"] and page not in out, out
    assert values(out, "lit") == ["0", "0", "1"], out  # it plays on in the dark, and a press is still the screen
    out, _ = rig.play([*PLAY, *dark, *hold, "mini"], keys + "power.keys_screen_off=0\n")
    assert values(out, "mini") == ["Track 1"], out
    out, _ = rig.play([*PLAY, "key power down", "wait 2000", "key power up", "volume", "wait 400", "volume"],
                      "buttons.power.hold=volup\n")
    held, after = levels(out)
    assert held > 36 and held == after, out  # the volume goes on while it is down
    print("ok: a hold of power opens the power page, or does what it is set to with the screen on or off")

    out, d = rig.play(["go buttons", "wait 400", "tapon Hold", "wait 200", "dump", "tapon Power off or restart", "wait 700",
                       "dump", "tapon Switches", "wait 700", "tapon Night mode", "wait 800", *hold, "night", "tap 444 758",
                       "wait 500", "sheettap Restore", "wait 500", *hold, "dump"])
    assert "Start listening" in out and values(out, "night")[-1].startswith("on=1"), out
    assert saved(d) == ["buttons.power.hold=power"] and page in out, (saved(d), out)
    print("ok: the power button's hold is chosen on the page, and the reset gives the power page back")


def check_power_double(rig):
    twice = [*press("power"), "wait 60", *press("power"), "wait 700"]
    dark = [*press("power"), "wait 700"]
    out, _ = rig.play([*PLAY, *twice, "lit", "mini", *dark, "lit", "mini", *twice, "lit", "mini", *dark, "lit"],
                      "buttons.power.double=next\n")
    assert values(out, "lit") == ["1", "0", "1", "0"], out  # from the dark the first turns the screen on
    assert values(out, "mini") == ["Track 2", "Track 2", "Track 3"], out
    out, _ = rig.play([*PLAY, *twice, "lit", "mini"])
    assert values(out, "lit") == ["1"] and values(out, "mini") == ["Track 1"], out  # nothing set: off, and on again
    out, _ = rig.play([*PLAY, "stall 900", "wait 900", "lit", "mini"], "buttons.power.double=next\n",
                      keys=[[(116, 1, 20), (116, 0, 80), (116, 1, 220), (116, 0, 280)]])
    assert values(out, "lit") == ["1"] and values(out, "mini") == ["Track 2"], out  # read late, both at once
    print("ok: two presses of power do what they are set to with the screen on, and one is still the screen")


def check_volume_double(rig):
    up = [*press("volup"), "wait 60", *press("volup"), "wait 700"]
    out, d = rig.play([*PLAY, "go buttons", "wait 400", "tapon Double press", "wait 200", "tap 200 349", "wait 700", "dump", "tap 50 758",
                       "wait 700", "tap 200 257", "wait 700", "dump",
                       "tapon Playback", "wait 700", "tapon Next track", "wait 800", "volume", *up, "volume", "mini",
                       *press("volup"), "wait 600", "volume", "key volup down", "wait 1200", "key volup up", "wait 200", "volume"])
    assert saved(d) == ["buttons.volup.double=next"] and values(out, "mini") == ["Track 2"], (saved(d), out)
    before, twice, once, held = levels(out)
    assert twice == before and once == before + 1 and held > once + 3, out  # one press and a hold are the volume still
    print("ok: a volume button's double press is chosen on the page and leaves its press and hold the volume")


def check_dark(rig):
    dark = [*PLAY, "key power down", "key power up", "wait 400", *press("play", 700), "wait 1000", "playing"]
    out, _ = rig.play(dark, "buttons.play.hold=playpause\n")
    assert values(out, "playing") == ["0"], out
    out, _ = rig.play(dark, "buttons.play.hold=playpause\npower.keys_screen_off=0\n")
    assert values(out, "playing") == ["1"], out
    print("ok: with the screen off a hold acts, unless the side keys are off with it")


def check_page(rig):
    out, d = rig.play(["go buttons", "wait 400", "dump", "tapon Double press", "wait 200", "dump", "tapon Hold", "wait 200",
                       "tapon Nothing", "wait 600", "dump", "tapon Switches", "wait 600", "tapon Night mode", "wait 700", "dump",
                       "tapon Double press", "wait 100", *press("play", 700),
                       "wait 300", "night"])
    assert saved(d) == ["buttons.play.hold=night"], saved(d)  # the first with nothing set: the volume keeps changing
    double = out.split("Screen on or off")[1].split("dump: end")[1]
    assert len(re.findall(r"^dump: \d+ Nothing$", double, re.M)) == 5, double  # every button can have a double press
    last = out.split("dump: ")[-60:]
    assert any("Night mode" in x for x in last) and any("Keep changing volume" in x for x in last), out  # back at Hold
    assert values(out, "night")[-1].startswith("on=1"), out
    print("ok: a choice on the page shows, is saved and works at once")

    out, d = rig.play(["go buttons", "wait 400", "tap 444 758", "wait 500", "sheettap Restore", "wait 400",
                       *press("play", 700), "wait 200", "night"], "buttons.play.hold=night\nbuttons.remote.two=back\n")
    assert values(out, "night")[-1].startswith("on=0"), out
    assert "buttons.play.hold=none" in saved(d) and "buttons.remote.two=back" in saved(d), saved(d)
    print("ok: the reset puts the side buttons back and leaves the remote")


def check_drawn(rig):
    """The drawn buttons: the one being set is lit on the picker, one pressed is on the page."""
    d = Path(tempfile.mkdtemp(prefix="shots", dir=rig.base))
    shot = lambda name: f"shot {d}/{name}.png"
    script = ["go buttons", "wait 500", shot("page")]
    for name, y in KEY_Y.items():
        if name != "power":
            script += [f"tap 460 {y}", "wait 700", shot("pick-" + name), "tap 50 758", "wait 700"]
    script += ["tapon Hold", "wait 200", f"tap 200 {KEY_Y['power']}", "wait 700", shot("pick-power"), "tap 50 758", "wait 700"]
    for name in ("volup", "voldown", "play", "next"):
        script += [f"key {name} down", "wait 100", shot("down-" + name), f"key {name} up", "wait 60", shot("up-" + name),
                   "wait 500", shot("off-" + name)]
    script += ["key volup down", "wait 60", "key next down", "wait 60", shot("two"), "key volup up", "wait 500", shot("one"),
               "key next up", "wait 500",
               "key remote-play down", "wait 60", shot("remote"), "key remote-play up", "wait 1500", "go controls", "wait 600",
               "tapon Headphone remote", "wait 500", "sheettap Two clicks", "wait 700", shot("clicks"), "dump"]
    out, _ = rig.play(script)
    lit = {p.stem: drawn(p) for p in d.glob("*.png")}
    for name in KEY_Y:
        assert lit["pick-" + name] == [name], (name, lit)
    for name in ("volup", "voldown", "play", "next"):
        assert lit["down-" + name] == lit["up-" + name] == [name] and lit["off-" + name] == [], (name, lit)
    assert sorted(lit["two"]) == ["next", "volup"] and lit["one"] == ["next"], lit
    assert lit["page"] == lit["remote"] == lit["clicks"] == [], lit
    assert re.search(r"^dump: \d+ Two clicks$", out, re.M), out
    print("ok: the button being set is lit on the picker, and one pressed on the page while it is held and a moment after")


def check_gesture_shown(rig):
    """The small R1 over a list: its button goes in once, twice close together, or for long."""
    def ins(slot, scroll=False):
        """How long it was in each time, and out between, in ms."""
        d = Path(tempfile.mkdtemp(prefix="mini", dir=rig.base))
        frames = [x for i in range(110) for x in (f"shot {d}/{i:03}.png", "wait 25")]
        if scroll:  # a finger moves the list up and down all the while
            frames = [x for i in range(0, 220, 2)
                      for x in (f"finger 200 {600 - 3 * abs(i % 110 - 55)}", *frames[i:i + 2])] + ["finger up", "wait 300"]
        rig.play(["go buttons", "wait 400", *slot, "tap 200 257", "wait 700", "tapon Switches", "wait 600", *frames])
        runs = []
        for p in sorted(d.glob("*.png")):
            raw = zlib.decompress((b := p.read_bytes())[(at := b.index(b"IDAT")) + 4:at + 4 + int.from_bytes(b[at - 4:at], "big")])
            r, _, blue = raw[74 * 1441 + 1 + 3 * 470:][:3]
            out, t = blue > r + 40, p.stat().st_mtime_ns / 1e6
            if not runs or runs[-1][0] != out:
                runs.append([out, t, t])
            runs[-1][2] = t
        return [(out, b[1] - a[1]) for (out, *_), a, b in zip(runs, runs, runs[1:])][1:]  # (whole ones)

    with ThreadPoolExecutor(4) as pool:
        twice = ["tapon Double press", "wait 200"]
        press, double, hold, scrolled = pool.map(ins, ([], twice, ["tapon Hold", "wait 200"], twice), (False, False, False, True))
    within = lambda runs: [ms for out, ms in runs if not out]
    between = lambda runs: [ms for out, ms in runs if out]
    assert within(press) and max(within(press)) < 500 and all(ms > 900 for ms in between(press)), press
    assert within(double) and max(within(double)) < 450 and min(between(double)) < 450, double
    assert max(within(hold), default=0) > 700, hold
    assert len(within(scrolled)) >= 2 and min(between(scrolled)) < 450, scrolled
    print("ok: the small R1 shows a press, a double press or a hold, while its list scrolls too")


def check_default(rig):
    """The picker offers what the button does at first, by its name, and each action once."""
    keys = "buttons.volup.press=night\nbuttons.next.press=none\n"
    out, d = rig.play(["go buttons", "wait 400", "tapon Night mode", "wait 700", "dumpg", "volume", "tap 50 758", "wait 700",
                       "tapon Nothing", "wait 700", "dumpg", "volume", "tap 50 758", "wait 700", "tapon Play or pause", "wait 700",
                       "dumpg", "volume", "tap 50 758", "wait 700", "tapon Double press", "wait 200", "tap 200 257", "wait 700",
                       "tapon Playback", "wait 700", "tapon Next track", "wait 800", "tapon Next track", "wait 700", "dumpg", "volume",
                       "tapon Nothing", "wait 800", "tapon Press", "wait 200", "tapon Night mode", "wait 700", "tapon Volume up",
                       "wait 800"], keys)
    # What it does now, what it does at first unless that is one of the others, and Nothing; over the four groups.
    pages = [re.findall(r"^dumpg: .* (Night mode|Volume up|Next track|Play or pause|Nothing|Default)$", part, re.M)
             for part in re.split(r"\nvolume: \d+\n", out)[:4]]
    assert [sorted(p) for p in pages] == [["Default", "Night mode", "Nothing", "Volume up"], ["Default", "Next track", "Nothing"],
                                          ["Nothing", "Play or pause"], ["Default", "Next track", "Nothing"]], (pages, out)
    assert "buttons.volup.press=volup" in saved(d), saved(d)
    print("ok: the picker offers koto's own action, marked, and no action twice")


def check_bars(rig):
    """The page and its picker have their bar at the bottom, in the mini player's place, which is back with a list."""
    shown = lambda out: values(out, "mini-shown")
    out, _ = rig.play([*PLAY, "go buttons", "wait 600", "mini", "drag 60 400 160 400 800", "wait 900", "mini", "tapon Next track",
                       "wait 700", "mini", "tapon Playback", "wait 700", "mini", "tap 50 86", "wait 700", "tap 50 758", "wait 700",
                       "mini", "tap 50 758", "wait 700", "mini", "dump"])
    assert shown(out) == ["0", "0", "0", "1", "0", "1"], (shown(out), out)
    assert re.search(r"^dump: \d+ Track 2$", out, re.M), out
    print("ok: no mini player over the page, and it is back as the page is left")
    # A swipe back from its bar, where the mini player would be, is the page's alone, let go early or not; so is one from
    # the power button's card.
    for y in (758, 90):
        out, _ = rig.play([*PLAY, "go buttons", "wait 600", f"drag 60 {y} 160 {y} 800", "wait 900", "mini", "dump", "volume",
                           f"drag 60 {y} 420 {y} 300", "wait 900", "mini", "dump"])
        stayed, left = re.split(r"\nvolume: \d+\n", out)
        assert "Screen on or off" in stayed and "Screen on or off" not in left and "Track 3" in left, (y, out)
        assert shown(out) == ["0", "1"] and values(out, "mini") == ["Track 1", "Track 1"], (y, out)
    print("ok: a swipe back from anywhere on the page goes back, and skips nothing")


def check_remote(rig):
    _, d = rig.play(["go controls", "wait 400", "tapon Headphone remote", "wait 500", "sheettap Two clicks", "wait 700",
                     "tapon Switches", "wait 600", "tapon Shuffle on or off", "wait 800", "sheettap One click", "wait 700",
                     "tapon Nothing", "wait 800", "sheettap Three clicks", "wait 700", "dump"])
    assert sorted(saved(d)) == ["buttons.remote.one=none", "buttons.remote.two=shuffle"], saved(d)
    print("ok: the remote's clicks are set one after another from its sheet")


def check_open(rig):
    keys = ("buttons.play.hold=open.spotify\nbuttons.next.hold=open.queue\nbuttons.volup.hold=open.favourites\n"
            "buttons.voldown.hold=open.home\nbuttons.remote.one=open.playlists\n")
    hold = lambda name: [*press(name, 700), "wait 500", "dump", "volume"]
    titles = lambda out: [set(re.findall(r"^dump: \d+ (.*)$", part, re.M)) for part in re.split(r"\nvolume: \d+\n", out)]

    def run(script, settings=keys):
        out, _ = rig.play(script, settings)
        return titles(out), out

    # Over Now Playing, the page shows; the queue opens over it; with no favourite, a toast and the same page.
    got, out = run([*PLAY, "np", "wait 700", *hold("play"), *hold("next"), *hold("voldown"), *hold("volup")])
    assert "Spotify" in got[0] and "Up next" in got[1] and "Library" in got[2] and "Library" in got[3], (got[:4], out)
    assert "No favourites yet" in got[3], out
    print("ok: a button opens its page over what shows, and says why it cannot")

    # Dark and locked: the screen comes on, at the page, past the lock.
    got, out = run([*PLAY, "key power down", "key power up", "wait 600", "lock", *hold("play"), "lock",
                    "key power down", "key power up", "wait 600", "lock"],
                   keys + "lock.on=1\n")
    assert values(out, "lock") == ["up=1", "up=0", "up=1"] and "Spotify" in got[0], (got[:1], out)
    # (the last: power put the screen off again, so it had come on)
    print("ok: from a dark, locked screen it wakes to the page")

    out, d = rig.play(["go buttons", "wait 400", "tapon Next track", "wait 700", "tapon Open a page", "wait 700",
                       "tapon Podcasts", "wait 700", "dump", *press("next"), "wait 900", "dump"])
    assert saved(d) == ["buttons.next.press=open.podcasts"], saved(d)
    assert re.search(r"^dump: \d+ Open Podcasts$", out, re.M), out
    print("ok: a page is chosen from its own group")


def check_shuffles(rig):
    keys = ("buttons.play.hold=favourite\nbuttons.next.hold=shuffle.favourites\nbuttons.volup.hold=shuffle.songs\n"
            "buttons.voldown.hold=shuffle.albums\n")
    out, _ = rig.play(["go home", "wait 300", *press("next", 700), "wait 300", "dump", "playing",
                       *press("voldown", 700), "await playing 1 4000", "wait 600", "mini", "lock"], keys)
    assert "No favourites yet" in out and values(out, "playing") == ["0"], out
    assert values(out, "mini") == ["Track 1"], out  # an album is in its own order
    out, d = rig.play([*PLAY, *press("next"), "wait 1200", "mini", *press("play", 700), "wait 300",
                       *press("volup", 700), "wait 900", "playing", *press("next", 700), "wait 1200", "mini", "queue"], keys)
    first, last = values(out, "mini")
    assert first == last == "Track 2", out  # the one favourite
    assert re.search(r"^queue: n=1 ", out, re.M) and values(out, "playing") == ["1"], out
    print("ok: favourites, every song and albums start shuffled from a button")


def check_switches(rig):
    out, d = rig.play([*PLAY, *press("play", 700), "wait 300", "dump", *press("next", 700), "wait 500", "dump"],
                      "buttons.play.hold=repeat\nbuttons.next.hold=ambient\n")
    assert state(d, "repeat") != "0" and re.search(r"^dump: \d+ Repeat (all|one)$", out, re.M), out
    assert re.search(r"^dump: \d+ Ambient on$", out, re.M), out
    print("ok: repeat and ambient change, and say so")


def check_sleep(rig):
    step = [*press("play", 700), "wait 300", "npstate"]
    out, _ = rig.play([*press("play", 700), "wait 300", "dump", *PLAY, *(step * 5), "wait 200", "dump"],
                      "buttons.play.hold=sleep\n")
    assert re.search(r"^dump: \d+ Not playing$", out, re.M), out
    left = [round(int(ms) / 60000) for ms in re.findall(r"^npstate: .* left=(\d+)$", out, re.M)]
    assert left == [15, 30, 45, 60, 0], (left, out)
    assert re.search(r"^dump: \d+ Sleep timer off$", out, re.M), out
    print("ok: each press gives the sleep timer 15 minutes more, to 60, then puts it off")


def check_book(rig):
    keys = "buttons.play.hold=continue.book\n"
    hold = [*press("play", 700), "wait 900"]
    book = ["go books", "wait 500", "tapon The Book", "await playing 1 5000", "wait 2500"]
    out, _ = rig.play([*hold, "dump", *book, *press("play"), "await playing 0 2000", *hold, "playing",  # paused: on
                       *hold, "playing",  # playing: left alone
                       "go home", "wait 300", *PLAY, "mini", *hold, "await playing 1 3000", "mini"], keys)
    assert re.search(r"^dump: \d+ No book to continue$", out, re.M), out
    assert values(out, "playing") == ["1", "1"], out
    song, after = values(out, "mini")
    assert song == "Track 1" and after != song, (song, after, out)
    print("ok: the last book goes on, from a pause or from music, and one that plays is left alone")


def check_next_forward(rig):
    """Next skips forward, as far as chosen: in a book, by Controls' rows; music's Next is as ever."""
    def place(d):
        with sqlite3.connect(next(d.rglob("user.db"))) as c:
            return c.execute("select pos_ms from books").fetchone()[0]

    book = ["go books", "wait 500", "tapon The Book", "await playing 1 5000", "wait 500", *press("next"), "wait 900",
            *press("next"), "wait 900", *press("play"), "await playing 0 2000", "wait 500"]
    out, d = rig.play(book)
    assert place(d) < 20000, (place(d), out)  # as it comes: its one chapter has no next
    out, d = rig.play(["go controls", "wait 500", "tapon Next skips forward", "wait 300", *book, *PLAY,
                       *press("next"), "wait 1200", "mini"])
    assert "book.next_forward=1" in (d / "settings.ini").read_text().splitlines(), out
    assert 60000 < place(d) < 75000, (place(d), out)
    assert values(out, "mini") == ["Track 2"], out
    out, d = rig.play(["go controls", "wait 500", "tapon Next skips forward", "wait 300"], "book.next_forward=1\n")
    assert "book.next_forward=0" in (d / "settings.ini").read_text().splitlines(), out
    # Another length: the ring built with the old one shows it, and the ring, Next and a button's action all use it.
    out, d = rig.play(["go controls", "wait 500", "tapon Skip forward", "wait 500", "sheettap 45 s", "wait 500",
                       "tapon Skip back", "wait 500", "sheettap 60 s", "wait 500",
                       *book, "np", "wait 700", "dump", "tap 424 644", "wait 900", *press("volup"), "wait 900",
                       "tap 56 644", "wait 900", *press("voldown"), "wait 900"],
                      "book.next_forward=1\nbuttons.volup.press=forward\nbuttons.voldown.press=back\n")
    assert {"book.forward_s=45", "book.back_s=60"} <= set((d / "settings.ini").read_text().splitlines()), out
    assert all(re.search(rf"^dump: \d+ {n}$", out, re.M) for n in (45, 60)), out
    assert 60000 < place(d) < 80000, (place(d), out)  # four on, two back
    out, _ = rig.play(["go buttons", "wait 500", "dump"], "book.forward_s=60\nbuttons.next.press=forward\nbuttons.play.press=back\nbook.back_s=45\n")
    assert re.search(r"^dump: \d+ Forward 60 seconds$", out, re.M) and re.search(r"^dump: \d+ Back 45 seconds$", out, re.M), out
    print("ok: Next skips as far as chosen in a book with its switch on, as the ring and the action do, and still skips a song")


def check_things_page(rig):
    def chosen(*script):
        out, d = rig.play(["go buttons", "wait 400", "tapon Next track", "wait 700", *script, "wait 900", "dump"])
        last = out[out.rindex("dump: 1 ") if "dump: 1 " in out else 0:]
        return dict(x.split("=", 1) for x in saved(d)), last, out

    pref, page, out = chosen("tapon Start listening", "wait 700", "tapon A playlist", "wait 700", "tapon Mix", "wait 500",
                             "sheettap Shuffle")
    assert pref == {"buttons.next.press": "playlist.shuffle", "buttons.next.press.what": "Playlists/Mix.m3u8",
                    "buttons.next.press.name": "Mix"}, (pref, out)
    assert "Shuffle Mix" in page and "Hold" in page, out  # and the page is back
    pref, page, out = chosen("tapon Open a page", "wait 700", "tapon An album", "wait 700", "tapon Brass")
    assert pref["buttons.next.press"] == "album.open" and "Open Brass" in page, (pref, out)
    pref, page, out = chosen("tapon Start listening", "wait 700", "tapon An artist", "wait 700", "tapon Bee", "wait 500",
                             "sheettap Play")
    assert pref["buttons.next.press"] == "artist.play" and "Play Bee" in page, (pref, out)
    pref, page, out = chosen("tapon Playback", "wait 700", "tapon Add to a playlist", "wait 700", "tapon Mix")
    assert pref["buttons.next.press"] == "playlist.add" and "Add to Mix" in page, (pref, out)
    pref, page, out = chosen("tapon Start listening", "wait 700", "tapon A radio station", "wait 700", "dump")
    assert "No stations yet" in out and not pref, (pref, out)
    print("ok: a playlist, an album or an artist is chosen from its list, to play, shuffle, open or add to")


def check_things(rig):
    def slot(name, action, what, shown):
        return f"buttons.{name}={action}\nbuttons.{name}.what={what}\nbuttons.{name}.name={shown}\n"

    with sqlite3.connect(rig.base / "db/library.db") as c:
        brass = c.execute("SELECT identity FROM albums WHERE title = 'Brass'").fetchone()[0]
    hold = lambda name, ms=1200: [*press(name, 700), f"wait {ms}"]
    keys = (slot("play.hold", "playlist.play", "Playlists/Mix.m3u8", "Mix") + slot("next.hold", "album.play", brass, "Brass")
            + slot("volup.hold", "artist.shuffle", "A", "A") + slot("voldown.hold", "genre.play", "jazz", "Jazz"))
    out, d = rig.play(["go home", "wait 300", *hold("play"), "mini", "queue", *hold("next"), "mini", "queue", *hold("volup"),
                       "mini", "queue", *hold("voldown"), "mini", "queue", "playing"], keys)
    names = values(out, "mini")
    counts = [int(n) for n in re.findall(r"^queue: n=(\d+) ", out, re.M)]
    assert names[:2] == ["Horn 2", "Horn 1"] and names[2].startswith("Track") and names[3] == "Horn 1", (names, out)
    assert counts == [2, 3, 3, 3] and values(out, "playing") == ["1"], (counts, out)
    assert state(d, "shuffle") == "0", out  # the last one played in order
    print("ok: a button plays its playlist, album or genre and shuffles its artist")

    keys = (slot("play.hold", "playlist.open", "Playlists/Mix.m3u8", "Mix") + slot("next.hold", "album.open", brass, "Brass")
            + slot("volup.hold", "artist.open", "Bee", "Bee") + slot("voldown.hold", "playlist.play", "Playlists/Gone.m3u8", "Gone")
            + slot("remote.one", "playlist.add", "Playlists/Mix.m3u8", "Mix"))
    out, d = rig.play([*PLAY, *hold("play"), "dump", "volume", *hold("next"), "dump", "volume", *hold("volup"), "dump", "volume",
                       *hold("voldown", 500), "dump", "volume", *press("remote-play"), "wait 1200", "dump", "mini"], keys)
    got = re.split(r"\nvolume: \d+\n", out)
    assert "Horn 2" in got[0] and "Track 3" in got[0], got[0]
    assert "Brass" in got[1] and "Horn 1" in got[1] and "Track 3" not in got[1], got[1]
    assert re.search(r"^dump: \d+ Bee$", got[2], re.M) and "Brass" in got[2], got[2]
    assert "Can't find Gone" in got[3], got[3]
    text = (rig.music / "Playlists/Mix.m3u8").read_text()
    assert text.count("1.mp3") == 1 and values(out, "mini") == ["Track 1"], (text, out)
    print("ok: a button opens its playlist, album or artist, adds to a playlist, and says when one is gone")


def check_renamed(rig):
    out, d = rig.play(["go playlists", "wait 600", "tapon Old", "wait 700", "tap 444 86", "wait 600", "sheettap Rename\u2026",
                       "wait 900", "tap 24 514", "wait 200", "tap 407 749", "wait 900",  # a q at the name's end; Rename
                       *press("play", 700), "wait 1200", "mini"],
                      "buttons.play.hold=playlist.play\nbuttons.play.hold.what=Playlists/Old.m3u8\nbuttons.play.hold.name=Old\n")
    assert "buttons.play.hold.what=Playlists/Oldq.m3u8" in saved(d) and "buttons.play.hold.name=Oldq" in saved(d), (saved(d), out)
    assert values(out, "mini") == ["Horn 3"], out
    print("ok: a playlist given another name stays on its button")


def check_starts(rig):
    hold = lambda name, ms=1200: [*press(name, 700), f"wait {ms}", "dump"]
    out, _ = rig.play([*hold("play"), *hold("next"), "mini", *hold("volup"), *hold("voldown"), "playing"],
                      "buttons.play.hold=shuffle.most\nbuttons.next.hold=album.random\n"
                      "buttons.volup.hold=continue.podcast\nbuttons.voldown.hold=newest.episode\n")
    for said in ("Nothing played yet", "No podcast to continue", "No new episodes downloaded"):
        assert re.search(rf"^dump: \d+ {said}$", out, re.M), (said, out)
    assert values(out, "mini")[0] in ("Track 1", "Horn 1") and values(out, "playing") == ["1"], out
    print("ok: an album at random plays, and a start with nothing to play says so")


def check_more_switches(rig):
    hold = lambda name, ms=400: [*press(name, 700), f"wait {ms}", "dump"]
    out, d = rig.play([*PLAY, *hold("play"), *hold("next"), *hold("volup", 900)],
                      "buttons.play.hold=appearance\nbuttons.next.hold=speed\nbuttons.volup.hold=eq.next\n")
    assert "Only for books and podcasts" in out and "Add an equalizer preset first" in out, out
    assert "light" in (d / "settings.ini").read_text(), (d / "settings.ini").read_text()
    out, _ = rig.play(["go books", "wait 500", "tapon The Book", "await playing 1 5000", "wait 500", *hold("next"), *hold("next")],
                      "buttons.next.hold=speed\n")
    said = re.findall(r"^dump: \d+ Speed: (.*)$", out, re.M)
    assert len(said) == 2 and "1.25" in said[0] and "1.5" in said[1], (said, out)
    print("ok: light or dark, a book's speed and the next preset change, or say why not")


def check_busy(rig):
    """The UI thread is busy while keys move: they count by when they moved, not by when they were read."""
    play, nxt, power = 164, 163, 116
    tap = lambda code, at: [(code, 1, at), (code, 0, at + 60)]
    out, _ = rig.play([*PLAY, "stall 500", "wait 900", "playing", "stall 900", "wait 900", "night"],
                      "buttons.play.hold=night\n", keys=[tap(play, 20), [(play, 1, 20), (play, 0, 780)]])
    assert values(out, "playing") == ["0"], out
    assert "on=1" in values(out, "night")[-1], out
    out, _ = rig.play([*PLAY, "tapon Track 2", "wait 1800", "mini", "stall 700", "wait 900", "mini",
                       "stall 1400", "wait 700", "lit", "dump"],
                      settings="buttons.next.double=prev\n", keys=[tap(nxt, 20) + tap(nxt, 200), tap(power, 20)])
    assert values(out, "mini") == ["Track 2", "Track 1"], out
    assert values(out, "lit") == ["0"] and "Press and hold" not in out, out
    print("ok: a short press, a hold and a double press are told apart while the player is busy")


def check_mid_swipe(rig):
    """A button opens something while a finger drags the page, or just after it let go of it."""
    keys = "buttons.play.press=open.nowplaying\nbuttons.next.press=open.spotify\n"
    dump = lambda out: [set(re.findall(r"^dump: \d+ (.*)$", part, re.M)) for part in re.split(r"\nvolume: \d+\n", out)]
    # Now Playing over a page half dragged, the finger lifting after; closed again, the page is whole, and swipes back.
    out, _ = rig.play([*PLAY, "go settings", "wait 600", "finger 60 400", "wait 60", "finger 160 400", "wait 60", "finger 220 400",
                       "wait 100", *press("play"), "wait 500", "finger 300 400", "wait 60", "finger up", "wait 500", "dump", "volume",
                       "back", "wait 700", "dump", "dumpg", "volume", "drag 60 400 420 400 300", "wait 900", "dump", "mini"], keys)
    np, page, under = dump(out)
    assert "UP NEXT" in np, (np, out)
    assert "Controls" in page and "Track 2" not in page, (page, out)
    assert int(re.search(r"^dumpg: (-?\d+) .* Controls$", out, re.M).group(1)) < 200, out  # at its place, not half way
    assert "Controls" not in under and "Track 2" in under and values(out, "mini-shown") == ["1"], (under, out)
    # A page in place of it: the rest of the touch does nothing there.
    out, _ = rig.play([*PLAY, "go settings", "wait 600", "finger 60 400", "wait 60", "finger 160 400", "wait 100",
                       *press("next"), "wait 500", "finger 300 400", "wait 60", "finger 420 400", "wait 60", "finger up", "wait 900", "dump"], keys)
    assert "Spotify" in dump(out)[0] and "Controls" not in dump(out)[0], out
    # Just after a swipe back from the picker to the page with its bar at the bottom.
    for ms in (30, 60):
        out, _ = rig.play([*PLAY, "go buttons", "wait 600", "tapon Next track", "wait 700", "finger 60 400", "wait 40", "finger 160 400",
                           "wait 40", "finger 420 400", "wait 40", "finger up", f"wait {ms}", *press("play", 20), "wait 900", "dump", "volume", "back", "wait 700", "dump", "mini"],
                          keys.replace("next.press=open.spotify", "next.press=next"))
        np, page = dump(out)
        assert "UP NEXT" in np and "Screen on or off" in page and values(out, "mini-shown") == ["0"], (ms, page, out)
    print("ok: a button pressed during a swipe, or just after one, leaves no page half way")


def check_moved_files(rig):
    """Folders renamed in Files: the buttons set to a playlist in one, and to an album with no tags, follow."""
    out, d = rig.play(["movefile Playlists Lists", "movefile Loose Tapes", "wait 500", *press("play", 700), "wait 1200", "mini",
                       *press("next", 700), "wait 1200", "mini", "dump"],
                      "buttons.play.hold=playlist.play\nbuttons.play.hold.what=Playlists/Mix.m3u8\nbuttons.play.hold.name=Mix\n"
                      f"buttons.next.hold=album.play\nbuttons.next.hold.what={rig.loose()}\nbuttons.next.hold.name=Loose\n")
    assert values(out, "movefile") == ["1", "1"] and "buttons.play.hold.what=Lists/Mix.m3u8" in saved(d), (saved(d), out)
    assert "buttons.next.hold.name=Tapes" in saved(d) and values(out, "mini") == ["Horn 2", "tone"], (saved(d), out)
    print("ok: a button's playlist and album stay with it when their folders are renamed")


def check_song_pages(rig):
    hold = lambda name, ms=900: [*press(name, 700), f"wait {ms}", "dump", "volume"]
    out, _ = rig.play([*hold("play"), "go tracks", "wait 500", "tapon Horn 2", "await playing 1 5000", "np", "wait 700",
                       *hold("play"), *hold("next"), *hold("volup"), *hold("voldown")],
                      "buttons.play.hold=open.songalbum\nbuttons.next.hold=open.songartist\n"
                      "buttons.volup.hold=open.folders\nbuttons.voldown.hold=open.equalizer\n")
    got = re.split(r"\nvolume: \d+\n", out)
    assert "Not playing" in got[0], got[0]
    assert "Brass" in got[1] and "Horn 1" in got[1], got[1]
    assert re.search(r"^dump: \d+ Bee$", got[2], re.M), got[2]
    assert "Folders" in got[3] and "Equalizer" in got[4], got[3:]
    print("ok: this song's album and artist open, and the other pages")


def main():
    with tempfile.TemporaryDirectory(prefix="r1buttons-") as tmp:
        (Path(tmp) / "a").mkdir()
        (Path(tmp) / "b").mkdir()
        (Path(tmp) / "c").mkdir()
        rig, more = Rig(Path(tmp) / "a"), Rig(Path(tmp) / "b", more=True)
        files = Rig(Path(tmp) / "c", more=True, loose=True)  # its folders are renamed: a library of its own
        checks = (check_standard, check_hold, check_double, check_moved, check_seek, check_power, check_power_double, check_volume_double, check_dark, check_page, check_drawn, check_gesture_shown, check_default, check_bars,
                  check_remote, check_open, check_shuffles, check_switches,
                  check_sleep, check_book, check_next_forward, check_busy, check_mid_swipe)
        with ThreadPoolExecutor(6) as pool:  # each mostly waits: no load to speak of
            jobs = [pool.submit(check, rig) for check in checks]
            jobs.append(pool.submit(check_moved_files, files))
            # (last of all, the one that adds to the playlist)
            jobs += [pool.submit(check, more) for check in (check_things_page, check_starts, check_more_switches,
                                                            check_song_pages, check_renamed, check_things)]
            for done in jobs:
                done.result()


if __name__ == "__main__":
    main()
