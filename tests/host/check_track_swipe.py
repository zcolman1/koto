#!/usr/bin/env python3
"""A swipe on a track in a list (needs `make host fixtures`): right plays it next, left adds it to the queue's
end. On what lies left of the title a swipe is still the page's, and with the setting off everywhere."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import tempfile

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/koto"
SONG = REPO / "build/fixtures/album_1.flac"
N = 40
ROW = 240  # a swipe's length: past the band's commit, whatever the slack at its start


class Rig:
    def __init__(self, base):
        self.base, self.lib = base, base / "lib"
        (self.lib / "m").mkdir(parents=True)
        (self.lib / "Playlists").mkdir()
        (base / "state").mkdir()
        self.prefs()
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_AUTOSCAN="1",
                        R1_NO_REEXEC="1", R1_STATE_DIR=str(base / "state"), R1_LIBRARY_ROOT=str(self.lib),
                        R1_LIBRARY_DB=str(base / "db/library.db"), R1_VERIFY=str(base / "verify.txt"))
        self.run("wait 100")  # makes the databases
        con = sqlite3.connect(base / "db/library.db")
        con.execute("INSERT INTO artists(id, name, name_key, tracks, albums) VALUES(1, 'Ann', 'ann', ?, 1)", (N,))
        con.execute("INSERT INTO albums(id, identity, title, title_key, artist, artist_key, artist_id, tracks)"
                    " VALUES(1, 'x', 'One', 'one', 'Ann', 'ann', 1, ?)", (N,))
        for i in range(N):
            (self.lib / f"m/{i:02}.flac").symlink_to(SONG)
            con.execute("INSERT INTO tracks(path, folder, mtime, size, title, artist, album_artist, album, genre, disc,"
                        " number, year, duration_ms, rate, bits, channels, codec, kbps, is_book, cover_offset,"
                        " cover_length, cover_mime, title_key, album_id, artist_id, seen)"
                        " VALUES(?, 'm', 1, 1, ?, 'Ann', 'Ann', 'One', '', 1, ?, 2000, 60000, 44100, 16, 2, 'FLAC', 900,"
                        " 0, 0, 0, '', ?, 1, 1, 1)", (f"m/{i:02}.flac", f"Song {i:02}", i + 1, f"song {i:02}"))
        con.execute("INSERT INTO playlists(id, path, name, name_key, mtime, size, seen)"
                    " VALUES(1, 'Playlists/Mine.m3u8', 'Mine', 'mine', 1, 1, 1)")
        con.commit()
        con.close()
        (self.lib / "Playlists/Mine.m3u8").write_text("#EXTM3U\n" + "".join(f"../m/{i:02}.flac\n" for i in range(9)))

    def prefs(self, *lines):
        (self.base / "state/settings.ini").write_text("\n".join(["setup.done=1", *lines]) + "\n")

    def run(self, *lines):
        for p in (self.base / "state").iterdir():  # no queue from the run before
            if p.is_file() and p.name != "settings.ini":
                p.unlink()
        (self.base / "verify.txt").write_text("\n".join(["wait 300", *lines, "quit"]) + "\n")
        r = subprocess.run([str(BIN)], env=self.env, text=True, capture_output=True, timeout=120)
        out = r.stdout + r.stderr
        assert r.returncode == 0, out[-3000:]
        return out

    def favourites(self):
        con = sqlite3.connect(self.base / "db/user.db")
        got = sorted(int(p[2:4]) for (p,) in con.execute("SELECT path FROM favourites"))
        con.close()
        return got


def queue(out):
    return [int(m) for m in re.findall(r"^queued: \d+ .*m/(\d+)\.flac$", out, re.M)]


def depths(out):
    return [int(m) for m in re.findall(r"^depth: (\d+)$", out, re.M)]


START = "queueadd end {}/m/39.flac"  # something loaded, so a track added does not start to play
FULL = "queueadd end {0}/m/39.flac {0}/m/38.flac"  # one to come: next and the end differ
PAGES = {"Tracks": ["go tracks", "wait 500"],
         "an album": ["go album 1", "wait 500", "drag 240 600 240 200 200", "wait 1500"],
         "Favourites": ["go library", "wait 400", "tap 372 155", "wait 400", "tapon Favourite tracks", "wait 1500"],
         "a playlist": ["go playlists", "wait 400", "tapon Mine", "wait 1500"],
         "an artist's tracks": ["go artists", "wait 400", "tapon Ann", "wait 800", "tapon All tracks \u203a", "wait 800"]}


def check_page(what, rig):
    start, path = FULL.format(rig.lib), PAGES[what]
    if what == "Favourites":
        con = sqlite3.connect(rig.base / "db/user.db")
        con.executemany("INSERT INTO favourites(path, added) VALUES(?, ?)", [(f"m/{i:02}.flac", i) for i in range(9)])
        con.commit()
        con.close()
    favourites = rig.favourites()
    out = rig.run(start, *path, "dumpg")
    rows = [tuple(map(int, m)) for m in re.findall(r"^dumpg: (\d+) (\d+) \d+ (\d+) Song (\d+)$", out, re.M)]
    rows = [r for r in rows if 200 < r[1] < 600]
    assert len(rows) > 1, f"{what}: no rows: {re.findall('^dumpg: .*', out, re.M)}"
    x, y, h, song = rows[1]
    y += h // 2
    x = max(x, 68) + 4  # the title's very start

    right = f"drag {x} {y} {x + ROW} {y + 20} 200"
    left = f"drag 400 {y} {400 - ROW} {y + 20} 200"
    out = rig.run(start, *path, "depth", right, "wait 600", "queue", "depth", left, "wait 600", "queue", "depth")
    assert queue(out) == [39, song, 38] + [39, song, 38, song], f"{what}: {queue(out)}"
    assert len(set(depths(out))) == 1, f"{what}: {depths(out)}"
    assert rig.favourites() == favourites, f"{what}: {rig.favourites()}"

    for why, drag in (("short of the band's commit", f"drag {x} {y} {x + 80} {y} 600"),
                      ("down the list", f"drag {x + 40} {y} {x + 140} {y + 200} 200")):
        out = rig.run(start, *path, "depth", drag, "wait 800", "queue", "depth")
        assert queue(out) == [39, 38] and len(set(depths(out))) == 1, f"{what}, {why}: {queue(out)} {depths(out)}"
    out = rig.run(start, *path, "depth", f"drag {x - 10} {y} {x + ROW} {y} 200", "wait 800", "queue", "depth")
    before, after = depths(out)
    assert queue(out) == [39, 38] and after == before - 1, f"{what}: {queue(out)} {before} {after}"
    return f"{what}: right plays next, left adds to the end; short, slanted or left of the title: none"


def check_cross(rig):
    """One touch from side to side: what the row shows at the release is done, and only that."""
    start, path = FULL.format(rig.lib), PAGES["Tracks"]

    def touch(*xs, up):  # through xs in small steps, resting at each; up: straight up from the last, else a flick to it
        lines, at = [f"finger {xs[0]} 400", "wait 40"], xs[0]
        for x in xs[1:]:
            while at != x:
                at += max(-30, min(30, x - at))
                lines += [f"finger {at} 400", "wait 20"]
            if up or x != xs[-1]:
                lines.append("wait 150")
        return [*lines, "finger up", "wait 600"]

    def did(*lines):
        out = rig.run(start, *path, "depth", *lines, "queue", "depth")
        assert len(set(depths(out))) == 1, depths(out)
        got = queue(out)
        return "next" if got[2:] == [38] else "end" if got[1:2] == [38] and len(got) == 3 else "none" if got == [39, 38] else got

    for name, lines, want in (("right, then left", touch(250, 430, 70, up=True), "end"),
                              ("left, then right", touch(250, 70, 430, up=True), "next"),
                              ("right, left and right again", touch(250, 430, 70, 430, up=True), "next"),
                              ("right and back", touch(250, 430, 255, up=True), "none"),
                              ("right, then flicked back past its place", touch(250, 400, 160, up=False), "none")):
        got = did(*lines)
        assert got == want, f"{name}: queued {got}, not {want}"
    return "one touch goes from side to side and does what it ends on"


def check_hold(rig):
    """A hold opens the track's sheet; the same finger moving on closes it and queues nothing."""
    for to in (440, 60):
        step = 30 if to > 250 else -30
        drag = [line for x in range(250, to, step) for line in (f"finger {x} 400", "wait 20")]
        out = rig.run(FULL.format(rig.lib), *PAGES["Tracks"], "depth", "finger 250 400", "wait 900", "dump", *drag,
                      "wait 150", "finger up", "wait 500", "queue", "dump", "depth")
        held, moved = out.split("dump: end")[:2]
        assert "Add to queue" in held and "Add to queue" not in moved, out[-3000:]
        assert queue(out) == [39, 38] and len(set(depths(out))) == 1, f"{to}: {queue(out)} {depths(out)}"
    return "a finger that held a track and moves on closes its sheet and queues nothing"


