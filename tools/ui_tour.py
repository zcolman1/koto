#!/usr/bin/env python3
"""A screenshot tour of every koto page on the host build, in either appearance.

    make host fixtures && python3 tools/ui_tour.py [--appearance dark|light|both] [--out DIR] [--keep]

Writes DIR/<appearance>/NN-<page>.png (the whole 480x800 frame) and
DIR/sheet-<appearance>-N.png (contact sheets, six phones each at 360x600, in
page order). DIR defaults to build/tour/<git short hash>. Exit status 0 once
every shot exists.

How it works: a small library (six albums with generated covers, an audiobook,
a playlist) is built in a temporary directory and scanned. Each shot is a fresh
host run of build/host/koto driven by an R1_VERIFY script (the command set
is at the top of src/app/verify.c). Taps are found by label text: a run that
ends in `dumpg` prints every visible label with its box, and the next script
taps the middle of the one it wants. A page the shot is not about the tap to is reached with the
script's `go <page>`; Home -> Library and a row -> its page are real taps. The player's PCM goes
to a paced FIFO reader, so playback runs in real time and the mini player and Now Playing stay
live. Every run starts from the same settings.ini (setup done, the appearance);
the first six pages start with no saved queue, the later ones from the queue
left by "Album playing", as a user who has played something would see them.
"""
import argparse
import os
import re
import select
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "tests/host"))
from icons import glyph  # noqa: E402
BIN = REPO / "build/host/koto"
FIXTURES = REPO / "build/fixtures"
SRC = FIXTURES / "tone_long.mp3"
BOOK = FIXTURES / "aac_22k_qtchap.m4b"
HELPER = REPO / "build/host/r1spot"
BYTES_PER_S = 44100 * 4  # the paced reader's clock: 44.1 kHz, two channels, 16 bit
RUN_TIMEOUT_S = 90
PER_SHEET = 6
PHONE_W, PHONE_H = 360, 600  # a 480x800 frame at 0.75
CELL_H = PHONE_H + 24  # a phone and its caption under it
SHEET_COLS = 3

# artist, album, year, track titles, the lavfi source of the cover
ALBUMS = [
    ("Aurora Fields", "Northern Lights", 2021, ["Glacier", "First Snow", "Pale Blue Hour", "Driftwood", "Polar Night"],
     "gradients=s=600x600:c0=0x1e3a8a:c1=0x22d3ee:c2=0x0f172a:n=3:type=linear:seed=3"),
    ("Aurora Fields", "Quiet Hours", 2018, ["Lantern", "Hush", "Morning Tea"],
     "gradients=s=600x600:c0=0xf59e0b:c1=0x7c2d12:n=2:type=radial:seed=5"),
    ("The Midnight Owls", "City at Night", 2019, ["Neon Rain", "Last Train Home", "Rooftops", "4 AM"],
     "gradients=s=600x600:c0=0x7e22ce:c1=0xdb2777:c2=0x111827:n=3:type=circular:seed=7"),
    ("Kai Moreno", "Sunset Tapes", 2023, ["Coastline", "Golden", "Slow Drive"],
     "gradients=s=600x600:c0=0xfb923c:c1=0xfde047:c2=0xbe123c:n=3:type=linear:seed=9"),
    ("Lena Park", "Paper Boats", 2020, ["Paper Boats", "Little Rivers", "Fold"],
     "gradients=s=600x600:c0=0xe5e7eb:c1=0x94a3b8:n=2:type=radial:seed=11"),
    ("Bram Okafor", "Electric Garden", 2022, ["Bloom", "Vines", "Photosynthesis"],
     "gradients=s=600x600:c0=0x065f46:c1=0x84cc16:c2=0x064e3b:n=3:type=spiral:seed=13"),
]
TRACK_TITLES = [t for _, _, _, titles, _ in ALBUMS for t in titles]
BOOK_KEY = "Audiobooks/The Long Road/The Long Road.m4b"
# The Wi-Fi fake's world (R1_WIFI_FAKE=1, wifistack_fake.c), as the mockup draws it: a saved network it
# joins by itself, two secured ones, an open one and an enterprise one.
WIFI_WORLD = ["wifi-fake net HomeNet_A1B2_2G -50 psk saved", "wifi-fake net Guest_5G_Home -58 psk",
              "wifi-fake password Guest_5G_Home hunter2024", "wifi-fake net Neighbour-2.4 -68 psk",
              "wifi-fake net Cafe_Guest -80 open", "wifi-fake net Uni-Secure -75 eap", "wifi on", "wait 900"]
