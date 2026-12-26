#!/usr/bin/env python3
"""Host check: the Spotify glue (step 5g, spotify.c) against r1spot --fake.

Run from the repo root after `make host fixtures`. Needs SDL's dummy video driver. Every run has its own
state directory (settings.ini with setup.done=1 and the run's extra lines; the helper's files go to
<state>/spotify) and a copy of the scanned fixture library; the PCM is null; Wi-Fi is wifistack's fake with
a saved network in range (R1_WIFI_FAKE=1); the helper is build/host/r1spot --fake over a copy of
build/fixtures in which track t01 is the 20 s sweep (a track long enough for a seek and a mid-song drop).
The cases read behaviour only: the verify commands `spstate`, `splist`, `playing`, the log, settings.ini and
the text `dump` shows. The fake's ids are spotify/src/spot/fake.rs's.
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from icons import glyph  # noqa: E402
from paced_pcm import PacedFifo  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/koto"
HELPER = Path(os.environ.get("R1SPOT_BIN") or REPO / "build/host/r1spot")
FIX = REPO / "build/fixtures"


def T(n):
    return f"0000000000000000000t{n:02d}"


P01, A01 = "0000000000000000000p01", "0000000000000000000a01"
# Wi-Fi up with a saved network in range, then the Spotify page open (the helper runs).
WIFI = ["wifi-fake net Home -50 psk saved", "wifi on", "wait 800"]
PAGE = [*WIFI, "sppage 1", "wait 600"]


# The screens: Home's rows are 100 px from y 122, the Online and Spotify pages' rows from y 186 (under the
# large title); the back target is at the bar's left.
HOME_STREAMING = "tap 240 372"
STREAMING_SPOTIFY = "tap 240 236"
SP_ROWS = {"recent": 236, "mixes": 336, "liked": 436, "playlists": 536, "albums": 636}
BACK = "tap 36 86"
REFRESH = "tap 444 86"  # the service home page's refresh button
INSTRUCTION = "On your phone, open Spotify, tap the devices icon and choose HiBy R1"
NO_PLAY = "Spotify won't play"
BLOCKED = "Spotify is blocking koto"


def played(d):
    """setup: a saved login whose account has played a song before (with no login the app forgets that it has)."""
    (d / "spotify").mkdir()
    (d / "spotify/credentials.json").write_text("{}")


def sp_tap(name):
    return f"tap 240 {SP_ROWS[name]}"


def listed(key):
    """Loads a list and reads it once it is there (the first splist asks)."""
    return [f"splist {key}", "wait 500"]


def geos(out):
    """Each dumpg's labels as (x, y, w, h, text), in order."""
    return [[(int(m[1]), int(m[2]), int(m[3]), int(m[4]), m[5])
             for m in re.finditer(r"^dumpg: (-?\d+) (-?\d+) (\d+) (\d+) (.*)$", part, re.M)]
            for part in out.split("dumpg: end\n")[:-1]]


def run(command, env, timeout=60):
    result = subprocess.run(command, env=env, text=True, capture_output=True, timeout=timeout)
    out = result.stdout + result.stderr
    if result.returncode:
        raise AssertionError(out)
    assert "verify: cannot read" not in out, f"a verify command is unknown\n{out}"
    return out


def spstates(out):
    keys = ("account", "user", "helper", "quality", "liked")
    return [dict(zip(keys, m)) for m in
            re.findall(r"^spstate: account=(\w+) user=(.*) helper=(\d) quality=(\d+) liked=(-?\d+)$", out, re.M)]


def splists(out):
    """Each splist: (state, n, [(id, title, playable)])."""
    lists = []
    for line in out.splitlines():
        m = re.match(r"^splist: (\w+) n=(\d+)$", line)
        if m:
            lists.append((m.group(1), int(m.group(2)), []))
            continue
        m = re.match(r"^spitem: (\S+) (.*) playable=(\d)$", line)
        if m and lists:
            lists[-1][2].append((m.group(1), m.group(2), int(m.group(3))))
    return lists


def dumps(out):
    """Each dump's label texts, in order."""
    return [re.findall(r"^dump: -?\d+ (.*)$", part, re.M) for part in out.split("dump: end\n")[:-1]]


def starts(out):
    return re.findall(r"^start: (\w+)", out, re.M)


def playings(out):
    return [int(m) for m in re.findall(r"^playing: (\d)$", out, re.M)]


def tracks(out):
    return [int(m) for m in re.findall(r"^track: (\d+) ", out, re.M)]


def reads(out):
    return len(re.findall(r"^r1spot: read ", out, re.M))


def setting(d, key):
    m = re.findall(rf"^{re.escape(key)}=(.*)$", (d / "settings.ini").read_text(), re.M)
    return m[-1] if m else None


def elapsed(texts):
    """Now Playing's elapsed text (m:ss), the first label of that form."""
    return next((t for t in texts if re.fullmatch(r"\d+:\d\d", t)), None)


class Rig:
    def __init__(self, base):
        self.base = base
        # The fake's directory: the fixtures, with t01 (vorbis_44k.ogg) the 20 s sweep.
        self.fake = base / "fake"
        self.fake.mkdir()
        for f in FIX.iterdir():
            if f.is_file():
                os.symlink(f, self.fake / f.name)
        os.symlink(FIX / "covers", self.fake / "covers")  # COVER answers with covers/c600.jpg
        os.remove(self.fake / "vorbis_44k.ogg")
        os.symlink(FIX / "vorbis_20s.ogg", self.fake / "vorbis_44k.ogg")
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                        R1_WIFI_FAKE="1", R1_LIBRARY_ROOT=str(FIX / "lib"), R1_LIBRARY_DB=str(base / "db/library.db"),
                        R1_SPOTIFY_BIN=str(HELPER), R1_SPOTIFY_FAKE=str(self.fake), R1_SPOTIFY_READ_MS="500")
        run([str(BIN), "--scan"], self.env)

    def play(self, name, script, settings="", env=None, setup=None, paced=False):
        """Runs the script in a state directory of its own; returns the output and the directory. setup(d)
        may write files into it first. paced: the PCM is a FIFO read at real time (the null PCM plays a track out
        at once)."""
        d = self.base / name
        d.mkdir()
        # Compact album pages: every song of the fixtures' albums is on screen.
        (d / "settings.ini").write_text("setup.done=1\n" + ("" if "ui.album_layout" in settings else "ui.album_layout=compact\n") + settings)
        (d / "verify.txt").write_text("\n".join([*script, "quit"]) + "\n")
        shutil.copy(self.env["R1_LIBRARY_DB"], d / "library.db")
        if setup:
            setup(d)
        e = dict(self.env, R1_STATE_DIR=str(d), R1_VERIFY=str(d / "verify.txt"), R1_LIBRARY_DB=str(d / "library.db"),
                 **(env or {}))
        fifo = PacedFifo(d / "pcm.fifo", 44100 * 4) if paced else None
        if fifo:
            e["R1_PCM"] = fifo.pcm
        try:
            return run([str(BIN)], e), d
        finally:
            if fifo:
                fifo.close()


def check_online(rig):
    both = ["spstate", "spservice tidal", "spstate", "spservice spotify"]
    out, _ = rig.play("online", [*WIFI, HOME_STREAMING, "wait 800", *both,
                                 STREAMING_SPOTIFY, "wait 900", *both, BACK, "wait 800", *both])
    states = spstates(out)
    assert [s["helper"] for s in states] == ["0", "0", "1", "0", "1", "0"], out
    assert states[2]["user"] == "tester", out
    return "Online starts neither helper and tapping Spotify starts only Spotify"


def check_cached_names(rig):
    def setup(d):
        for service in ("spotify", "tidal"):
            (d / service).mkdir()
            (d / service / "credentials.json").write_text("{}")

    _, d = rig.play("cache_login", PAGE, setup=setup)
    assert setting(d, "spotify.display_name") == "tester"
    settings = (d / "settings.ini").read_text() + "tidal.display_name=Ada\n"
    online = ["go streaming", "wait 600", "dump", "spstate", "spservice tidal", "spstate"]
    out, _ = rig.play("cache_offline", online, settings=settings, setup=setup)
    assert {"tester", "Ada"} <= set(dumps(out)[0]), out
    assert [s["helper"] for s in spstates(out)] == ["0", "0"], out
    out, _ = rig.play("cache_missing", online, settings=settings)
    assert not {"tester", "Ada"}.intersection(dumps(out)[0]), out
    assert dumps(out)[0].count("Not signed in") == 2, out
    out, _ = rig.play("cache_empty", online, setup=setup)
    assert dumps(out)[0].count("Tap to connect") == 2, out
    assert [s["helper"] for s in spstates(out)] == ["0", "0"], out
    return "Offline rows distinguish cached names, saved logins without names and signed-out services"


def check_wifi_states(rig):
    out, _ = rig.play("wifi_states", ["wait 300", "spstate", *PAGE, "spstate"])
    s = spstates(out)
    assert len(s) == 2, f"wifi states: {s}\n{out}"
    assert s[0]["account"] == "wifi_off" and s[0]["helper"] == "0", f"wifi states: Wi-Fi off {s[0]}\n{out}"
    assert s[1]["account"] == "signed_in" and s[1]["user"] == "tester" and s[1]["helper"] == "1", \
        f"wifi states: page shown {s[1]}\n{out}"
    assert s[0]["quality"] == "320" and s[0]["liked"] == "-1", f"wifi states: the defaults {s[0]}\n{out}"
    assert "spotify: " in out, f"wifi states: nothing logged\n{out}"
    return "Wi-Fi off: wifi_off, no helper; on and the page open: signed_in as tester, helper running"