def check_lock_mini(rig):
    """The power key locks while a finger has the mini player past its commit: no track is skipped."""
    drag = [line for x in range(300, 40, -30) for line in (f"finger {x} 755", "wait 20")]
    current = []
    for end in (["key power down", "wait 100", "finger up", "key power up"], ["finger up"]):
        rig.prefs("lock.on=1")
        out = rig.run(FULL.format(rig.lib), "wait 300", "queue", *drag, "wait 100", *end, "wait 600", "queue")
        current.append(re.findall(r"^queue: .*current.*$", out, re.M))
    assert current[0][0] == current[0][-1], current
    assert current[1][0] != current[1][-1], current  # let go of, the same drag skips
    return "a lock raised over a swipe on the mini player skips no track"


def check_search_rebind(rig):
    """Search updates the first result from Song 01 to Song 12 while a finger is on it."""
    for end, dragging in ((400, False), (20, False), (400, True)):
        move = ["wait 20", "finger 250 185", "wait 20", "finger 310 185", "wait 25", "dumpg"] if dragging else []
        out = rig.run(START.format(rig.lib), "go search", "wait 500", "tap 40 750", "tap 24 510",
                      "wait 450", "dumpg", "tap 72 510", "finger 210 185", *move, "wait 260", "dumpg",
                      f"finger {end} 185", "wait 100", f"finger {end} 185", "wait 80", "finger up",
                      "wait 500", "queue")
        plain = re.sub(r"#[0-9a-fA-F]{6} |#", "", out)
        dumps = plain.split("dumpg: end")
        assert "Song 01" in dumps[0] and re.search(r"dumpg: 24 167 .* Song 12", dumps[-2]), out
        if dragging:
            pos = re.search(r"dumpg: (\d+) 167 .* Song 01", dumps[1])
            assert pos and int(pos[1]) > 24, out
        assert queue(out) == [39], out
    return "a search result replaced under the finger cancels both swipe actions"