# The keyboard's letter keys (check_keyboard.py's geometry: 480 x 330 from y 470, 72 px rows 6 apart from
# 8 down, 44 px keys on a 48 px pitch) and its 123, digit and action keys.
KB_ROW_Y = [470 + 8 + 36 + 78 * r for r in range(4)]
KB_KEYS = {c: (2 + 48 * i + 22, KB_ROW_Y[0]) for i, c in enumerate("qwertyuiop")}
KB_KEYS.update({c: (26 + 48 * i + 22, KB_ROW_Y[1]) for i, c in enumerate("asdfghjkl")})
KB_KEYS.update({c: (74 + 48 * i + 22, KB_ROW_Y[2]) for i, c in enumerate("zxcvbnm")})
KB_PAGE, KB_ACTION = (48, KB_ROW_Y[3]), (408, KB_ROW_Y[3])
PLAYLIST = ["Kai Moreno/Sunset Tapes/01 Coastline.mp3", "The Midnight Owls/City at Night/02 Last Train Home.mp3",
            "Aurora Fields/Northern Lights/03 Pale Blue Hour.mp3", "Bram Okafor/Electric Garden/01 Bloom.mp3"]


def fail(msg):
    raise SystemExit(f"ui_tour: {msg}")


def run(cmd, env=None, timeout=60):
    try:
        r = subprocess.run([str(c) for c in cmd], env=env, text=True, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        fail(f"timed out after {timeout} s: {cmd}")
    if r.returncode:
        fail(f"{cmd} exited {r.returncode}\n{r.stdout}{r.stderr}")
    return r.stdout + r.stderr


def ffmpeg(*args):
    run(["ffmpeg", "-v", "error", "-nostdin", "-y", *args])


def build_music(root):
    """The library's files: six albums with a cover.jpg each, an audiobook, a playlist."""
    for artist, album, year, titles, grad in ALBUMS:
        d = root / artist / album
        d.mkdir(parents=True)
        ffmpeg("-f", "lavfi", "-i", grad, "-frames:v", "1", d / "cover.jpg")
        for i, t in enumerate(titles):
            ffmpeg("-i", SRC, "-map", "0:a", "-c", "copy",
                   "-metadata", f"title={t}", "-metadata", f"artist={artist}", "-metadata", f"album_artist={artist}",
                   "-metadata", f"album={album}", "-metadata", f"date={year}", "-metadata", f"track={i + 1}",
                   d / f"{i + 1:02} {t}.mp3")
    b = root / "Audiobooks" / "The Long Road"
    b.mkdir(parents=True)
    ffmpeg("-f", "lavfi", "-i", "gradients=s=600x600:c0=0x78350f:c1=0xfcd34d:n=2:type=linear:seed=2",
           "-frames:v", "1", b / "cover.jpg")
    # the fixture is 6 s long: looped to ten minutes, so a book played a moment is not finished
    ffmpeg("-stream_loop", "99", "-i", BOOK, "-map", "0:a", "-c", "copy", "-map_chapters", "0",
           "-metadata", "title=The Long Road", "-metadata", "artist=M. Ellison", "-metadata", "album=The Long Road",
           "-metadata", "genre=Audiobook", b / "The Long Road.m4b")
    (root / "Road trip.m3u").write_text("\n".join(PLAYLIST) + "\n")


def paced_reader(fifo, stop):
    """Drains the PCM FIFO at playback speed, so the engine plays in real time. The FIFO is opened
    read-write (that never blocks, and the reader never sees an end of file when the engine closes
    its end between tracks); a gap in the stream restarts the clock."""
    fd = os.open(fifo, os.O_RDWR | os.O_NONBLOCK)
    try:
        t0, got = time.monotonic(), 0
        while not stop.is_set():
            if not select.select([fd], [], [], 0.1)[0]:
                continue
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                continue
            ahead = got / BYTES_PER_S - (time.monotonic() - t0)
            if ahead < -0.5:  # the stream stopped for a while and is starting again
                t0, got, ahead = time.monotonic(), 0, 0
            got += len(chunk)
            ahead += len(chunk) / BYTES_PER_S
            if ahead > 0.1:
                stop.wait(ahead - 0.1)
    finally:
        os.close(fd)


class Rig:
    """One appearance's library, state directory and way of running the app."""

    def __init__(self, work, music, appearance, spotify_fake):
        self.dir = work / appearance
        self.state = self.dir / "state"
        self.queue = self.dir / "queue-snapshot"  # the state file as "Album playing" left it
        self.shots = self.dir / "shots"
        self.appearance = appearance
        self.memo = {}
        for d in (self.state, self.shots, self.dir / "db"):
            d.mkdir(parents=True)
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_STATE_DIR=str(self.state),
                        R1_LIBRARY_ROOT=str(music), R1_LIBRARY_DB=str(self.dir / "db/library.db"), R1_NO_REEXEC="1",
                        R1_WIFI_FAKE="1", R1_SPOTIFY_BIN=str(HELPER), R1_SPOTIFY_FAKE=str(spotify_fake))
        self.write_settings()
        run([BIN, "--scan"], self.env, timeout=120)

    def write_settings(self):
        lines = ["setup.done=1"]
        if self.appearance == "light":
            lines.append("display.appearance=light")
        (self.state / "settings.ini").write_text("\n".join(lines) + "\n")

    def run(self, script, queued=False):
        """Runs `script` in a fresh app and returns its output. queued: starts with the queue that
        "Album playing" left (the mini player has a track); else with no saved queue. Every run
        starts from the same settings.ini, so a toggle one page flips does not leak into the next."""
        self.write_settings()
        (self.state / "state").unlink(missing_ok=True)
        if queued:
            shutil.copy(self.queue, self.state / "state")
        path = self.dir / "verify.txt"
        path.write_text("\n".join(["wait 600", *script, "quit"]) + "\n")
        fifo = self.dir / "pcm.fifo"
        fifo.unlink(missing_ok=True)
        os.mkfifo(fifo)
        stop = threading.Event()
        reader = threading.Thread(target=paced_reader, args=(fifo, stop), daemon=True)
        reader.start()
        try:
            return run([BIN], dict(self.env, R1_VERIFY=str(path), R1_PCM=f"file:'{fifo}',raw"), RUN_TIMEOUT_S)
        finally:
            stop.set()
            reader.join()

    @staticmethod
    def parse(out):
        """The last `dumpg` of a run's output: (x, y, w, h, text) for each visible label."""
        sections = out.split("dumpg: end\n")[:-1]
        text = sections[-1] if sections else ""
        return [(int(a), int(b), int(c), int(d), t) for a, b, c, d, t in
                re.findall(r"^dumpg: (-?\d+) (-?\d+) (\d+) (\d+) (.*)$", text, re.M)]

    def labels(self, script, queued=False):
        """The visible labels after `script`. A run is remembered, so a page is dumped once."""
        key = (tuple(script), queued)
        if key not in self.memo:
            self.memo[key] = self.parse(self.run([*script, "dumpg"], queued))
        return self.memo[key]

    def find(self, script, want, queued=False, what=None):
        """The middle (x, y) of the first label after `script` that `want` accepts: a text, or a
        predicate on (x, y, w, h, text)."""
        pred = want if callable(want) else (lambda r: r[4] == want)
        labels = self.labels(script, queued)
        rows = [r for r in labels if pred(r)]
        if not rows:
            seen = "\n".join(f"  {r}" for r in labels)
            fail(f"no {what or repr(want)} after {list(script)}; the labels were:\n{seen}")
        x, y, w, h, _ = rows[0]
        return x + w // 2, y + h // 2

    def find_first(self, script, wants, queued=False, what=None):
        """The middle of the first of `wants` (texts) that is on the page after `script`."""
        labels = self.labels(script, queued)
        for want in wants:
            for x, y, w, h, t in labels:
                if t == want:
                    return x + w // 2, y + h // 2
        seen = "\n".join(f"  {r}" for r in labels)
        fail(f"no {what or wants} after {list(script)}; the labels were:\n{seen}")

    def tap(self, script, want, queued=False, what=None):
        """`script` plus a tap on the label `want` finds, and a wait for the page to arrive."""
        x, y = self.find(script, want, queued, what)
        return [*script, f"tap {x} {y}", "wait 600"]

    def shot(self, name, script, queued=False):
        """Runs `script` and takes a shot at its end; returns the PNG's path. A `{shot}` in the script
        is the path, for a shot taken in the middle of a hold (nothing is added then)."""
        png = self.shots / name
        png.unlink(missing_ok=True)
        if any("{shot}" in line for line in script):
            self.run([line.replace("{shot}", str(png)) for line in script], queued)
        else:
            # the labels of the page just shot are what the next script taps in
            self.memo[(tuple(script), queued)] = self.parse(self.run([*script, f"shot {png}", "dumpg"], queued))
        if not png.exists():
            fail(f"{name}: the run wrote no shot")
        return png