def check_large_cover(rig):
    # A 3.4 MB Concerts Near You image used to break the channel twice and stop Spotify.
    fake = rig.base / "large-art"
    (fake / "covers").mkdir(parents=True)
    (fake / "covers/c600.jpg").write_bytes(bytes(3417742))
    out, _ = rig.play("large-cover", [*WIFI, "go spotify", "wait 800", "tapon Albums", "wait 1600",
                                      "spstate", "splist liked"], env={"R1_SPOTIFY_FAKE": str(fake)})
    assert "spotify: cover " in out and "failed: server" in out, out
    assert "helper lost" not in out and spstates(out)[-1]["account"] == "signed_in", out
    assert "splist: ready n=4" in out, out
    return "a cover larger than the protocol limit fails without stopping Spotify"


def check_home_refresh(rig, page, service, playlist, **kw):
    """Only the service home has Refresh. Reopening Playlists and Road after a refresh reads both again."""
    open_road = ["tapon Playlists", "wait 800", "dump", "tapon Road", "wait 800", "dump"]
    out, _ = rig.play("home_refresh", [*page, "wait 800", *open_road, BACK, "wait 600", BACK, "wait 600",
                                       "dump", REFRESH, "wait 800", *open_road], **kw)
    lists, road, home, again, reopened = dumps(out)
    assert glyph("arrows-clockwise") in home, out
    assert all(glyph("arrows-clockwise") not in d for d in (lists, road, again, reopened)), out
    assert all(glyph("dots-three") in d for d in (road, reopened)), out
    for key in ("playlists", f"playlist:{playlist}"):
        assert out.count(f"{service}: {key}: ") == 2, out
    return "Refresh on the service home reloads Playlists and its playlist on reopening"


def check_refresh(rig):
    return check_home_refresh(rig, [*WIFI, "go spotify"], "spotify", P01)


def artist_links(rig, page, playlist, source_list, title, name, **kw):
    """Song hold and Now Playing both open the first artist, even away from the source playlist."""
    road = [*page, "wait 800", f"splistopen {playlist} Road", "wait 800"]
    songs = [*page, "wait 800", f"splistopen {source_list}", "wait 800"]
    row = held(where(rig, "artist_row", songs, title, **kw), str(rig.base / "artist_row.png"))
    playing = [*road, "tapon Play", "await playing 1 5000", "key play down", "key play up", "np", "wait 700"]
    np = held(where(rig, "artist_np", playing, title, paced=True, **kw), str(rig.base / "artist_np.png"))
    for source, script, hold in [("artist_row", songs, row), ("artist_np", playing, np)]:
        out, _ = rig.play(source, [*script, hold, "wait 400", "sheettap Go to artist", "wait 900", "dump"], paced=True, **kw)
        assert {name, "Follow", "Popular", title} <= set(dumps(out)[0]), out
    return "Go to artist from a song and Now Playing"


def check_artist_links(rig):
    return artist_links(rig, [*WIFI, "go spotify"], f"playlist:{P01}", "liked Liked Songs", "Forty-Four", "Tester")


def check_artist(rig):
    """Follow from an album's artist, retry a failed unfollow, then open a similar artist."""
    start = [*WIFI, "go spotify", "wait 800", f"splistopen album:{A01} Album Vorbis", "wait 800",
             "spfake list-fail artist:0000000000000000000r01", "tapon Tester", "wait 800", "dump", "spfake list-ok",
             "tapon Couldn't load. Tap to retry", "wait 800"]
    out, _ = rig.play("artist", [*start, "dumpall", "tapon Follow", "dump", "wait 650", "splist artists",
                                 "spfake list-fail follow", "tapon Following", "dump", "wait 550", "dump",
                                 "spfake list-ok", "tapon Following", "wait 750", "splist artists",
                                 "tapon Follow", "tapon Following", "wait 1000", "splist artists", "dump",
                                 "drag 230 645 230 160 450", "wait 800", "drag 230 645 230 160 450", "wait 800",
                                 "tapon The Signals", "wait 850", "dump"])
    sections, rest = out.split("dumpall: end")
    assert all(h in sections for h in ("Popular", "Albums", "Singles & EPs", "Compilations", "Appears on", "Fans also like")), out
    assert "Couldn't load. Tap to retry" in dumps(sections)[0], out
    followed, removing, failed, reversed_tap, related = dumps(rest)
    assert "Following" in followed and "Follow" in removing and "Following" in failed and "Couldn't unfollow the artist" in failed, out
    assert "Follow" in reversed_tap and [n for _, n, _ in splists(out)] == [2, 1, 1], out
    assert {"The Signals", "Popular", "Following"} <= set(related), out
    return "artist sections, follow, rollback, unfollow and related artists"


def check_followed(rig):
    """Artists opens a followed artist and reflects an unfollow on return."""
    out, _ = rig.play("followed", [*WIFI, "go spotify", "wait 800", "drag 230 610 230 235 450", "wait 850",
                                   "tapon Artists", "wait 850", "dump", "tapon The Signals", "wait 900", "dump",
                                   "tapon Following", "wait 850", BACK, "wait 900", "dump"])
    artists, profile, empty = dumps(out)
    assert "The Signals" in artists and "Following" in profile and "No artists yet" in empty, out
    return "Artists updates after unfollow"


def check_recent(rig):
    out, _ = rig.play("recent", [*WIFI, "go spotify", "wait 800", "tapon Recently Played", "wait 800", "dump",
                                 "tapon Album Vorbis", "wait 800", "dump", BACK, "wait 1000",
                                 "tapon Road", "wait 800", "dump", BACK, "wait 1000",
                                 "tapon Tester", "wait 800", "dump", "tapon Play", "await playing 1 5000",
                                 "playing", "queue"], paced=True)
    recent, album, playlist, artist = dumps(out)[:4]
    assert all(t in recent for t in ("Album Vorbis", "Road", "Tester", "Artist")), out
    assert "Album One" in album and "Road" in playlist and "Forty-Four" in playlist, out
    assert "Tester" in artist and "Popular" in artist and playings(out)[-1] == 1, out
    assert "queued: 0 spotify:track:" in out, out
    assert re.findall(r"^queued: \d+ spotify:track:(\w+)", out, re.M) == [T(1), T(3), T(5)], out
    return "Recently Played opens albums, playlists and artist pages, and Play queues only Popular"


def check_mixes(rig):
    out, _ = rig.play("mixes", [*WIFI, "go spotify", "wait 800", "tapon Made For You", "wait 800", "dump",
                                "tapon Daily Mix 1", "wait 800", "dump", "tapon Play", "await playing 1 5000",
                                "playing", "queue"], paced=True)
    page, one = dumps(out)[:2]
    assert "Daily Mix 1" in page and "Your Daily Mixes" in page, out
    assert "Daily Mix 1" in one and "3 songs" in one, out
    assert playings(out)[-1] == 1 and "queued: 0 spotify:track:" in out, out
    return "Made For You opens a mix and plays its tracks"


def held(tap, shot):
    """A tap's place as a hold long enough for LVGL's long press, with its half-way shot at shot."""
    x, y = tap.split()[1:]
    return f"hold {x} {y} 800 {shot}"


def check_song_radio(rig):
    """A hold on a song of a list, or on Now Playing's title, goes to the song's radio, which starts with the song
    and plays."""
    road = [*WIFI, "go spotify", "wait 800", f"splistopen playlist:{P01} Road", "wait 800"]
    row = where(rig, "radio_row", road, "Album Two", paced=True)
    # With page slides on, the radio slides in over the playlist (the list page's other copy: both show midway),
    # and Back slides the playlist back.
    out, _ = rig.play("radio_row", [*road, held(row, str(rig.base / "radio_row.png")), "wait 400", "dump",
                                    "pageslide 1", "sheettap Go to song radio", "wait 60", "pagebg", "dump",
                                    "wait 800", "dump", "tapon Play", "await playing 1 5000", "playing", "queue",
                                    # Back's tap by hand: a tap waits out most of a slide before the next line.
                                    "finger 36 86", "wait 80", "finger up", "wait 40", "dump", "wait 800", "dump"],
                       settings="ui.np_on_play=0\n", paced=True)
    sheet, sliding, radio, sliding_back, road_again = dumps(out)[:5]
    assert "Go to song radio" in sheet, f"radio: no sheet on the hold {sheet}\n{out}"
    assert "moving 1" in out and "Road" in sliding and "Album Two Radio" in sliding, f"radio: no slide in {sliding}\n{out}"
    assert "Album Two Radio" in radio and "6 songs" in radio and "Road" not in radio, f"radio: the list {radio}\n{out}"
    assert "Road" in sliding_back and "Album Two Radio" in sliding_back, f"radio: no slide back {sliding_back}\n{out}"
    assert "Road" in road_again and "3 songs" in road_again, f"radio: Back to the playlist {road_again}\n{out}"
    assert playings(out)[-1] == 1 and f"queued: 0 spotify:track:{T(3)}" in out, f"radio: does not play from the song\n{out}"

    playing = [*road, "tapon Play", "await playing 1 5000", "np", "wait 800"]
    title = where(rig, "radio_np", playing, "Forty-Four", paced=True)
    out, _ = rig.play("radio_np", [*playing, held(title, str(rig.base / "radio_np.png")), "wait 400", "dump",
                                   "sheettap Go to song radio", "wait 1000", "dump"], paced=True)
    assert "sheettap: ok" in out, f"radio: no sheet on Now Playing's hold\n{out}"
    sheet, radio = dumps(out)
    assert "Go to album" not in sheet, out  # Forty-Four has no album id
    assert "Forty-Four Radio" in radio and "6 songs" in radio and "Play" in radio, f"radio: from Now Playing {radio}\n{out}"
    return "a song's hold, in a list or on Now Playing, goes to its radio, which plays from the song"