def check_off(rig):
    rig.prefs("gesture.track_actions=0")
    out = rig.run(START.format(rig.lib), *PAGES["Tracks"], "depth", f"drag 200 400 {200 + ROW} 400 200", "wait 800", "queue", "depth")
    before, after = depths(out)
    assert queue(out) == [39] and after == before - 1, f"off: {queue(out)} {before} {after}"
    return "switched off, a swipe on a title goes back"


def check_now_playing(rig):
    rig.prefs("ui.np_open=swipe")
    path = [START.format(rig.lib), *PAGES["Tracks"]]
    out = rig.run(*path, "drag 400 400 100 400 200", "wait 1000", "volpop", "queue")
    assert "np=1" in out and queue(out) == [39], out[-600:]
    out = rig.run(*path, "drag 340 400 40 400 200", "wait 1000", "volpop", "queue")
    assert "np=0" in out and len(queue(out)) == 2, out[-600:]
    return "with Now Playing a swipe left away, the duration opens it and the title queues"


def check_queue_fifo(rig):
    """Tracks swiped right play next in the order swiped, ahead of the rest; Add to queue is the end."""
    start = f"queueadd end {rig.lib}/m/39.flac {rig.lib}/m/38.flac {rig.lib}/m/37.flac"
    path = PAGES["Tracks"]
    out = rig.run(start, *path, "dumpg")
    rows = [tuple(map(int, m)) for m in re.findall(r"^dumpg: (\d+) (\d+) \d+ (\d+) Song (\d+)$", out, re.M)]
    rows = [r for r in rows if 200 < r[1] < 600]
    assert len(rows) >= 3, f"fifo: not enough rows: {rows}"

    def swipe_right(row):
        x, y, h, song = row
        x = max(x, 68) + 4
        y += h // 2
        return f"drag {x} {y} {x + ROW} {y + 20} 200", song

    s0, song0 = swipe_right(rows[0])
    s1, song1 = swipe_right(rows[1])
    s2, song2 = swipe_right(rows[2])
    out = rig.run(start, "wait 100", "key play down", "key play up", *path, s0, "wait 400", s1, "wait 400", "queue",
                  f"queueadd next {rig.lib}/m/36.flac", "wait 300", s2, "wait 400",
                  f"queueadd end {rig.lib}/m/35.flac", "wait 300", "queue")
    queues = [queue(chunk) for chunk in re.split(r"^queue: n=.*$", out, flags=re.M)[:-1]]
    assert len(queues) == 2, out
    assert queues[0] == [39, song0, song1, 38, 37], f"fifo: {queues[0]}"
    assert queues[1] == [39, song0, song1, 36, song2, 38, 37, 35], f"fifo after next: {queues[1]}"
    return "tracks swiped right play next in that order, ahead of the rest"