def tour(rig):
    """Takes every page's shot in order. Returns their paths."""
    done = []

    def take(name, script, queued=False):
        done.append(rig.shot(name, script, queued))
        print(f"  {name}", flush=True)

    def go(page):
        """A page reached by the script's `go`, as the shots that are not about the tap's destination do."""
        return [f"go {page}", "wait 600"]

    take("01-home.png", go("home"))

    # Home -> Library is a real tap on the row: the shot is about its destination
    home = go("home")
    library = rig.tap(home, "Library")
    take("02-library.png", library)

    albums = go("albums")
    take("03-albums-grid.png", albums)

    # the grid shows the list glyph on the toggle (the view it switches to)
    take("04-albums-list.png", rig.tap(albums, glyph("list"), what="the grid/list toggle"))

    # only the first row of covers is on screen: "City at Night" is in it
    album = rig.tap(albums, "City at Night")
    take("05-album.png", album)

    playing = rig.tap(album, "Neon Rain") + ["wait 800"]
    take("06-album-playing.png", playing)
    # the run quit as the app does, saving its queue: the later pages start from it
    shutil.copy(rig.state / "state", rig.queue)

    # the restored queue is paused: the play key starts it, as it would on the device
    take("07-home-playing.png", [*home, "key play down", "wait 100", "key play up", "wait 1200"], True)

    artists = go("artists")
    take("08-artists.png", artists, True)
    artist = rig.tap(artists, "Aurora Fields", True)
    take("09-artist.png", artist, True)

    tracks = go("tracks")
    take("10-tracks.png", tracks, True)

    # the Continue card needs a book that has been played: play it a moment, then open Audiobooks
    books = [f"book {BOOK_KEY}", "wait 500", *go("books")]
    take("11-audiobooks-list.png", books, True)
    # the list shows the squares glyph on the toggle
    take("12-audiobooks-grid.png", rig.tap(books, glyph("squares-four"), True, "the grid/list toggle"), True)

    take("13-albums-sort.png", rig.tap(albums, glyph("funnel-simple"), True, "the sort icon"), True)

    playlists = go("playlists")
    take("14-playlists.png", playlists, True)
    take("15-playlist.png", rig.tap(playlists, lambda r: r[4].startswith("Road trip"), True, "Road trip"), True)

    # one level down, so the path line shows
    folders = go("folders")
    take("16-folders.png", rig.tap(folders, "Aurora Fields", True), True)

    # "ro" on the keyboard (r and o of its top row, y 514), then Done to put the keyboard away, so the
    # results and their lit matches show whole
    search_ro = [*go("search"), "tap 168 514", "wait 200", "tap 408 514", "wait 600"]
    take("17-search.png", [*search_ro, "tap 408 748", "wait 600"], True)
    # the keyboard up over the results, and a key held (g) with its bubble
    take("17b-search-keyboard.png", search_ro, True)
    take("17c-search-key-held.png", [*search_ro, "hold 240 592 1000 {shot}"], True)

    settings = go("settings")
    take("18-settings.png", settings, True)
    settings_scrolled = [*settings, "drag 240 600 240 300 400", "wait 600"]
    take("19-settings-scrolled.png", settings_scrolled, True)
    # Date & time is in System, below the fold
    system = rig.tap(settings_scrolled, "System", True)
    take("20-date-time.png", rig.tap(system, "Date & time", True), True)

    # Settings › Wi-Fi with the fake's networks, joined to the saved one (the row is the first "Wi-Fi"
    # label on Settings: the bar's title there is "Settings")
    wifi = rig.tap([*WIFI_WORLD, *settings], "Wi-Fi", True)
    take("20b-wifi.png", wifi, True)
    # the join page: a wrong password typed by key taps and Join, the message under the field
    wrong = [f"tap {KB_KEYS[c][0]} {KB_KEYS[c][1]}" for c in "wrongpw"]
    wrong += [f"tap {KB_PAGE[0]} {KB_PAGE[1]}", "tap 24 514", f"tap {KB_ACTION[0]} {KB_ACTION[1]}", "wait 2000"]
    take("20c-wifi-join.png", [*rig.tap(wifi, "Guest_5G_Home", True), *wrong], True)

    # a long press on a track row; the shot is taken half way through the hold, with the sheet up
    x, y = rig.find(tracks, lambda r: r[4] in TRACK_TITLES, True, "a track title")
    take("21-track-sheet.png", [*tracks, f"hold {x} {y} 2000 {{shot}}"], True)

    # Now Playing: from the live playback of "Album playing"
    np = [*playing, "np", "wait 800"]
    take("22-now-playing.png", np)
    # the format text opens Info (the fixture is a 192 kbps MP3; it sits under the seek bar, or in a
    # badge at the top right); the UP NEXT bar opens the Queue (before it, the queue glyph did)
    take("23-info.png", rig.tap(np, lambda r: r[4] in ("MP3 192k", "192k"), what="the format text"))
    queue = rig.find_first(np, ["UP NEXT", glyph("queue")], what="the UP NEXT bar or the queue button")
    take("24-queue.png", [*np, f"tap {queue[0]} {queue[1]}", "wait 600"])

    # the Control Panel with Wi-Fi joined: its tile under Appearance, the status bar's glyph on it
    take("25-control-panel.png", [*WIFI_WORLD, *home, "panel open", "wait 600"], True)

    # Online (step 5g) against r1spot --fake: Home's row, the Spotify page (signed in, then the sign-in
    # card), its lists, the Quality sheet and Now Playing with the badge
    start = [*WIFI_WORLD, *home]
    streaming = [*rig.tap(start, "Online", True), "wait 800"]
    take("26-streaming.png", streaming, True)
    spotify = [*rig.tap(streaming, "Spotify", True), "wait 800"]
    take("27-spotify.png", spotify, True)
    take("28-spotify-signin.png", [*WIFI_WORLD, "sppage 1", "wait 600", "spfake signed-out", "wait 300", *go("spotify"), "wait 400"], True)
    # the row can sit under the mini player, so it is scrolled clear first
    take("29-spotify-quality.png", [*spotify, "tapon Quality", "wait 1000"], True)
    take("30-spotify-playlists.png", [*rig.tap(spotify, "Playlists", True), "wait 2500"], True)
    albums_sp = [*rig.tap(spotify, "Albums", True), "wait 2500"]
    take("31-spotify-albums.png", albums_sp, True)
    album_sp = [*rig.tap(albums_sp, "Album Vorbis", True), "wait 2500"]
    take("32-spotify-list.png", album_sp, True)
    liked_sp = [*rig.tap(spotify, "Liked Songs", True), "wait 2500"]
    take("33-spotify-now-playing.png", [*rig.tap(liked_sp, "Forty-Four", True), "wait 300", "np", "wait 1500"], True)
    return done