HEART = "tap 424 513"  # Now Playing's heart


def check_queue(rig):
    """A song's hold puts it after the song playing (Play next) or at the queue's end (Add to queue), with its
    metadata in the queue file."""
    album = [*WIFI, "go spotify", "wait 800", f"splistopen album:{A01} Album Vorbis", "wait 800"]
    row = where(rig, "queue", album, "Album One", paced=True)
    hold = held(row, str(rig.base / "queue.png"))
    out, d = rig.play("queue", [*album, *listed(f"playlist:{P01}"), f"spplay playlist:{P01} 0", "await playing 1 5000",
                                hold, "wait 400", "sheettap Play next", "wait 350", "dump", "wait 500",
                                hold, "wait 400", "sheettap Add to queue", "wait 350", "dump", "queue",
                                "np", "wait 400", "dump"], paced=True)
    assert re.findall(r"^queued: \d+ spotify:track:(\w+)", out, re.M) == [T(i) for i in (1, 2, 3, 5, 2)], out
    first, last, playing = dumps(out)
    assert first[first.index("Playing next") + 1] == "Album One" and last[last.index("Added to queue") + 1] == "Album One", out
    assert "Album One · Tester" in playing, out
    saved = (d / "spotify/queue").read_text().splitlines()
    assert f"spotify:track:{T(2)}\tAlbum One\tTester\tAlbum Vorbis\t3000\t" + "a1" * 20 + f"\t{A01}\t0000000000000000000r01" in saved, saved
    return "a held song goes next or last with its metadata"


def check_saved_albums(rig):
    """The save button flips before the fake's reply, rolls back on failure and follows a second tap during a write."""
    save = "tap 378 86"  # in the bar, beside the three dots
    read = ["dump", "wait 500", "dump", "splist albums", "wait 500"]
    out, _ = rig.play("saved", [*WIFI, "go spotify", "wait 800", f"splistopen album:{A01} Album Vorbis", "wait 800",
                                "dump", save, *read, "spfake list-fail save-album", save, *read,
                                "spfake list-ok", save, *read, save, save, "wait 1000", "splist albums", "dump"], paced=True)
    initial, removing, removed, saving, failed, retry, saved, twice = dumps(out)
    assert all(glyph("check-circle") in d for d in (initial, saving, retry, saved, twice)), out
    assert all(glyph("plus-circle") in d for d in (removing, removed, failed)), out
    assert "Album removed" in removed and "Couldn't save the album" in failed and "Album saved" in saved, out
    assert [[t for _, t, _ in rows] for _, _, rows in splists(out)] == [["Mono"], ["Mono"], ["Album Vorbis", "Mono"], ["Album Vorbis", "Mono"]], out
    return "the album button follows taps immediately, including a reversal and a failed write"


def check_album_layouts(rig):
    """The album page is in the layout of Settings > Display > Album pages: the save where the library's page has its
    heart, and a playlist opened from it with its own header."""
    plus = "plus-circle"
    for layout, save in (("compact", "378 86"), ("centred", "424 588"), ("poster", "424 534"), ("side", "420 346")):
        out, _ = rig.play(f"layout_{layout}", [*WIFI, "go spotify", "wait 800", f"splistopen album:{A01} Album Vorbis", "wait 800",
                                               "dump", f"tap {save}", "wait 600", "dump",
                                               f"splistopen playlist:{P01} Road", "wait 800", "dump"],
                          settings=f"ui.album_layout={layout}\n")
        saved, removed, road = dumps(out)
        assert glyph("check-circle") in saved and "Tester" in saved and "Album One" in saved, f"{layout}: {saved}\n{out}"
        assert glyph(plus) in removed and "Album removed" in removed, f"{layout}: {removed}\n{out}"
        assert "Road" in road and "Play" in road and "Shuffle" in road and glyph(plus) not in road, f"{layout}: {road}\n{out}"
    return "the album page follows the album layouts, each with its save"


def check_album_zoom(rig):
    """Zoom from cover: an album's page grows out of the cover tapped, among the saved albums and an artist's, and folds
    back into it. The songs, which come while it is on its way (slowed down here), are there once it has landed, and
    after a swipe back that is let go early. A poster has no cover to fly: it slides."""
    zoom = {"R1_HERO_SLOWMO": "8"}
    albums = [*WIFI, "go spotify", "wait 800", "tapon Albums", "wait 800", "pageslide 1"]
    flights = lambda out: re.findall(r"^heromorph: (\S+) ", out, re.M)  # noqa: E731
    out, _ = rig.play("zoom", [*albums, "tap 114 260", "wait 300", "dump", "wait 3000", "dump",
                               "drag 60 400 130 400 900", "wait 3000", "dump", "tap 40 86", "wait 3000", "dump"],
                      settings="nav.hero_morph=1\nui.album_layout=centred\nalbums.view=grid\n", env=zoom)
    page, stayed, back = dumps(out)[1:]
    assert flights(out) == ["open", "swipe-cancel", "close"], out
    assert "Album One" in page and "Play" in page and "Album One" in stayed and "Mono" in back, out
    artist = [*WIFI, "go spotify", "wait 800", "splistopen artist:0000000000000000000r01 Tester", "wait 800", "pageslide 1"]
    out, _ = rig.play("zoom_artist", [*artist, "tapon Album Vorbis", "wait 3000", "dump", "tap 40 86", "wait 3000", "dump"],
                      settings="nav.hero_morph=1\nui.album_layout=compact\n", env=zoom)
    page, back = dumps(out)
    assert flights(out) == ["open", "close"] and "Album One" in page and "Album Vorbis" in back, out
    out, _ = rig.play("zoom_poster", [*albums, "tap 114 260", "wait 1500", "dump"],
                      settings="nav.hero_morph=1\nui.album_layout=poster\nalbums.view=grid\n", env=zoom)
    assert flights(out) == [] and "Album One" in dumps(out)[0], out
    return "an album zooms out of its cover and back, its songs in place; a poster slides"


def check_queue_lists(rig):
    """A hold fetches an unloaded album; the playlist's menu queues its songs together."""
    recent = [*WIFI, "go spotify", "wait 800", "tapon Recently Played", "wait 800"]
    hold = held(where(rig, "bulk", recent, "Album Vorbis", paced=True), str(rig.base / "bulk.png"))
    add = [hold, "wait 400", "sheettap Add to queue", "wait 600"]
    out, d = rig.play("bulk", [*recent, f"spfake list-fail album:{A01}", *add, "dump", "spfake list-ok",
                               *listed(f"playlist:{P01}"), f"spplay playlist:{P01} 0", "await playing 1 5000",
                               *add, "tapon Road", "wait 700", "tap 444 86", "wait 400", "sheettap Play next",
                               "wait 600", "queue"], paced=True)
    assert "Couldn't load the songs" in dumps(out)[0], out
    assert re.findall(r"^queued: \d+ spotify:track:(\w+)", out, re.M) == [T(i) for i in (1, 1, 3, 5, 3, 5, 2, 3, 4)], out
    assert "Album Three" in (d / "spotify/queue").read_text(), out
    return "a failed album load toasts, then the album and playlist queue in order"


def check_album_holds(rig):
    """Both views of Albums queue the album, starting playback when the queue was empty."""
    grid = held("tap 114 220", str(rig.base / "grid.png"))
    row = held("tap 220 172", str(rig.base / "row.png"))
    out, _ = rig.play("album_holds", [*WIFI, "go spotify", "wait 800", "tapon Albums", "wait 800",
                                      grid, "wait 400", "sheettap Add to queue", "await playing 1 5000",
                                      "key play down", "key play up", "tap 444 86", "wait 500",
                                      row, "wait 400", "sheettap Add to queue", "wait 500", "queue"],
                      settings="ui.np_on_play=0\n", paced=True)
    assert re.findall(r"^queued: \d+ spotify:track:(\w+)", out, re.M) == [T(i) for i in (2, 3, 4)] * 2, out
    return "Albums queues from the grid and the list"


def check_np_album(rig, page, playlist, index, song, album, last, **kw):
    """The playing song's title hold jumps from a playlist to the album in the queue metadata."""
    playing = [*page, "wait 800", *listed(playlist), f"spplay {playlist} {index}", "await playing 1 5000",
               "key play down", "key play up", "np", "wait 600"]
    title = where(rig, "np_album", playing, song, paced=True, **kw)
    hold = held(title, str(rig.base / "np_album.png"))
    out, _ = rig.play("np_album", [*playing, hold, "wait 400", "dump", "sheettap Go to album", "wait 900", "dump"],
                      paced=True, **kw)
    sheet, page = dumps(out)
    assert "Go to album" in sheet and album in page and last in page and "Shuffle" in page, out
    return "Now Playing opens the queued song's album from a playlist"


def check_now_playing_album(rig):
    return check_np_album(rig, [*WIFI, "go spotify"], f"playlist:{P01}", 1, "Album Two", "Album Vorbis", "Album Three")