SHUFFLE = ["key next down", "wait 900", "key next up", "wait 300"]


def shuffle_queues(rig, *lines):
    """The queue at each "queue" of the lines, with a hold of Next for shuffle."""
    rig.prefs("buttons.next.hold=shuffle")
    out = rig.run(FULL.format(rig.lib), "wait 300", *lines)
    return [queue(chunk) for chunk in re.split(r"^queue: n=.*$", out, flags=re.M)[:-1]]


def check_shuffle_lined(rig):
    """Shuffle, on and off, keeps what is lined up next."""
    lined = [30, 31, 32]
    batch = "queueadd next " + " ".join(f"{rig.lib}/m/{i}.flac" for i in lined)
    rest = "queueadd end " + " ".join(f"{rig.lib}/m/{i}.flac" for i in range(12))
    before, on, off = shuffle_queues(rig, rest, batch, "wait 300", "queue", *SHUFFLE, "queue", *SHUFFLE, "queue")
    assert before == off == [39, *lined, 38, *range(12)], f"{before} {off}"
    assert on[:4] == [39, *lined] and on != before and sorted(on) == sorted(before), on
    return "shuffle, on and off, keeps what is lined up next"


def check_shuffle_tap(what, rig):
    """A tapped track plays first, the rest in order or, with shuffle on, shuffled."""
    path = PAGES[what]
    con = sqlite3.connect(rig.base / "db/user.db")
    con.executemany("INSERT INTO favourites(path, added) VALUES(?, ?)", [(f"m/{i:02}.flac", i) for i in range(9)])
    con.commit()
    con.close()
    dump = rig.run(FULL.format(rig.lib), *path, "dumpg")
    rows = [tuple(map(int, m)) for m in re.findall(r"^dumpg: (\d+) (\d+) \d+ (\d+) Song (\d+)$", dump, re.M)]
    x, y, h, song = [r for r in rows if 200 < r[1] < 600][1]
    tap = [*path, f"tap {max(x, 68) + 4} {y + h // 2}", "wait 800", "queue"]
    (straight,), (mixed,) = shuffle_queues(rig, *tap), shuffle_queues(rig, *SHUFFLE, *tap)
    in_order = lambda q: q in (sorted(q), sorted(q)[::-1])
    assert len(straight) >= 9 and song in straight and in_order(straight), f"{what}: {straight}"
    assert mixed[0] == song and sorted(mixed) == sorted(straight), f"{what}: {song} {mixed}"
    assert not in_order(mixed[1:]), f"{what}: not shuffled: {mixed}"
    return f"{what}: a tapped track plays first and leaves shuffle as it was"


