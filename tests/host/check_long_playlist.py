#!/usr/bin/env python3
"""Playlists and Favourites of thousands (needs `make host fixtures`): the entries that are not there go, wherever in the
list they are, and what is played, queued, edited and removed is the entry that was touched. The page looks the entries
up behind itself, so every step is made right as the page comes up and again once it is done."""
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import tempfile

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/koto"
SONG = REPO / "build/fixtures/album_1.flac"
N = 6000
GONE = {2, 40, 41, 1500, 2999, N - 1}  # entries whose files are not on the card
HEART = "tap 372 155"  # in Library's bar


class Rig:
    def __init__(self, base):
        self.base, self.lib, self.db = base, base / "lib", base / "db/library.db"
        (self.lib / "m").mkdir(parents=True)
        (self.lib / "Playlists").mkdir()
        (base / "state").mkdir()
        (base / "state/settings.ini").write_text("setup.done=1\n")
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_AUTOSCAN="1",
                        R1_NO_REEXEC="1", R1_STATE_DIR=str(base / "state"), R1_LIBRARY_ROOT=str(self.lib),
                        R1_LIBRARY_DB=str(self.db), R1_VERIFY=str(base / "verify.txt"))
        self.run("wait 100")  # makes the databases
        self.fill()

    def run(self, *lines, runner=()):
        (self.base / "verify.txt").write_text("\n".join(["wait 300", *lines, "quit"]) + "\n")
        r = subprocess.run([*runner, str(BIN)], env=self.env, text=True, capture_output=True, timeout=120)
        out = r.stdout + r.stderr
        assert r.returncode == 0, out[-3000:]
        return out

    def fill(self):
        con = sqlite3.connect(self.db)
        con.execute("INSERT INTO artists(id, name, name_key, tracks, albums) VALUES(1, 'Ann', 'ann', ?, 1)", (N,))
        con.execute("INSERT INTO albums(id, identity, title, title_key, artist, artist_key, artist_id, tracks)"
                    " VALUES(1, 'x', 'One', 'one', 'Ann', 'ann', 1, ?)", (N,))
        rows = []
        for i in range(N):
            if i in GONE:
                continue
            (self.lib / f"m/{i:05}.flac").symlink_to(SONG)
            rows.append((f"m/{i:05}.flac", f"Song {i:05}", f"song {i:05}", int(i == 7)))
        # 7 is a book: a playlist keeps it, Favourites does not
        con.executemany("INSERT INTO tracks(path, folder, mtime, size, title, artist, album_artist, album, genre, disc,"
                        " number, year, duration_ms, rate, bits, channels, codec, kbps, is_book, cover_offset,"
                        " cover_length, cover_mime, title_key, album_id, artist_id, seen)"
                        " SELECT ?1, 'm', 1, 1, ?2, 'Ann', 'Ann', 'One', '', 1, 1, 2000, 60000, 44100, 16, 2, 'FLAC', 900,"
                        " ?4, 0, 0, '', ?3, 1, 1, 1", rows)
        for k, name in enumerate(("Long", "Lost"), 1):
            con.execute("INSERT INTO playlists(id, path, name, name_key, mtime, size, seen) VALUES(?, ?, ?, ?, 1, 1, 1)",
                        (k, f"Playlists/{name}.m3u8", name, name.lower()))
        con.commit()
        con.close()
        self.write()
        (self.lib / "Playlists/Lost.m3u8").write_text("".join(f"../lost/{i}.flac\n" for i in range(2000)))
        con = sqlite3.connect(self.db.parent / "user.db")
        con.executemany("INSERT INTO favourites(path, added) VALUES(?, ?)", [(f"m/{i:05}.flac", 100000 - i) for i in range(N)])
        con.commit()
        con.close()

    def write(self):
        (self.lib / "Playlists/Long.m3u8").write_text("#EXTM3U\n" + "".join(f"../m/{i:05}.flac\n" for i in range(N)))

    def entries(self):
        text = (self.lib / "Playlists/Long.m3u8").read_text()
        return [int(m) for m in re.findall(r"m/(\d+)\.flac", text)]


def dumps(out):
    """The labels of each `dump`, which a `depth` ends."""
    parts = re.split(r"^depth: .*$", out, flags=re.M)[:-1]
    return [[(int(y), t) for y, t in re.findall(r"^dump: (-?\d+) (.*)$", p, re.M)] for p in parts]


def songs(dump):
    return [int(t[5:]) for _, t in dump if re.fullmatch(r"Song \d{5}", t)]


def main():
    there = [i for i in range(N) if i not in GONE]
    music = [i for i in there if i != 7]
    with tempfile.TemporaryDirectory(prefix="r1longpl-") as tmp:
        rig = Rig(Path(tmp))
        opened = {"a playlist": (["go playlists", "wait 400", "tapon Long"], there),
                  "Favourites": (["go library", "wait 400", HEART, "wait 400", "tapon Favourite tracks"], music)}
        for what, (path, want) in opened.items():
            for soon in (True, False):
                wait = "wait 30" if soon else "wait 4000"
                when = "at once" if soon else "later"
                out = rig.run(*path, wait, "dump", "depth", "wait 3000", "dump", "depth")
                first, last = dumps(out)
                assert not songs(first) or songs(first)[:3] == want[:3], f"{what} {when}: {first}"
                assert songs(last)[:3] == want[:3], f"{what} {when}: {last}"
                line = next((t for _, t in last if "tracks" in t), "")
                assert f"{len(want):,} tracks" in line and "\u00b7" in line, f"{what} {when}: {last}"
                print(f"ok: {what} opened, {when}: {line}")

                for _ in range(4):  # on a busy host the page may not be up yet for the tap
                    out = rig.run(*path, wait, "tapon Song 00005", "wait 300", "queue")
                    if "\nplay: " in out:
                        break
                queue = [int(m) for m in re.findall(r"^queued: \d+ .*m/(\d+)\.flac$", out, re.M)]
                n, at = map(int, re.search(r"^play: (\d+) files from (\d+)$", out, re.M).groups())
                assert n == len(want) and queue == want and want[at] == 5, f"{what} {when}: {n} {at} {queue[:9]}"
                print(f"ok: {what} played from a row, {when}")

        out = rig.run("go playlists", "wait 400", "tapon Lost", "wait 3000", "dump", "depth")
        labels = [t for _, t in dumps(out)[0]]
        assert "No tracks of this playlist are on the card" in labels, labels
        assert not {"Play", "Edit"} & set(labels), labels
        print("ok: a playlist with nothing on the card")

        for wait in ("wait 30", "wait 4000"):
            rig.write()
            out = rig.run("go playlists", "wait 400", "tapon Long", "wait 1500", "tapon Edit", "wait 300", "dumpg")
            x, y, w, h = map(int, re.search(r"^dumpg: (\d+) (\d+) (\d+) (\d+) Song 00003$", out, re.M).groups())
            for _ in range(4):
                rig.run("go playlists", "wait 400", "tapon Long", wait, "tapon Edit", "wait 300", f"tap 386 {y + h // 2 + 8}",
                        "wait 300", "tapon Done", "wait 500")
                left = rig.entries()
                if len(left) < N:
                    break
            assert left == [i for i in range(N) if i != 3], f"{wait}: {len(left)} {left[:9]}"
            print(f"ok: an entry removed in Edit, {wait}: the ones not on the card stay in the file")


if __name__ == "__main__":
    main()