SPOTIFY_LOGO = glyph("spotify-logo")


def check_np_service_logo(rig):
    """Now Playing's badge and Up next carry the streamed song's service logo, a local song's neither."""
    local = FIX / "lib/Untagged/rg_tagged.flac"  # queueadd splits on spaces
    out, _ = rig.play("np_logo", [*PAGE, *listed("liked"), "spplay liked 0", "await playing 1 5000", "go home", "wait 400",
                                  "tap 200 760", "wait 1200", "dump", f"queueadd next {local}", "wait 600", "dump"],
                      paced=True)
    both, local_next = dumps(out)
    assert both.count(SPOTIFY_LOGO) == 2 and "320" in both, out
    assert local_next.count(SPOTIFY_LOGO) == 1 and any(t.startswith("rg_tagged") for t in local_next), out
    return "Now Playing shows the service logo for the song playing and the one up next"


def check_go_album(rig):
    """Go to album opens the song's album and is absent there."""
    liked = [*WIFI, "go spotify", "wait 800", "splistopen liked Liked Songs", "wait 800"]
    hold = held(where(rig, "go_album", liked, "Album Two", paced=True), str(rig.base / "go_album.png"))
    out, _ = rig.play("go_album", [*liked, hold, "wait 400", "sheettap Go to album", "wait 800", "dump",
                                   hold, "wait 400", "dump"], paced=True)
    album, sheet = dumps(out)
    assert "Album Vorbis" in album and "Album Three" in album and "Play next" in sheet and "Go to album" not in sheet, out
    return "Go to album opens the album once"


def check_likes(rig):
    """A song's hold puts it in Liked Songs or takes it out, Now Playing's heart does the same for the song playing,
    and a write that fails puts the song back as it was, with a toast."""
    album = [*WIFI, "go spotify", "wait 800", f"splistopen album:{A01} Album Vorbis", "wait 800"]
    row = where(rig, "likes_row", album, "Album One", paced=True)
    hold = held(row, str(rig.base / "likes_row.png"))
    out, _ = rig.play("likes_row", [*album, hold, "wait 400", "dump", "sheettap Add to Liked Songs", "wait 300",
                                    "dump", "wait 300", *listed("liked"), "splist liked",
                                    hold, "wait 400", "dump", "sheettap Remove from Liked Songs", "wait 600",
                                    *listed("liked"), "splist liked"], paced=True)
    sheet, added, sheet_again = dumps(out)[:3]
    assert "Add to Liked Songs" in sheet and "Go to song radio" in sheet, f"likes: the hold's sheet {sheet}\n{out}"
    assert "Added to Liked Songs" in added, f"likes: no word of the add {added}\n{out}"
    assert "LIKE" in sp_log(out) and "liked" in sp_log(out), f"likes: not sent {sp_log(out)}\n{out}"
    # Each listed() reads twice: the first may be the old list (made old by the write, asked again), the second is new.
    liked = splists(out)[1::2]
    assert liked[0][1] == 5 and liked[0][2][0][0] == T(2), f"likes: Liked Songs after the add {liked[0]}\n{out}"
    assert "Remove from Liked Songs" in sheet_again, f"likes: the sheet of a liked song {sheet_again}\n{out}"
    assert liked[-1][1] == 4 and T(2) not in [i for i, _, _ in liked[-1][2]], f"likes: after the removal {liked[-1]}\n{out}"

    # Now Playing: Forty-Four plays (liked; Road's first, the 20 s song); the heart unlikes it, then, with the writes
    # failing, does not like it again: the heart goes back and a toast says so.
    road = [*WIFI, "go spotify", "wait 800", f"splistopen playlist:{P01} Road", "wait 800"]
    playing = [*road, "tapon Play", "await playing 1 5000", "np", "wait 800"]
    out, _ = rig.play("likes_np", [*playing, HEART, "wait 600", *listed("liked"), "splist liked",
                                   "spfake list-fail like", HEART, "wait 300", "dump", "wait 300",
                                   *listed("liked"), "splist liked", "mini",
                                   "spfake list-ok", HEART, "wait 600", *listed("liked"), "splist liked"], paced=True)
    liked = splists(out)[1::2]
    assert "mini: Forty-Four" in out, f"likes: Forty-Four is not playing\n{out}"
    assert liked[0][1] == 3 and T(1) not in [i for i, _, _ in liked[0][2]], f"likes: the heart did not unlike {liked}\n{out}"
    assert "like failed: server" in sp_log(out), f"likes: the failed like {sp_log(out)}\n{out}"
    assert "Couldn't add to Liked Songs" in dumps(out)[-1], f"likes: no toast for the failure {dumps(out)[-1]}\n{out}"
    assert liked[1][1] == 3, f"likes: the failed like changed Liked Songs {liked[1]}\n{out}"
    # The heart went back off: the next tap likes it (again), and it is in.
    assert sp_log(out).count("LIKE") == 2 and sp_log(out).count("UNLIKE") == 1, f"likes: after the failure {sp_log(out)}\n{out}"
    assert liked[2][1] == 4 and liked[2][2][0][0] == T(1), f"likes: liked again {liked[2]}\n{out}"
    return "a song's hold and Now Playing's heart put it in Liked Songs and take it out; a failure puts it back"


P03 = "0000000000000000000p03"  # Shared: someone else's, which the account cannot change


def check_playlist_edits(rig):
    """A song's hold adds it to one of the account's playlists (the picker lists only those it can change), again
    when it is there already (saying so);
    in a playlist of the account's it takes the song out at once, and a removal that fails puts it back with a toast.
    Now Playing's heart, held, opens the same picker."""
    album = [*WIFI, "go spotify", "wait 800", f"splistopen album:{A01} Album Vorbis", "wait 800"]
    row = where(rig, "pledit_add", album, "Album One", paced=True)
    hold = held(row, str(rig.base / "pledit_add.png"))
    out, _ = rig.play("pledit_add", [*album, hold, "wait 400", "dump", "sheettap Add to playlist", "wait 800", "dump",
                                     "tapon Road", "wait 300", "dump", "wait 300", *listed(f"playlist:{P01}"),
                                     f"splist playlist:{P01}", hold, "wait 400", "sheettap Add to playlist",
                                     "wait 800", "tapon Road", "wait 300", "dump"], paced=True)
    sheet, picker, added, again = dumps(out)[:4]
    assert "Add to playlist" in sheet and "Remove from this playlist" not in sheet, f"pledit: the album's sheet {sheet}\n{out}"
    assert "Road" in picker and "Shared" not in picker, f"pledit: the picker {picker}\n{out}"
    assert "Added to Road" in added, f"pledit: no word of the add {added}\n{out}"
    assert f"ADD to {P01}" in sp_log(out) and f"added to {P01}" in sp_log(out), f"pledit: not sent {sp_log(out)}\n{out}"
    road = splists(out)[1::2][0]
    assert road[1] == 4 and road[2][-1][0] == T(2), f"pledit: Road after the add {road}\n{out}"
    assert "Added to Road again" in again and sp_log(out).count(f"ADD to {P01}") == 2, f"pledit: the second add {again}\n{out}"

    # Road never shown (its songs not held): an add made here is "again" the second time; an add that failed is not.
    # Road then holds Album One twice and Album Three once.
    three = held(where(rig, "pledit_twice", album, "Album Three", paced=True), str(rig.base / "pledit_twice3.png"))
    add = ["wait 400", "sheettap Add to playlist", "wait 800", "tapon Road", "wait 400", "dump"]
    out, _ = rig.play("pledit_twice", [*album, hold, *add, hold, *add, "spfake list-fail edit", "wait 100",
                                       three, *add, "spfake list-ok", "wait 100", three, *add,
                                       *listed(f"playlist:{P01}"), f"splist playlist:{P01}"], paced=True)
    first, second, failed, retried = dumps(out)[:4]
    assert "Added to Road" in first, f"pledit: the first add {first}\n{out}"
    assert "Added to Road again" in second, f"pledit: the second add, Road not shown {second}\n{out}"
    assert "Couldn't add to Road" in failed, f"pledit: the failing add {failed}\n{out}"
    assert "Added to Road" in retried and "Added to Road again" not in retried, f"pledit: after a failed add {retried}\n{out}"
    assert sp_log(out).count(f"ADD to {P01}") == 4, f"pledit: the adds sent {sp_log(out)}\n{out}"
    road = [i for i, _, _ in splists(out)[-1][2]]
    assert road.count(T(2)) == 2 and road.count(T(4)) == 1 and len(road) == 6, f"pledit: Road after the adds {road}\n{out}"

    # In Road (the account's): the hold takes Album Two out, at once; with the writes failing, Mono Song comes back.
    road = [*WIFI, "go spotify", "wait 800", f"splistopen playlist:{P01} Road", "wait 800"]
    two = held(where(rig, "pledit_rem", road, "Album Two", paced=True), str(rig.base / "pledit_rem.png"))
    out, _ = rig.play("pledit_rem", [*road, two, "wait 400", "dump", "sheettap Remove from this playlist", "wait 50",
                                     f"splist playlist:{P01}", "dump", "wait 800", *listed(f"playlist:{P01}"),
                                     f"splist playlist:{P01}", "spfake list-fail edit", "wait 100",
                                     # Album Two gone, Mono Song is a row higher.
                                     two, "wait 400", "dump", "sheettap Remove from this playlist", "wait 50",
                                     f"splist playlist:{P01}", "wait 400", "dump", "wait 400",
                                     *listed(f"playlist:{P01}"), f"splist playlist:{P01}"], paced=True)
    ls = splists(out)
    sheet, removed, sheet2, failed = dumps(out)[:4]
    assert sheet[-6:] == ["Play next", "Add to queue", "Add to playlist", "Remove from Liked Songs",
                          "Go to song radio", "Remove from this playlist"], sheet
    assert not {"Go to artist", "Go to album", "Cancel"}.intersection(sheet), sheet
    assert ls[0][1] == 2 and T(3) not in [i for i, _, _ in ls[0][2]], f"pledit: not taken out at once {ls[0]}\n{out}"
    assert "Removed from Road" in removed, f"pledit: no word of the removal {removed}\n{out}"
    assert ls[2][1] == 2 and f"removed from {P01}" in sp_log(out), f"pledit: Road after the removal {ls[2]}\n{out}"
    assert "Mono Song" in sheet2, f"pledit: the second hold {sheet2}\n{out}"
    assert ls[3][1] == 1, f"pledit: the failing removal not shown at once {ls[3]}\n{out}"
    assert f"remove from {P01} failed: server" in sp_log(out), f"pledit: the failure {sp_log(out)}\n{out}"
    assert "Couldn't remove from Road" in failed, f"pledit: no toast for the failure {failed}\n{out}"
    assert ls[-1][1] == 2 and T(5) in [i for i, _, _ in ls[-1][2]], f"pledit: Mono Song not back {ls[-1]}\n{out}"

    # Shared (someone else's): no Remove. Now Playing: the heart, held, opens the picker.
    shared = [*WIFI, "go spotify", "wait 800", *listed("playlists"), f"splistopen playlist:{P03} Shared", "wait 800"]
    song = held(where(rig, "pledit_shared", shared, "Album One", paced=True), str(rig.base / "pledit_shared.png"))
    playing = [*road, "tapon Play", "await playing 1 5000", "np", "wait 800"]
    out, _ = rig.play("pledit_shared", [*shared, song, "wait 400", "dump", "sheettap Go to song radio", "wait 800",
                                        "tapon Play", "await playing 1 5000", "np", "wait 800",
                                        "hold 424 513 800 " + str(rig.base / "pledit_np.png"), "wait 800", "dump"],
                       paced=True)
    sheet, picker = dumps(out)[0], dumps(out)[-1]
    assert {"Add to playlist", "Go to song radio"} <= set(sheet), sheet
    assert not {"Remove from this playlist", "Go to artist", "Go to album", "Cancel"}.intersection(sheet), sheet
    assert "Add to playlist" in picker and "Road" in picker and "Shared" not in picker, f"pledit: the heart's picker {picker}\n{out}"
    return "a song's hold adds it to the account's playlists (\"again\" for a repeat) and takes it out of one; a failure puts it back"