UNDO = (430, 664)  # the button, in the toast over the mini player


RIGHT, LEFT = "drag 200 400 440 400 200", "drag 400 400 160 400 200"


def after(rig, *lines):
    """The queue after lines on Tracks, which stays the page, and the output."""
    out = rig.run(FULL.format(rig.lib), *PAGES["Tracks"], "depth", *lines, "wait 300", "queue", "dump", "depth")
    assert len(set(depths(out))) == 1, depths(out)
    return queue(out), out


def check_undo(rig):
    """The toast's Undo takes out what was added last and nothing else."""
    x, y = UNDO
    batch = "queueadd next " + " ".join(f"{rig.lib}/m/{i}.flac" for i in (30, 31, 32))
    for name, drag, said in (("right", RIGHT, "Playing next"), ("left", LEFT, "Added to queue")):
        got, out = after(rig, drag, "wait 500")
        texts = re.findall(r"^dump: -?\d+ (.*)$", out, re.M)
        assert len(got) == 3 and texts[texts.index(said) + 1].startswith("Song ") and "Undo" in texts, f"{name}: {texts}"
        got, out = after(rig, drag, "wait 500", f"tap {x} {y}")
        assert got == [39, 38] and "Removed from queue" in out and not re.search("^dump: .* Undo$", out, re.M), f"{name}: {out[-900:]}"

    got, out = after(rig, RIGHT, "wait 500", batch, "wait 300")
    assert len(got) == 6 and re.search(r"^dump: -?\d+ 3 tracks$", out, re.M), out[-900:]
    before = [t for t in got if t not in (30, 31, 32)]
    got, _ = after(rig, RIGHT, "wait 500", batch, "wait 300", f"tap {x} {y}")
    assert got == before, f"a batch: {got}, not {before}"  # the swipe before it stays
    got, _ = after(rig, batch, "wait 300", "queuemove 2 4", "wait 200", f"tap {x} {y}")
    assert got == [39, 38], f"moved since: {got}"
    got, _ = after(rig, batch, "wait 300", "key next down", "key next up", "wait 500", f"tap {x} {y}")
    assert got == [39, 30, 38], f"one of them plays: {got}"
    got, out = after(rig, batch.rsplit(" ", 2)[0], "wait 300", "key next down", "key next up", "wait 500")
    assert got == [39, 30, 38] and not re.search("^dump: .* Undo$", out, re.M), f"the only one plays: {out[-900:]}"

    return "Undo takes the last swipe or batch out again, wherever it is, but not a track that plays"


def check_undo_touch(rig):
    """The button has its touches to itself, and holds the toast; without one it goes after 3 s."""
    x, y = UNDO
    got, _ = after(rig, RIGHT, "wait 500", f"drag {x - 40} {y} {x - 340} {y} 200", "wait 500")
    assert len(got) == 3, f"slid off the button: {got}"
    got, out = after(rig, RIGHT, "wait 3700")
    assert len(got) == 3 and not re.search("^dump: .* Undo$", out, re.M), out[-900:]
    got, _ = after(rig, RIGHT, "wait 500", f"finger {x} {y}", "wait 4000", "finger up")
    assert got == [39, 38], f"held past its time: {got}"
    return "Undo's touches are its own, a finger on it holds the toast, and it goes after 3 s"


def main():
    checks = [(lambda rig, w=w: check_page(w, rig)) for w in PAGES] + [
        (lambda rig, w=w: check_shuffle_tap(w, rig)) for w in PAGES] + [
        check_queue_fifo, check_shuffle_lined, check_undo, check_undo_touch, check_cross, check_hold, check_lock_mini, check_off, check_now_playing, check_search_rebind]

    def one(check):
        with tempfile.TemporaryDirectory(prefix="r1trackswipe-") as tmp:
            return check(Rig(Path(tmp)))

    with ThreadPoolExecutor(3) as pool:  # tools/check.sh runs other checks beside this one
        for line in pool.map(one, checks):
            print("ok:", line)


if __name__ == "__main__":
    main()