def sheets(shots, out_dir, appearance):
    """Contact sheets: PER_SHEET phones each, SHEET_COLS to a row, each captioned (under it) with its file name."""
    paths = []
    for n, start in enumerate(range(0, len(shots), PER_SHEET), 1):
        group = shots[start:start + PER_SHEET]
        inputs, chains, tiles = [], [], []
        for i, png in enumerate(group):
            inputs += ["-i", png]
            caption = png.stem.replace(":", " ")
            chains.append(f"[{i}:v]scale={PHONE_W}:{PHONE_H},pad={PHONE_W}:{CELL_H}:0:0:black,"
                          f"drawtext=text='{caption}':x=8:y={PHONE_H + 4}:fontsize=16:fontcolor=white[t{i}]")
            tiles.append(f"[t{i}]")
        layout = "|".join(f"{(i % SHEET_COLS) * PHONE_W}_{(i // SHEET_COLS) * CELL_H}" for i in range(len(group)))
        graph = ";".join(chains) + ";" + "".join(tiles) + f"xstack=inputs={len(group)}:layout={layout}[out]"
        if len(group) == 1:
            graph = chains[0].replace("[t0]", "[out]")
        sheet = out_dir / f"sheet-{appearance}-{n}.png"
        ffmpeg(*inputs, "-filter_complex", graph, "-map", "[out]", "-frames:v", "1", sheet)
        paths.append(sheet)
    return paths