def kbd_tap(key):
    """A tap on a letter key of the keyboard's letters page, or on its action key ("action"): kbdlogic.c's layout,
    in the band along the screen's bottom 330 px."""
    if key == "action":
        return "tap 408 748"
    for row, (letters, x0) in enumerate([("qwertyuiop", 2), ("asdfghjkl", 26), ("zxcvbnm", 74)]):
        if key in letters:
            return f"tap {x0 + letters.index(key) * 48 + 22} {470 + 8 + row * 78 + 36}"
    raise ValueError(key)


def check_playlist_create(rig):
    """New playlist... in the picker names a Spotify playlist on the keyboard; Create makes it, first in the
    account's list, holding the song, and goes back to where the add started. A make that fails says so."""
    album = [*WIFI, "go spotify", "wait 800", f"splistopen album:{A01} Album Vorbis", "wait 800"]
    row = where(rig, "plcreate", album, "Album One", paced=True)
    hold = held(row, str(rig.base / "plcreate.png"))
    name = [kbd_tap(c) for c in "trip"]
    out, _ = rig.play("plcreate", [*album, hold, "wait 400", "sheettap Add to playlist", "wait 800", "dump",
                                   "tapon New playlist\u2026", "wait 600", *name, "wait 100", "dump",
                                   kbd_tap("action"), "wait 100", "dump", "wait 600", "dump",
                                   *listed("playlists"), "splist playlists",
                                   "spfake list-fail edit", hold, "wait 400", "sheettap Add to playlist", "wait 800",
                                   "tapon New playlist\u2026", "wait 600", *name, kbd_tap("action"), "wait 600", "dump"],
                       paced=True)
    picker, named, creating, back, failed = dumps(out)[:5]
    assert "New playlist\u2026" in picker and "Road" in picker, f"plcreate: the picker {picker}\n{out}"
    assert "trip" in named and "New playlist" in named, f"plcreate: the namer {named}\n{out}"
    assert "Creating trip\u2026" in creating, f"plcreate: no word of the make {creating}\n{out}"
    assert "Album Vorbis" in back and "Added to trip" in back, f"plcreate: not back at the album {back}\n{out}"
    assert "CREATE playlist" in sp_log(out) and any(l.startswith("created ") for l in sp_log(out)), f"plcreate: {sp_log(out)}\n{out}"
    pl = splists(out)[1::2][0]
    assert pl[1] == 3 and pl[2][0][1] == "trip" and pl[2][1][1] == "Road", f"plcreate: the playlists {pl}\n{out}"
    assert "create failed: server" in sp_log(out), f"plcreate: the failure {sp_log(out)}\n{out}"
    assert "Couldn't create the playlist" in failed, f"plcreate: no toast for the failure {failed}\n{out}"
    return "New playlist... makes a Spotify playlist holding the song, first in the list; a failure says so"


def check_lists(rig):
    out, _ = rig.play("lists", [*PAGE, *listed("playlists"), "splist playlists", *listed("albums"), "splist albums",
                                *listed(f"album:{A01}"), "splist " + f"album:{A01}", *listed("liked"), "splist liked",
                                *listed(f"playlist:{P01}"), "splist " + f"playlist:{P01}", "spstate"])
    ls = splists(out)
    assert ls[0][0] == "loading", f"lists: the first ask answers loading {ls[0]}\n{out}"
    by = {}
    for i, key in enumerate(["playlists", "albums", f"album:{A01}", "liked", f"playlist:{P01}"]):
        by[key] = ls[2 * i + 1]
    pl = by["playlists"]
    assert pl[0] == "ready" and pl[1] == 2 and [t for _, t, _ in pl[2]] == ["Road", "Shared"], f"lists: playlists {pl}\n{out}"
    al = by["albums"]
    assert al[0] == "ready" and [t for _, t, _ in al[2]] == ["Album Vorbis", "Mono"], f"lists: albums {al}\n{out}"
    ab = by[f"album:{A01}"]
    assert ab[0] == "ready" and ab[1] == 3 and all(p == 1 for _, _, p in ab[2]), f"lists: the album {ab}\n{out}"
    lk = by["liked"]
    assert lk[0] == "ready" and lk[1] == 4 and [p for _, _, p in lk[2]] == [1, 1, 1, 0], f"lists: liked {lk}\n{out}"
    ro = by[f"playlist:{P01}"]
    assert ro[0] == "ready" and ro[1] == 3, f"lists: the playlist {ro}\n{out}"
    assert spstates(out)[-1]["liked"] == "4", f"lists: liked count {spstates(out)}\n{out}"
    return "lists: playlists (Road and Shared, DJ left out), albums, an album's 3 songs, liked (one unplayable), a playlist"


def check_play_album_gapless(rig):
    out, _ = rig.play("album", [*PAGE, *listed(f"album:{A01}"), f"spplay album:{A01} 0", "await playing 1 5000",
                                "await playing 0 30000", "playing"])
    assert tracks(out) == [0, 1, 2], f"album: the tracks in order {tracks(out)}\n{out}"
    opens = len(re.findall(r"^alsa: \S+ \d+ Hz", out, re.M))
    assert opens == 1, f"album: {opens} output opens for the whole album (gapless wants 1)\n{out}"
    assert playings(out)[-1] == 0, f"album: still playing\n{out}"
    return "an album plays its three tracks in order on one output open"


def check_shuffle_start(rig):
    """Shuffle starts on a song picked at random (Liked: 3 playable of 4), not always on the list's first."""
    out, _ = rig.play("shuffle_start", [*PAGE, *listed("liked"), "splistopen liked Liked Songs", "wait 800",
                                        *[f"tapon {glyph('shuffle')}", "wait 300"] * 14], settings="ui.np_on_play=0\n", paced=True)
    starts = re.findall(r"^play: (\d+) files from (\d+)$", out, re.M)
    assert len(starts) == 14 and {n for n, _ in starts} == {"3"}, f"shuffle: the plays {starts}\n{out}"
    assert len({at for _, at in starts}) > 1, f"shuffle: always starts on song {starts[0][1]}\n{out}"
    return "Shuffle on a streamed list starts on a random playable song"


def check_seek_spotify(rig):
    """The READs counted are those logged after the marker: the seek and the 800 ms that follow it."""
    out, _ = rig.play("seek", [*PAGE, *listed("liked"), "spplay liked 0", "await playing 1 5000", "wait 600",
                               "mark seek", "seek 12000", "wait 800", "np", "wait 400", "dump"], paced=True)
    after = out[out.index("mark: seek"):]
    extra = reads(after)
    assert extra <= 8, f"seek: {extra} READs after the seek (at most 8)\n{out}"
    pos = elapsed(dumps(out)[-1])
    assert pos in ("0:12", "0:13", "0:14"), f"seek: the position after a seek to 0:12 is {pos}\n{out}"
    return f"a seek to 60 % lands there with {extra} READs"


def opens(out):
    """The tracks the helper was asked to open or prepare, once each."""
    return set(re.findall(r"open (0000000000000000000t\d\d)", out))


def five(what, *ns, slow=250):
    """A queue of five songs, `ns` of them failing as `what`, each open taking `slow` ms: a stop has songs left to spare."""
    return [*PAGE, "spfake like-all", f"spfake slow-open {slow}", *(f"spfake {what} {T(n)}" for n in ns), *listed("liked"),
            "spplay liked 0"]


def check_refused(rig):
    out, _ = rig.play("refused", [*PAGE, f"spfake refuse {T(1)}", *listed("liked"), "spplay liked 0", "wait 1200",
                                  "dump", "playing"], paced=True)
    assert "Spotify refused this song" in dumps(out)[-1], f"refused: no toast\n{out}"
    assert playings(out)[-1] == 1 and 1 in tracks(out), f"refused: the next track did not play ({tracks(out)})\n{out}"
    three = [*five("refuse", 1, 2, 3), "wait 1100", "dump", "wait 1500", "playing"]
    out, _ = rig.play("refused3", three, settings="spotify.played=1\n", setup=played, paced=True)
    assert "Spotify refused this account" in dumps(out)[-1], f"refused x3: no toast\n{out}"
    assert playings(out)[-1] == 0 and not tracks(out), f"refused x3: went on to {tracks(out)}\n{out}"
    return "a refused song is skipped with a toast; three in a row stop with the account toast"


def check_leave_failing(rig):
    """Other music chosen while Spotify's songs fail one after another, each slowly, plays at once; Play after the stop
    tries again from the song asked for."""
    paid = dict(settings="spotify.played=1\n", setup=played, paced=True, env={"R1_SPOTIFY_READ_MS": "10000"})
    slow = lambda ms, *ns: five("busy", *ns, slow=ms)

    def local():
        out, _ = rig.play("leave_local", [*slow(2000, 1, 2, 3, 4, 5)[:-1], "go tracks", "wait 600", "spplay liked 0", "wait 2600",
                                          "tapon One 1", "wait 900", "dump", "playing", "queue"], **paid)
        assert playings(out)[-1] == 1 and tracks(out), f"leave: the local album did not play\n{out}"
        assert "an open given up" in out and len(opens(out)) <= 3, f"leave: {opens(out)}\n{out}"
        assert not [t for t in dumps(out)[-1] if "cannot open" in t or "rate_limited" in t], f"leave: a local file blamed\n{out}"

    def other():
        # Two busy, a third being opened: it is not the third of the queue chosen since.
        road = slow(1000, 1, 2, 3)
        out, _ = rig.play("leave_other", [*road[:-1], *listed(f"playlist:{P01}"), road[-1], "wait 2300", f"spplay playlist:{P01} 2",
                                          "wait 1800", "dump"], **paid)
        # (a short song: it may have ended by now)
        assert tracks(out) == [2] and "(3 in a row)" not in out, f"leave: the playlist chosen did not play\n{out}"
        assert "Spotify is busy. Wait a minute, then try again" not in dumps(out)[-1], f"leave: stopped\n{out}"

    def again():
        out, _ = rig.play("again", [*slow(200, 2, 3, 4)[:-1], "spplay liked 1", "wait 1500", "dump", "playing", "spfake slow-open 0",
                                    "key play down", "key play up", "wait 900", "playing"], **paid)
        asked = re.findall(r"open (0000000000000000000t\d\d)", out)
        assert "Spotify is busy. Wait a minute, then try again" in dumps(out)[-1] and playings(out)[0] == 0, f"again: no stop\n{out}"
        assert T(1) not in asked and asked.count(T(2)) == 2, f"again: Play asked for {asked}\n{out}"

    with ThreadPoolExecutor(max_workers=3) as pool:
        for f in [pool.submit(c) for c in (local, other, again)]:
            f.result()
    return "other music chosen while Spotify's songs fail plays at once; Play after a stop tries the same song again"


def check_blocked(rig):
    """Spotify gives the account no audio keys (code 1): said at the first song, or at the third in a row on an account
    that has played. Its rate limit (code 2) is not put on the account."""
    script = lambda what, *ns: [*PAGE, *(f"spfake {what} {T(n)}" for n in ns), *listed("liked"), "spplay liked 0", "wait 1500",
                                "dump", "playing"]
    paid = dict(settings="spotify.played=1\n", setup=played)

    def new():
        # Songs 2 to 5 would play: the stop, not the queue's end, is what ends it. The notice closed, no other comes.
        out, d = rig.play("blocked", [*five("block", 1), "wait 800", "dump", "tap 240 100", "wait 1500", "dump", "playing"], paced=True)
        first, last = dumps(out)
        assert BLOCKED in first and BLOCKED not in last and playings(out)[-1] == 0, f"blocked: the notice\n{out}"
        assert out.count("a song was refused") == 1 and not tracks(out), f"blocked: went on to {tracks(out)}\n{out}"
        assert setting(d, "spotify.played") != "1", "blocked: counted as played"

    def all_blocked():
        out, _ = rig.play("blocked_all", [*five("block", 1, 2, 3, 4, 5), "wait 800", "dump", "tap 240 100", "wait 2000", "dump",
                                          "playing"], paced=True)
        first, last = dumps(out)
        # (the second was being opened as the stop came, and the third is that one's PREPARE)
        assert BLOCKED in first and BLOCKED not in last, f"all blocked: the notice\n{out}"
        assert out.count("a song was refused") == 1 and len(opens(out)) <= 3, f"all blocked: {opens(out)}\n{out}"

    def one():
        out, _ = rig.play("blocked_one", script("block", 1), paced=True, **paid)
        assert BLOCKED not in dumps(out)[-1] and playings(out)[-1] == 1, f"blocked, one song of a paid account\n{out}"

    def three():
        out, _ = rig.play("blocked_three", [*five("block", 1, 2, 3), "wait 2500", "dump", "playing"], paced=True, **paid)
        assert BLOCKED in dumps(out)[-1] and playings(out)[-1] == 0 and not tracks(out), f"blocked x3: no notice\n{out}"

    def mixed():
        # Not three blocked in a row: not put on the account.
        out, _ = rig.play("blocked_mixed", [*five("busy", 1, 2)[:-1], f"spfake block {T(3)}", "spplay liked 0", "wait 1100", "dump",
                                            "wait 1500", "playing"], paced=True, **paid)
        assert BLOCKED not in dumps(out)[-1] and "Spotify is busy. Wait a minute, then try again" in dumps(out)[-1], f"mixed\n{out}"
        assert playings(out)[-1] == 0 and not tracks(out), f"mixed: went on to {tracks(out)}\n{out}"

    def busy_one():
        out, _ = rig.play("busy_one", script("busy", 1), paced=True)
        last = dumps(out)[-1]
        assert "Spotify is busy" in last and "Spotify refused this song" not in last, f"busy, one song: {last}\n{out}"
        assert playings(out)[-1] == 1, f"busy, one song: the next did not play\n{out}"

    def busy():
        out, _ = rig.play("busy", [*five("busy", 1, 2, 3), "wait 1100", "dump", "wait 1500", "playing"], paced=True)
        assert "Spotify is busy. Wait a minute, then try again" in dumps(out)[-1], f"busy: no toast\n{out}"
        assert BLOCKED not in dumps(out)[-1] and playings(out)[-1] == 0 and not tracks(out), f"busy: {dumps(out)[-1]}\n{out}"

    with ThreadPoolExecutor(max_workers=4) as pool:
        for f in [pool.submit(c) for c in (new, all_blocked, one, three, mixed, busy_one, busy)]:
            f.result()
    return "a blocked account is told so at its first song; one bad song of a working account and the rate limit are not that"


def check_plays_nothing(rig):
    """An account that signs in as Premium but plays nothing (a free trial): the third song says so. One that has played
    skips unavailable songs as before."""
    script = lambda *ns: [*PAGE, *(f"spfake unplayable {T(n)}" for n in ns), *listed("liked"), "spplay liked 0", "wait 1500",
                          "dump", "playing"]
    out, d = rig.play("nothing", [*five("unplayable", 1, 2, 3), "wait 2500", "dump", "playing"], setup=played, paced=True)
    assert NO_PLAY in dumps(out)[-1] and playings(out)[-1] == 0 and not tracks(out), f"nothing plays: no notice\n{out}"
    assert setting(d, "spotify.played") != "1", "nothing plays: counted as played"
    # Nor by a restart, whose queue waits for the helper, nor by a song whose source cannot be reached.
    again = lambda x: shutil.copytree(d, x, dirs_exist_ok=True, ignore=shutil.ignore_patterns("verify.txt", "pcm.fifo", "*.sock"))
    out, r = rig.play("nothing_restart", ["wait 1500"], setup=again, paced=True)
    assert "waits for the helper" in out, f"nothing plays, restarted: no Spotify queue restored\n{out}"
    assert setting(r, "spotify.played") != "1", f"nothing plays, restarted: counted as played\n{out}"
    out, r = rig.play("nothing_offline", [*PAGE, *listed("liked"), "spfake offline", "wait 300", "spplay liked 0", "wait 800",
                                          "spfake online", "wait 300", *script(1, 3, 5)[len(PAGE):]], setup=played, paced=True)
    assert NO_PLAY in dumps(out)[-1], f"nothing plays, offline first: no notice\n{out}"
    out, d = rig.play("nothing_one", script(1), paced=True)
    assert "Couldn't play this song" in dumps(out)[-1] and playings(out)[-1] == 1, f"one unavailable song: {dumps(out)[-1]}\n{out}"
    assert setting(d, "spotify.played") == "1", "a song played: not kept"
    out, _ = rig.play("nothing_paid", script(1, 3, 5), settings="spotify.played=1\n", setup=played, paced=True)
    assert NO_PLAY not in dumps(out)[-1] and "Couldn't play this song" not in dumps(out)[-1], f"a paid account's: not quiet\n{out}"
    assert out.count("an unplayable song was skipped") == 3, f"a paid account's: not skipped\n{out}"
    return "an account none of whose songs play is told why; a paid one skips unavailable songs quietly"