def git_short_hash():
    try:
        return subprocess.run(["git", "-C", str(REPO), "rev-parse", "--short", "HEAD"], text=True,
                              capture_output=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return "nohash"


def main():
    ap = argparse.ArgumentParser(description="Shoots every koto page on the host build.")
    ap.add_argument("--appearance", choices=["dark", "light", "both"], default="both")
    ap.add_argument("--out", type=Path, help="where the shots go (default: build/tour/<git short hash>)")
    ap.add_argument("--keep", action="store_true", help="keep the temporary library and state directories")
    args = ap.parse_args()

    for need in (BIN, SRC, BOOK, HELPER):
        if not need.exists():
            fail(f"{need} is missing: run `make host fixtures` first")
    out = (args.out or REPO / "build/tour" / git_short_hash()).resolve()
    appearances = ["dark", "light"] if args.appearance == "both" else [args.appearance]

    work = Path(tempfile.mkdtemp(prefix="ui-tour-"))
    if re.search(r"\s", str(work)):
        fail(f"{work}: verify.c's `shot` cannot take a path with a space; set TMPDIR elsewhere")
    try:
        music = work / "music"
        print("building the library...", flush=True)
        build_music(music)
        # r1spot --fake's directory: the fixtures' tracks, and covers/c600.jpg (every COVER answers with it)
        spotify_fake = work / "spotify-fake"
        spotify_fake.mkdir()
        for f in FIXTURES.iterdir():
            if f.is_file():
                os.symlink(f, spotify_fake / f.name)
        os.remove(spotify_fake / "vorbis_44k.ogg")  # the first liked song is the 20 s sweep: long enough to shoot mid-track
        os.symlink(FIXTURES / "vorbis_20s.ogg", spotify_fake / "vorbis_44k.ogg")
        (spotify_fake / "covers").mkdir()
        ffmpeg("-f", "lavfi", "-i", ALBUMS[2][4], "-frames:v", "1", spotify_fake / "covers/c600.jpg")
        for appearance in appearances:
            print(f"{appearance}:", flush=True)
            shots = tour(Rig(work, music, appearance, spotify_fake))
            (out / appearance).mkdir(parents=True, exist_ok=True)
            final = []
            for png in shots:
                final.append(out / appearance / png.name)
                shutil.copy(png, final[-1])
            for sheet in sheets(final, out, appearance):
                print(f"  {sheet.name}", flush=True)
        print(f"shots in {out}")
    finally:
        if args.keep:
            print(f"kept {work}")
        else:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