def check_login_refused(rig):
    """A login Spotify refuses: the sign-in card says so, and why when it is for want of Premium; the next one clears it."""
    out, _ = rig.play("login_refused", [*WIFI, "go spotify", "wait 600", "spfake signed-out", "wait 300", "dump",
                                        "spfake reject", "wait 300", "dump", "spfake reject-free", "wait 300", "dump", "spstate",
                                        "spfake phone-signin", "wait 600", "spstate", "spfake signed-out", "wait 300", "dump"], paced=True)
    first, refused, free, last = dumps(out)
    says = lambda t: [x for x in t if x.startswith("Spotify refused the sign-in")]
    assert all(INSTRUCTION in t for t in (first, refused, free, last)), f"login: no sign-in card\n{out}"
    assert not says(first) and not says(last), f"login: a refusal shown without one\n{out}"
    assert says(refused) == ["Spotify refused the sign-in. Try again"], f"login: {refused}\n{out}"
    assert says(free) == ["Spotify refused the sign-in: that account doesn't have Premium"], f"login: {free}\n{out}"
    assert [s["account"] for s in spstates(out)] == ["signed_out", "signed_in"], f"login: {spstates(out)}\n{out}"
    return "a refused login is said on the sign-in card, with Premium as the reason when it is"


def check_lost_source(rig):
    out, _ = rig.play("lost", [*PAGE, *listed("liked"), "spplay liked 0",
                               "await playing 1 5000", "wait 700", "spfake drop-after 0", "await playing 0 8000", "dump", "np", "wait 400", "dump", "wait 700",
                               "dump", "spfake net-back", "key play down", "key play up", "wait 900", "playing",
                               "dump"], settings="display.timeout=0\n", paced=True)
    d = dumps(out)
    assert "No connection" in d[0], f"lost source: no toast\n{out}"
    p = playings(out)
    assert p and p[-1] == 1, f"lost source: Play did not carry on {p}\n{out}"
    before, held, after = elapsed(d[1]), elapsed(d[2]), elapsed(d[3])
    assert before is not None and before == held, f"lost source: the place moved while paused {before} {held}\n{out}"
    assert after is not None and after >= before, f"lost source: Play restarted ({before} then {after})\n{out}"
    assert after != "0:00", f"lost source: started again from the top\n{out}"
    assert 1 not in tracks(out)[1:], f"lost source: the queue skipped on {tracks(out)}\n{out}"
    return "a drop past the read-ahead pauses at the place with the toast; Play carries on from there"


def check_helper_crash_twice(rig):
    out, _ = rig.play("crash", [*PAGE, *listed("liked"), "spplay liked 0", "await playing 1 5000", "spfake crash",
                                "wait 700", "spstate", "playing", "dump", "key play down", "key play up", "wait 1000",
                                "spstate", "playing", "spfake crash", "wait 700", "spstate", "playing", "dump"], paced=True)
    s, p, d = spstates(out), playings(out), dumps(out)
    assert s[-3]["helper"] == "0" and p[0] == 0, f"crash: after the first {s[-3]} {p}\n{out}"
    assert "Spotify stopped" not in d[0], f"crash: a toast on the first loss\n{out}"
    assert "No connection" in d[0], f"crash: the first loss while playing pauses with No connection\n{out}"
    assert s[-2]["helper"] == "1" and p[1] == 1, f"crash: Play restarted it {s[-2]} {p}\n{out}"
    assert s[-1]["helper"] == "0" and p[2] == 0, f"crash: after the second {s[-1]} {p}\n{out}"
    assert "Spotify stopped" in d[-1], f"crash: no toast on the second\n{out}"
    return "a helper crash pauses and Play starts it again; a second within a minute shows Spotify stopped"


def check_restore_offline(rig):
    def setup(d):
        paths = [f"spotify:track:{T(n)}" for n in (2, 1, 4)]
        (d / "state").write_text("r1player-state 1\nfolder=Album Vorbis\nindex=1\nposition_ms=5500\nshuffle=0\nseed=0\n"
                                 "shuffle_first=0\nrepeat=0\nvolume=15\ncount=3\n"
                                 + "".join(f"path={p}\n" for p in paths) + "end\n")
        (d / "spotify").mkdir()
        (d / "spotify/queue").write_text("".join(
            f"{p}\t{t}\tTester\tAlbum Vorbis\t3000\ta1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1\n"
            for p, t in zip(paths, ("Album One", "Forty-Four", "Album Three"))))

    out, _ = rig.play("restore", ["wait 600", "np", "wait 400", "dump", "playing", "wifi-fake net Home -50 psk saved", "wifi on",
                                  "wait 800", "key play down", "key play up", "wait 500", "dump", "playing"], setup=setup, paced=True)
    d, p = dumps(out), playings(out)
    assert "Forty-Four" in d[0], f"restore: the saved title is not shown\n{out}"
    assert elapsed(d[0]) == "0:05" and p[0] == 0, f"restore: paused at the saved place {elapsed(d[0])} {p}\n{out}"
    assert "No connection" not in d[0] and "source gone" not in " ".join(d[0]), f"restore: a toast at start-up\n{out}"
    assert "cannot open" not in out, f"restore: a cannot-open cascade\n{out}"
    assert p[1] == 1 and elapsed(d[1]) in ("0:05", "0:06", "0:07"), f"restore: Play did not carry on {elapsed(d[1])} {p}\n{out}"
    return "a Spotify queue restored with no Wi-Fi shows its titles, paused at its place, quiet; Play carries on"


def check_wifi_off_while_playing(rig):
    out, _ = rig.play("wifi_off", [*PAGE, *listed("liked"), "spplay liked 0", "await playing 1 5000", "wifi off",
                                   "wait 1500", "playing", "dump", "spstate"], paced=True)
    assert playings(out)[-1] == 0, f"wifi off: still playing\n{out}"
    assert "No connection" in dumps(out)[-1], f"wifi off: no toast\n{out}"
    s = spstates(out)[-1]
    assert s["helper"] == "0" and s["account"] == "wifi_off", f"wifi off: {s}\n{out}"
    return "Wi-Fi off while playing pauses with No connection and stops the helper"


def check_ring(rig):
    """A song slow to be heard: pause at the press, a ring in its place once it takes long, pause again; one heard soon
    has no ring."""
    start = [*PAGE, *listed("liked"), "spplay liked 0", "await playing 1 8000", "wait 600"]
    skip = ["key next down", "key next up"]
    rings = lambda out: re.findall(r"^start: (\w+) ring=(\d)", out, re.M)
    slow, _ = rig.play("ring_slow", [*start, "spfake slow-read 800", *skip, "wait 200", "start", "wait 900", "start",
                                     "spfake slow-read 0", "wait 800", "start", "playing"], env={"R1_SPOTIFY_READ_MS": "5000"}, paced=True)
    assert rings(slow) == [("loading", "0"), ("loading", "1"), ("none", "0")], f"ring: {rings(slow)}\n{slow}"
    assert playings(slow)[-1] == 1, f"ring: not playing\n{slow}"
    quick, _ = rig.play("ring_quick", [*start, *skip, *["wait 100", "start"] * 12, "playing"], paced=True)
    assert all(r == "0" for _, r in rings(quick)) and rings(quick)[-1][0] == "none", f"ring: {rings(quick)}\n{quick}"
    return "a slow song shows a ring until it is heard; a quick one none"


def check_ride(rig):
    """Wi-Fi gone for a moment while a song plays: what is read ahead plays on; past it the song waits and goes on by
    itself, unless it is paused meanwhile; a connection that stays away ends as before."""
    start = [*PAGE, *listed("liked"), "spplay liked 0", "await playing 1 5000", "wait 700"]
    lost = [*start, "spfake drop-after 0", "wifi-fake drop 4000", "await playing 0 3500"]

    def held():
        out, _ = rig.play("ride_held", [*start, "wifi-fake drop 1500", "wait 2500", "playing", "spstate", "dump"], paced=True)
        assert playings(out)[-1] == 1 and spstates(out)[-1]["helper"] == "1", f"ride: a short drop stopped it\n{out}"
        assert "No connection" not in dumps(out)[-1] and "waiting for the connection" not in out, f"ride: not quiet\n{out}"

    def waits():
        out, _ = rig.play("ride_waits", [*lost, "np", "wait 400", "start", "dump", "spfake net-back", "await playing 1 6000",
                                         "wait 1200", "start", "dump", "playing"], paced=True)
        before, after = dumps(out)
        assert "waiting for the connection" in out and playings(out)[-1] == 1, f"ride: did not go on by itself\n{out}"
        assert "No connection" not in before + after, f"ride: a toast for a moment's drop\n{out}"
        assert elapsed(after) >= elapsed(before) != "0:00", f"ride: the place moved back\n{out}"
        assert starts(out) == ["loading", "none"], f"ride: the ring {starts(out)}\n{out}"
        assert set(tracks(out)) == {0}, f"ride: skipped on {tracks(out)}\n{out}"

    def paused():
        out, _ = rig.play("ride_paused", [*lost, "wait 300", "key play down", "key play up", "wait 100", "start",
                                          "spfake net-back", "wait 4500", "start", "playing", "spstate"], paced=True)
        assert "waiting for the connection" in out and playings(out)[-1] == 0, f"ride: a pause did not hold\n{out}"
        assert starts(out) == ["none", "none"], f"ride: the ring after a pause {starts(out)}\n{out}"
        assert spstates(out)[-1]["account"] == "signed_in", f"ride: the connection did not come back\n{out}"

    def skipped():
        """Back, but not reading yet (between two tries): Next plays the next song, it does not end in a ring for good."""
        out, _ = rig.play("ride_next", [*start, "spfake drop-after 0", "wifi-fake drop 1200", "await playing 0 5000", "start",
                                        "spfake net-back", "key next down", "key next up", "await playing 1 3000", "start", "playing"],
                          paced=True)
        assert "waiting for the connection" in out and tracks(out)[:2] == [0, 1], f"ride: Next {tracks(out)}\n{out}"
        assert starts(out) == ["loading", "none"] and playings(out)[-1] == 1, f"ride: Next did not play\n{out}"

    def gives_up():
        out, _ = rig.play("ride_over", [*start, "spfake drop-after 0", "wifi-fake drop 30000", "wait 3500", "playing",
                                        "start", "spstate", "dump"], env={"R1_SPOTIFY_RIDE_MS": "2500"}, paced=True)
        assert playings(out)[-1] == 0 and spstates(out)[-1]["helper"] == "0", f"ride: no end\n{out}"
        assert starts(out) == ["none"] and "No connection" in dumps(out)[-1], f"ride: no toast at its end\n{out}"

    with ThreadPoolExecutor(max_workers=5) as pool:
        for f in [pool.submit(c) for c in (held, waits, paused, skipped, gives_up)]:
            f.result()
    return "a moment without Wi-Fi: the song plays on, or waits and goes on by itself; a pause holds; a long one ends it"


def check_quality_pref(rig):
    out, d = rig.play("quality", [*PAGE, "spstate", "spquality 160", "wait 300", "spstate"])
    s = spstates(out)
    assert s[0]["quality"] == "320" and s[1]["quality"] == "160", f"quality: {s}\n{out}"
    assert setting(d, "spotify.quality") == "160", f"quality: settings.ini has {setting(d, 'spotify.quality')}"
    out, d = rig.play("quality2", ["wait 300", "spstate"], settings="spotify.quality=96\n")
    assert spstates(out)[0]["quality"] == "96", f"quality: the saved pref is read at start\n{out}"
    return "spquality saves spotify.quality; the pref is read at start"


def check_signout(rig):
    def setup(d):
        (d / "spotify").mkdir()
        (d / "spotify/credentials.json").write_text("{}")

    out, d = rig.play("signout", [*PAGE, "spstate", "spsignout", "wait 700", "spstate"], setup=setup)
    s = spstates(out)
    assert s[0]["account"] == "signed_in" and s[-1]["account"] == "signed_out", f"signout: {s}\n{out}"
    assert s[-1]["helper"] == "1", f"signout: the helper must keep running for the sign-in card {s[-1]}\n{out}"
    assert not (d / "spotify/credentials.json").exists(), "signout: credentials.json is still there"
    assert setting(d, "spotify.display_name") == ""
    return "sign out: signed_out, credentials.json gone, the helper keeps running"


def check_not_premium(rig):
    """The account's Premium ended: the page says so and gives Retry and Sign out; the helper stays up throughout."""
    def setup(d):
        (d / "spotify").mkdir()
        (d / "spotify/credentials.json").write_text("{}")

    free = [*WIFI, "go spotify", "wait 600", "spfake not-premium", "wait 400"]
    retry = "tapon Retry"
    out, d = rig.play("premium", [*free, "spstate", "dump", retry, "wait 400", "spstate", "spfake premium", retry, "wait 400",
                                  "spstate", *listed("liked"), "spfake not-premium", "spplay liked 0", "wait 600", "dump",
                                  "playing", "spstate", "go streaming", "wait 400", "dump"], setup=setup, paced=True)
    s, texts = spstates(out), dumps(out)
    assert [x["account"] for x in s] == ["not_premium", "not_premium", "signed_in", "not_premium"], f"premium: {s}\n{out}"
    assert s[0]["user"] == "tester" and all(x["helper"] == "1" for x in s), f"premium: {s}\n{out}"
    assert {"Spotify needs Premium", "tester"} <= set(texts[0]) and "Liked Songs" not in texts[0], f"premium: the card {texts[0]}\n{out}"
    assert "Spotify needs Premium" in texts[1] and playings(out) == [0], f"premium: a song played {texts[1]}\n{out}"
    assert "Needs Premium" in texts[2], f"premium: Online {texts[2]}\n{out}"
    assert (d / "spotify/credentials.json").exists(), "premium: the login must be kept for a retry"

    signing_out = ["tapon Sign out", "wait 500", "sheettap Sign out", "wait 800", "spstate", "dump"]
    signing_in = ["spfake phone-signin", "wait 600", "spstate"]
    out, d = rig.play("premium_out", [*free, *signing_out, *signing_in, *signing_out, "spfake premium", *signing_in], setup=setup)
    s = [x["account"] for x in spstates(out)]
    assert s == ["signed_out", "not_premium", "signed_out", "signed_in"], f"premium: sign-out, sign-in {s}\n{out}"
    assert all(INSTRUCTION in t for t in dumps(out)), f"premium: no sign-in card\n{out}"
    assert not (d / "spotify/credentials.json").exists(), "premium: credentials.json is still there"
    return "no Premium: the page, a song and Online say so; Retry looks again; Sign out leads to another account's sign-in"


def check_stopped_signout(rig):
    """A helper that keeps stopping does not hold the saved login."""
    def setup(d):
        (d / "spotify").mkdir()
        (d / "spotify/credentials.json").write_text("{}")

    stopped = [*WIFI, "go spotify", "wait 600", "spfake crash", "wait 500", "sppage 1", "wait 500", "spfake crash", "wait 500"]
    out, d = rig.play("stopped_out", [*stopped, "spstate", "tapon Sign out", "wait 500", "sheettap Sign out", "wait 800", "spstate"], setup=setup)
    s = spstates(out)
    assert s[0]["account"] == "stopped" and s[1]["helper"] == "1", f"stopped: {s}\n{out}"
    assert not (d / "spotify/credentials.json").exists(), "stopped: credentials.json is still there"
    return "a stopped helper's login can be signed out, and the helper starts again without it"


def where(rig, name, script, text, **kw):
    """The centre of the label `text` the screen shows after the script, as a tap (the script is run once to
    look; the real run repeats it)."""
    out, _ = rig.play(name + "_look", [*script, "dumpg"], **kw)
    found = [g for g in geos(out)[-1] if g[4] == text]
    assert found, f"{name}: no label {text!r} after {script}\n{out}"
    x, y, w, h, _ = found[0]
    return f"tap {x + w // 2} {y + h // 2}"


def sp_log(out):
    return [m for m in re.findall(r"^spotify: (.*)$", out, re.M)]


def cover_file(image_hex):
    """The file of an image id's set: sp_cover_key's FNV-1a of the id, its low 60 bits, after a 0."""
    h = 14695981039346656037
    for c in image_hex.lower().encode():
        h = ((h ^ c) * 1099511628211) & (2**64 - 1)
    return f"0{h & (2**60 - 1):015x}.r1c"


def main():
    with tempfile.TemporaryDirectory(prefix="r1spotify-") as tmp:
        rig = Rig(Path(tmp))
        cases = [check_online, check_cached_names, check_wifi_states, check_large_cover, check_refresh, check_artist, check_followed, check_artist_links, check_recent, check_mixes, check_song_radio, check_queue, check_queue_lists, check_album_holds, check_go_album, check_now_playing_album, check_np_service_logo, check_saved_albums, check_album_layouts, check_album_zoom, check_likes, check_playlist_edits, check_playlist_create, check_lists, check_play_album_gapless, check_shuffle_start,
                 check_seek_spotify, check_refused, check_leave_failing, check_blocked, check_plays_nothing, check_login_refused,
                 check_lost_source, check_helper_crash_twice, check_restore_offline,
                 check_wifi_off_while_playing, check_ring, check_ride, check_quality_pref, check_signout, check_not_premium, check_stopped_signout]
        if sys.argv[1:]:  # run only the cases named (check_spotify.py check_lists ...)
            cases = [c for c in cases if c.__name__ in sys.argv[1:]]
        failed = 0
        with ThreadPoolExecutor(max_workers=6) as pool:
            futures = [(case.__name__, pool.submit(case, rig)) for case in cases]
            for name, f in futures:
                try:
                    print(f"ok: {f.result()}")
                except AssertionError as e:
                    failed += 1
                    print(f"FAIL: {name}: {e}")
        if failed:
            print(f"check_spotify: {failed} failed")
            return 1
    print("ok: check_spotify")
    return 0


if __name__ == "__main__":
    sys.exit(main())
