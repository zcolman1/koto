#!/usr/bin/env python3
"""Host check: the podcasts' work (podcasts.c, podnet.c) against podserver.py with the real host r1net
(R1_NET_BIN=build/host/r1net, R1NET_SEARCH_URL at the server), driven by the verify script's `pod` commands.

Run from the repo root after `make host fixtures`. Each case has a rig of its own (an empty card, its library
database and user.db beside it, a state directory, a server) and runs side by side with the others; a case that needs
user.db's ids runs the app again in the same rig. Wi-Fi is wifistack's fake with a saved network in range (none in
the no-network case); the podcasts' Wi-Fi linger is 300 ms. The cases read behaviour only: the log (toasts are
logged "podcasts: toast: <text>"), the `pod`/`podwait` answers, `wifistate`, user.db, settings.ini and the card's
files. `check_podcasts.py case_download ...` runs only those named.
"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
import os
from pathlib import Path
import re
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from paced_pcm import PacedFifo  # noqa: E402
from tlsserve import CA as TLS_CA  # noqa: E402
from podserver import FIX, PodServer  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/koto"
NET = REPO / "build/host/r1net"
MB = 1024 * 1024
WIFI = ["wifi-fake net Home -50 psk saved"]
DAY = 86400
T0 = 1700000000  # 2023-11-14


class Rig:
    def __init__(self, base, srv):
        self.base = base
        self.srv = srv
        self.card = base / "card"
        self.card.mkdir()
        self.state = base / "state"
        self.state.mkdir()
        (self.state / "settings.ini").write_text("setup.done=1\n")
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                        R1_WIFI_FAKE="1", R1_LIBRARY_ROOT=str(self.card), R1_LIBRARY_DB=str(base / "db/library.db"),
                        R1_STATE_DIR=str(self.state), R1_NET_BIN=str(NET), R1NET_SEARCH_URL=srv.url("/search"),
                        R1_POD_WIFI_LINGER_MS="300")

    def run(self, script, settings="", env=None, timeout=300):
        """The app on the script (Wi-Fi's fake network first); its log."""
        if settings:
            (self.state / "settings.ini").write_text("setup.done=1\n" + settings)
        path = self.state / "verify.txt"
        path.write_text("\n".join(["wait 300", *script, "quit"]) + "\n")
        r = subprocess.run([str(BIN)], env=dict(self.env, R1_VERIFY=str(path), **(env or {})), text=True,
                           capture_output=True, timeout=timeout)
        out = r.stdout + r.stderr
        assert r.returncode == 0, f"exit {r.returncode}\n{out}"
        assert "verify: cannot read" not in out, f"a verify command is unknown\n{out}"
        return out

    def db(self, sql, *args):
        con = sqlite3.connect(self.base / "db/user.db")
        try:
            return con.execute(sql, args).fetchall()
        finally:
            con.close()

    def new_count(self, show):
        """userdata_show_counts' "new": found == shows.checked, found != 0, not played, not downloaded."""
        return self.db("SELECT count(*) FROM episodes e JOIN shows s ON s.id = e.show WHERE s.id = ? AND"
                       " e.found = s.checked AND e.found != 0 AND e.played = 0 AND e.file = ''", show)[0][0]

    def files(self):
        """Every file under the card's Podcasts/, relative to the card."""
        root = self.card / "Podcasts"
        return sorted(str(p.relative_to(self.card)) for p in root.rglob("*") if p.is_file()) if root.exists() else []

    def subscribe(self, name):
        """A first run that subscribes to the server's show name; its log."""
        out = self.run([*WIFI, f"pod subscribe {self.srv.feed_url(name)}", "podwait idle 30000"])
        assert "podcasts: toast: Subscribed" in out, out
        return out

    def episode_id(self, guid):
        return self.db("SELECT id FROM episodes WHERE guid = ?", guid)[0][0]


def cover_key(url):
    """podlogic's pod_cover_key: "S" and 15 hex digits of the address's FNV-1a."""
    h = 14695981039346656037
    for b in url.encode():
        h = ((h ^ b) * 1099511628211) & (2 ** 64 - 1)
    return "S%015x" % (h & 0xFFFFFFFFFFFFFFF)


def png_too_large(path):
    """A PNG that says it is 9000 x 9000: over thumb_png's 8000 a side, refused before any row."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    ihdr = struct.pack(">IIBBBBB", 9000, 9000, 8, 2, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(b"\0" * 64)) +
                     chunk(b"IEND", b""))
    return path


def toasts(out):
    return re.findall(r"^podcasts: toast: (.*)$", out, re.M)


def podwaits(out):
    return re.findall(r"^podwait: (\w+) (\w+)$", out, re.M)


def wifistates(out):
    return [int(m) for m in re.findall(r"^wifistate: on=(\d)", out, re.M)]


def fork_show(srv, extra=()):
    srv.show("fork", "Fork Talk", "Jo Cook", [srv.episode("f1", "Knives Out", T0),
                                              srv.episode("f2", "Spoons: In/Out?", T0 + DAY),
                                              srv.episode("f3", "Ladles", T0 + 2 * DAY, "tone_long.mp3"), *extra])


def case_crash_leftovers(rig):
    """What a power cut leaves is cleared by the next run: of the covers, one damaged (its file named and as long as it
    should be, part of it never written), a picture taken in and not made; a good one stays. Of the work directory,
    fetches cut short."""
    fork_show(rig.srv)
    rig.srv.show("forest", "Forest Fork", "Ann Oak", [rig.srv.episode("o1", "Trees", T0)])
    rig.run([*WIFI, "pod listen", "pod search fork", "podwait idle 30000", "wait 1500"])
    covers = rig.base / "db/spotify-covers"
    made = sorted(covers.glob("0*.r1c"))
    assert len(made) >= 2, made
    with made[0].open("r+b") as f:
        f.seek(40960)
        f.write(b"\0" * 4096)
    good = made[1].read_bytes()
    left = [covers / "Sfffffffffffffff.in", covers / "0123456789abcdef.r1c.tmp", rig.base / "db/podcover-x",
            rig.base / "db/radiologo-x.part"]
    for f in left:
        f.write_bytes(b"cut")
    rig.run(["wait 9500"])  # (the work directory's are cleared 8 s in)
    assert not [f for f in [made[0], *left] if f.exists()]
    assert made[1].read_bytes() == good
    return "a damaged cover, a picture taken in and cut fetches cleared; a good cover kept"


def case_subscribe_via_search(rig):
    """A search finds the show (covers made), a tap subscribes: user.db has the show and its 3 episodes, none new;
    Wi-Fi, off before, is turned on for the work and back off after it."""
    srv = rig.srv
    fork_show(srv)
    srv.show("forest", "Forest Fork", "Ann Oak", [srv.episode("o1", "Trees", T0)])
    srv.show("other", "Something Else", "Bo", [srv.episode("x1", "X", T0)])
    feed = srv.feed_url("fork")
    out = rig.run([*WIFI, "wifistate", "pod listen", "pod search fork", "pod state", "podwait idle 30000",
                   "wait 1500", "pod results", f"pod subscribe {feed}", "pod state", "podwait idle 30000",
                   "pod results", "wait 1500", "wifistate"])
    assert "podstate: busy=searching i=0 n=0" in out, out
    assert "podstate: busy=checking i=1 n=1" in out, out
    assert podwaits(out) == [("idle", "ok"), ("idle", "ok")], out
    results = re.findall(r"^podresult: (\d) (\S+) (\S+) (.*)$", out, re.M)
    assert len(results) == 4, results  # two before the subscribe, two after
    before = {r[3]: r for r in results[:2]}
    after = {r[3]: r for r in results[2:]}
    assert set(before) == {"Fork Talk", "Forest Fork"}, before
    assert before["Fork Talk"][0] == "0" and after["Fork Talk"][0] == "1" and after["Forest Fork"][0] == "0", results
    key = before["Fork Talk"][1]
    assert re.fullmatch(r"S[0-9a-f]{15}", key), key
    covers = rig.base / "db/spotify-covers"
    assert (covers / f"0{key[1:]}.r1c").exists(), sorted(os.listdir(covers)) if covers.exists() else "no dir"
    assert "pod: changed" in out, out
    assert toasts(out) == ["Subscribed"], toasts(out)
    shows = rig.db("SELECT id, feed, title, author, cover_key, checked FROM shows")
    assert len(shows) == 1 and shows[0][1:4] == (feed, "Fork Talk", "Jo Cook"), shows
    assert shows[0][4] == cover_key(srv.url("/art/fork.jpg")), shows  # the feed's own, once made (the search's before)
    eps = rig.db("SELECT guid, title, published FROM episodes ORDER BY published")
    assert eps == [("f1", "Knives Out", T0), ("f2", "Spoons: In/Out?", T0 + DAY), ("f3", "Ladles", T0 + 2 * DAY)], eps
    assert rig.new_count(shows[0][0]) == 0, "none new after a subscribe"
    assert wifistates(out) == [0, 0], out  # off before, and back off after
    assert "podcasts: turning Wi-Fi on" in out and "podcasts: Wi-Fi back off" in out, out
    assert "duties: podcasts busy: no suspend" in out and "duties: podcasts idle" in out, out
    assert re.search(r"^wifi\.on=0$", (rig.state / "settings.ini").read_text(), re.M), "wifi.on saved as off"
    return "search: 2 of 3 shows, covers made; subscribe: show + 3 episodes, none new; Wi-Fi off, on, off"


def case_refresh_new(rig):
    """A second version of the feed: the refresh finds one new episode ("Checking 1 of 1"); a feed that fails toasts
    "<Show>: couldn't check" and the rest carry on."""
    srv = rig.srv
    fork_show(srv)
    srv.show("bad", "Bad Show", "Nobody", [srv.episode("b1", "B", T0)])
    rig.subscribe("fork")
    rig.subscribe("bad")
    srv.fail("/feed/bad.xml", 500)
    fork_show(srv, [srv.episode("f4", "Forks Again", T0 + 3 * DAY)])
    out = rig.run([*WIFI, "pod refresh", "pod state", "podwait idle 30000"])
    states = re.findall(r"^podstate: busy=(\w+) i=(\d+) n=(\d+)$", out, re.M)
    assert states == [("checking", "1", "2")], states
    fork = rig.db("SELECT id FROM shows WHERE title = 'Fork Talk'")[0][0]
    bad = rig.db("SELECT id FROM shows WHERE title = 'Bad Show'")[0][0]
    assert rig.new_count(fork) == 1, rig.db("SELECT guid, found FROM episodes")
    assert rig.db("SELECT title FROM episodes WHERE show = ? AND found = (SELECT checked FROM shows WHERE id = ?)",
                  fork, fork) == [("Forks Again",)]
    assert rig.new_count(bad) == 0
    assert toasts(out) == ["Bad Show: couldn't check"], toasts(out)
    return "refresh: 1 new in Fork Talk, \"Bad Show: couldn't check\", Checking 1 of 2"


def case_latest_button(rig):
    """The show header's button with no episode begun is the newest episode's, never an older download's: not
    downloaded, one tap downloads it (the button counts the download) and plays it once it is down; played, it is
    Replay latest. A row's tap meanwhile forgets the play."""
    fork_show(rig.srv)
    rig.subscribe("fork")
    older = rig.episode_id("f2")
    show = ["go podcasts", "wait 400", "tapon Fork Talk", "wait 400", "dump"]
    rig.srv.throttle("/audio/tone_long.mp3", 400_000)
    out = rig.run([*WIFI, f"pod download {older}", "podwait idle 30000", *show, "tapon Play latest", "wait 300",
                   "tapon Knives Out", "podwait idle 30000", "wait 600", "playing"])
    assert "tapon: none" not in out and re.search(r"^playing: 0$", out, re.M), out
    assert rig.db("SELECT count(*) FROM episodes WHERE file != ''") == [(3,)]
    newest = rig.episode_id("f3")
    show[2] = "tapon 2 downloaded"
    fifo = PacedFifo(rig.base / "pcm", 44100 * 4)
    try:
        out = rig.run([*WIFI, f"pod delete {newest}", *show, "tapon Play latest", "wait 200", "dump",
                       "podwait idle 30000", "await playing 1 30000", "wait 400"], env={"R1_PCM": fifo.pcm})
    finally:
        fifo.close()
    assert "tapon: none" not in out and "await: timed out" not in out, out
    assert re.search(r"^dump: \d+ Downloading", out, re.M), out
    assert rig.db("SELECT file != '' FROM episodes WHERE guid = 'f3'") == [(1,)]
    with sqlite3.connect(rig.base / "db/user.db") as db:
        db.execute("UPDATE episodes SET played = 1, pos_ms = 0 WHERE guid = 'f3'")
    show[2] = "tapon 3 downloaded"
    out = rig.run(show)
    assert re.search(r"^dump: \d+ Replay latest$", out, re.M), out
    return "Play latest downloads the newest episode and plays it, not after a row's tap; Replay latest once played"


def case_resume_button(rig):
    """The show header's button: Play latest while no episode is begun, whatever is downloaded; Resume for the one begun
    last, not the newest, with the time left, which plays it and then pauses it. One opened for a few
    seconds is not begun. The subscription is in the bar; Subscribe is the button of a show not subscribed to."""
    fork_show(rig.srv)
    rig.subscribe("fork")
    ids = [rig.episode_id(g) for g in ("f2", "f3")]
    # The Continue card repeats the show title. Open the show row via its count.
    show = ["go podcasts", "wait 400", "tapon 2 downloaded", "wait 400", "dump"]
    tick, plus = "\ue184", "\ue3d6"
    out = rig.run([*WIFI, *(f"pod download {i}" for i in ids), "podwait idle 30000", *show])
    assert re.search(r"^dump: \d+ Play latest$", out, re.M) and "Resume" not in out and tick in out, out
    assert "3 episodes \u00b7 2 downloaded" in out, out

    def begun(played, pos=31000):
        with sqlite3.connect(rig.base / "db/user.db") as db:
            db.execute("UPDATE episodes SET pos_ms = 31000, placed = 1, duration_ms = 1530000 WHERE guid = 'f3'")
            db.execute("UPDATE episodes SET pos_ms = ?, placed = 2, duration_ms = 1411000, played = ?"
                       " WHERE guid = 'f2'", (pos, played))
    begun(0)
    out = rig.run(show)
    assert "Resume \u00b7 23 min left" in out and "Play latest" not in out and tick in out, out
    assert "3 episodes \u00b7 2 downloaded" in out, out
    begun(0, 5000)  # opened and left at once
    out = rig.run(show)
    assert "Resume \u00b7 25 min left" in out, out
    begun(1)  # played: the one begun before it
    fifo = PacedFifo(rig.base / "pcm", 44100 * 4)  # in real time: the null PCM is at the episode's end at once
    try:
        out = rig.run([*show, "tapon Resume \u00b7 25 min left", "await playing 1 30000", *show, "tapon Pause",
                       "await playing 0 30000", "wait 400", "dump"], env={"R1_PCM": fifo.pcm})
    finally:
        fifo.close()
    assert "tapon: none" not in out and "await: timed out" not in out, out
    assert "Resume" in out[out.rindex("tapon:"):], out
    fork = rig.db("SELECT id FROM shows")[0][0]
    show[2] = "tapon Not subscribed \u00b7 2 downloaded"
    out = rig.run([f"pod unsubscribe {fork} 0", *show])  # kept for its downloads
    assert "Resume" in out and plus in out and tick not in out, out
    with sqlite3.connect(rig.base / "db/user.db") as db:
        db.execute("UPDATE episodes SET pos_ms = 0")
    out = rig.run(show)
    assert re.search(r"^dump: \d+ Subscribe$", out, re.M) and "Play latest" not in out and plus not in out, out
    return "show header resumes the episode begun last and pauses it; Play latest with none; the subscription in the bar"


def case_sleep_seek(rig):
    """Paused, scrub back within the fade, then back to its exact boundary."""
    fork_show(rig.srv)
    rig.subscribe("fork")
    ep = rig.episode_id("f3")
    fifo = PacedFifo(rig.base / "pcm", 44100 * 4)
    try:
        out = rig.run([*WIFI, f"pod download {ep}", "podwait idle 30000", f"episode {ep}",
                       "await playing 1 30000", "wait 700", "key play down", "wait 60", "key play up",
                       "await playing 0 30000", "wait 300", "seek 58000", "sleep -1", "wait 400",
                       "seek 50000", "wait 400", "seek 45000", "wait 400", "npstate"],
                      env={"R1_PCM": fifo.pcm})
    finally:
        fifo.close()
    assert "await: timed out" not in out and "sleep=chapter" in out, out
    changes = re.findall(r"^sleep: (fade|volume) (\d+)$", out, re.M)
    assert len(changes) >= 3 and changes[:2] == [("fade", "133"), ("fade", "666")] and changes[2][0] == "volume", out
    return "a paused seek follows the new fade level and restores volume at 15 seconds"


def case_resume_seek(rig):
    """A paused seek on a restored queue replaces the old pause and saved place."""
    fork_show(rig.srv)
    rig.subscribe("fork")
    ep = rig.episode_id("f3")
    fifo = PacedFifo(rig.base / "pcm", 44100 * 4)
    try:
        out = rig.run([*WIFI, f"pod download {ep}", "podwait idle 30000", f"episode {ep}",
                       "await playing 1 30000", "wait 800", "key play down", "wait 60", "key play up",
                       "await playing 0 30000", "wait 300"], env={"R1_PCM": fifo.pcm})
    finally:
        fifo.close()
    assert "await: timed out" not in out, out
    with closing(sqlite3.connect(rig.base / "db/user.db")) as db:
        with db:
            db.execute("UPDATE episodes SET paused_at = 1 WHERE id = ?", (ep,))
    # Seek immediately during startup restore (before EV_TRACK arrives), then confirm the new place sticks.
    out = rig.run(["seek 18000", "wait 1400"])
    place = rig.db("SELECT pos_ms, paused_at FROM episodes WHERE id = ?", ep)[0]
    assert place[0] == 18000 and place[1] > 1, (place, out)
    with closing(sqlite3.connect(rig.base / "db/user.db")) as db:
        with db:
            db.execute("UPDATE episodes SET paused_at = 1 WHERE id = ?", (ep,))
    out = rig.run(["wait 600", "seek 25000", "wait 1400"])
    place = rig.db("SELECT pos_ms, paused_at FROM episodes WHERE id = ?", ep)[0]
    assert place[0] == 25000 and place[1] > 1, (place, out)
    with closing(sqlite3.connect(rig.base / "db/user.db")) as db:
        with db:
            db.execute("UPDATE episodes SET paused_at = 1 WHERE id = ?", (ep,))
    fifo = PacedFifo(rig.base / "pcm2", 44100 * 4)
    try:
        out = rig.run(["wait 600", "book-skip 10000", "wait 200", "key play down", "wait 60", "key play up",
                       "await playing 1 30000", "wait 800"], env={"R1_PCM": fifo.pcm})
    finally:
        fifo.close()
    assert "await: timed out" not in out and "resume rewound" not in out, out
    pos = rig.db("SELECT pos_ms FROM episodes WHERE id = ?", ep)[0][0]
    assert 35000 <= pos < 40000, (pos, out)
    return "paused seek replaces the saved place and resume respects a manual skip"


def replay_after_end(rig, reset):
    fork_show(rig.srv)
    rig.subscribe("fork")
    ep = rig.episode_id("f3")
    action = ["seek 25000", f"episode-mark {ep} 0"] if reset else ["key next down", "wait 60", "key next up"]
    fifo = PacedFifo(rig.base / "pcm", 44100 * 4)
    try:
        out = rig.run([*WIFI, f"pod download {ep}", "podwait idle 30000", f"episode {ep}",
                       "await playing 1 30000", "wait 600", "seek 58500", "await playing 0 30000",
                       "wait 400", *action, "wait 600",
                       "key play down", "wait 60", "key play up", "await playing 1 30000", "wait 1600",
                       "key play down", "wait 60", "key play up", "await playing 0 30000", "wait 400"],
                      settings="book.next_forward=0\n", env={"R1_PCM": fifo.pcm})
    finally:
        fifo.close()
    assert "await: timed out" not in out, out
    pos, played = rig.db("SELECT pos_ms, played FROM episodes WHERE id = ?", ep)[0]
    assert 0 < pos < 5000 and not played, (pos, played, out)
    return "replay starts at zero and saves progress"


def case_replay_after_end(rig):
    return replay_after_end(rig, False)


def case_mark_after_end(rig):
    return replay_after_end(rig, True)


def case_next_forward(rig):
    """Next with book.next_forward on: 30 s on in the episode, not to the next one."""
    fork_show(rig.srv, [rig.srv.episode("f4", "Whisks", T0 + 3 * DAY)])
    rig.subscribe("fork")
    ids = [rig.episode_id(g) for g in ("f4", "f3")]
    rig.run([*WIFI, *(f"pod download {i}" for i in ids), "podwait idle 30000"])
    fifo = PacedFifo(rig.base / "pcm", 44100 * 4)  # in real time, as in case_resume_button
    try:
        out = rig.run([f"episode {ids[1]}", "await playing 1 30000", "wait 1000", "key next down", "wait 60", "key next up",
                       "wait 900", "key play down", "wait 60", "key play up", "await playing 0 30000", "wait 500"],
                      settings="book.next_forward=1\n", env={"R1_PCM": fifo.pcm})
    finally:
        fifo.close()
    assert "await: timed out" not in out, out
    pos = dict(rig.db("SELECT guid, pos_ms FROM episodes"))
    assert 30000 < pos["f3"] < 40000 and pos["f4"] == 0, (pos, out)
    # Paused, to the episode's end, and from there to the next one; that one played out, Next starts nothing again.
    nxt = ["key next down", "wait 60", "key next up", "wait 900"]
    with sqlite3.connect(rig.base / "db/user.db") as db:
        db.execute("UPDATE episodes SET pos_ms = 0")
    fifo = PacedFifo(rig.base / "pcm2", 44100 * 4)
    try:
        out = rig.run([f"episode {ids[1]}", "await playing 1 30000", "wait 500", "key play down", "wait 60", "key play up",
                       "await playing 0 30000", *nxt, *nxt, "mini", *nxt, "mini", "playing", "key play down", "wait 60",
                       "key play up", "await playing 1 30000", "await playing 0 30000", "wait 500", "volume", *nxt, "playing"],
                      settings="book.next_forward=1\n", env={"R1_PCM": fifo.pcm})
    finally:
        fifo.close()
    assert "await: timed out" not in out, out
    assert re.findall(r"^mini: (.*)$", out, re.M) == ["Ladles", "Whisks"], out
    assert re.findall(r"^playing: (\d)$", out, re.M) == ["0", "0"], out
    assert "book: to file" not in out[out.rindex("\nvolume: "):], out  # nothing started again, however short
    return "with its switch on, Next moves 30 s on in an episode, to the next one from its end, and restarts none played out"


def case_raw_aac(rig):
    """An episode of raw AAC (ADTS), saved as .aac: it plays, seeks forwards and back, goes on from its place after a
    restart, and is played once it ends."""
    srv = rig.srv
    fork_show(srv, [srv.episode("f4", "Tongs", T0 + 3 * DAY, "radio.aac", duration="0:20", kind="audio/aac",
                                path="/audio/radio.aac?id=4")])
    rig.subscribe("fork")
    ep = rig.episode_id("f4")
    toggle = ["key play down", "wait 60", "key play up"]
    outs = []

    def run(name, script):
        fifo = PacedFifo(rig.base / name, 44100 * 4)
        try:
            outs.append(rig.run(script, settings="book.next_forward=0\n", env={"R1_PCM": fifo.pcm}))
        finally:
            fifo.close()
        assert "await: timed out" not in outs[-1] and "seek failed" not in outs[-1], outs[-1]
        return rig.db("SELECT pos_ms, played FROM episodes WHERE id = ?", ep)[0]

    pos, played = run("pcm", [*WIFI, f"pod download {ep}", "podwait idle 30000", f"episode {ep}",
                              "await playing 1 30000", "wait 600", "seek 14000", "wait 600", "seek 9000", "wait 600",
                              *toggle, "await playing 0 30000", "wait 400"])
    assert rig.db("SELECT file FROM episodes WHERE id = ?", ep)[0][0].endswith("Tongs.aac"), rig.files()
    assert 9000 <= pos < 13000 and not played, (pos, played, outs)
    start = pos
    pos, played = run("pcm2", ["wait 600", *toggle, "await playing 1 30000", "wait 1500", *toggle,
                               "await playing 0 30000", "wait 400"])
    assert start - 5000 < pos < start + 5000 and pos > 5000 and not played, (start, pos, played, outs)
    pos, played = run("pcm3", ["wait 600", "seek 18000", "wait 200", *toggle, "await playing 1 30000",
                               "await playing 0 30000", "wait 400"])
    assert played, (pos, played, outs)
    return "a raw AAC episode plays, seeks, resumes after a restart and ends"


def case_download(rig):
    """A download: the file under Podcasts/<Show>/ (a safe name), no .part left, episodes.file set; standby held
    off meanwhile."""
    srv = rig.srv
    fork_show(srv)
    rig.subscribe("fork")
    ep = rig.episode_id("f2")
    out = rig.run([*WIFI, f"pod download {ep}", "pod state", f"pod download {ep}", "podwait idle 30000",
                   f"pod dl {ep}"])
    assert f"pod: download {ep} ok" in out and f"pod: download {ep} refused" in out, out  # once only
    assert "podstate: busy=downloading i=0 n=0" in out, out
    rel = "Podcasts/Fork Talk/2023-11-15 Spoons_ In_Out_.mp3"
    assert rig.files() == [rel], rig.files()
    assert (rig.card / rel).read_bytes() == (FIX / "tone.mp3").read_bytes()
    assert rig.db("SELECT file FROM episodes WHERE id = ?", ep) == [(rel,)]
    assert f"poddl: {ep} 0 0 0" in out, out
    assert "duties: podcasts busy: no suspend" in out, out
    assert toasts(out) == [], toasts(out)
    again = rig.run([*WIFI, f"pod download {ep}"])
    assert f"pod: download {ep} refused" in again, again  # downloaded already
    return f"download: {rel}, no .part, user.db file set"


def case_cancel(rig):
    """A download cancelled half way: no file and no .part left, nothing in user.db."""
    srv = rig.srv
    fork_show(srv)
    srv.throttle("/audio/tone_long.mp3", 200000)
    rig.subscribe("fork")
    ep = rig.episode_id("f3")
    out = rig.run([*WIFI, f"pod download {ep}", f"podhave {ep} 100000 30000", f"pod cancel {ep}", f"pod dl {ep}",
                   "podwait idle 30000", "wait 300"])
    assert f"podhave: {ep} ok" in out, out
    assert f"poddl: {ep} 0 0 0" in out, out
    assert podwaits(out) == [("idle", "ok")], out
    assert rig.files() == [], rig.files()
    assert rig.db("SELECT file FROM episodes WHERE id = ?", ep) == [("",)]
    return "cancel mid-download: no file, no .part"


def case_space(rig):
    """A download that would leave less than 500 MB free is refused: "Not enough space on the card"."""
    srv = rig.srv
    fork_show(srv)
    rig.subscribe("fork")
    ep = rig.episode_id("f1")
    size = (FIX / "tone.mp3").stat().st_size
    out = rig.run([f"pod download {ep}"], env={"R1_POD_FREE_BYTES": str(500 * MB + size - 1)})
    assert f"pod: download {ep} refused" in out, out
    assert toasts(out) == ["Not enough space on the card"], toasts(out)
    ok = rig.run([*WIFI, f"pod download {ep}", "podwait idle 30000"], env={"R1_POD_FREE_BYTES": str(500 * MB + size)})
    assert f"pod: download {ep} ok" in ok and len(rig.files()) == 1, ok
    return "500 MB floor: refused 1 byte short, started at the boundary"


def case_import(rig):
    """An OPML file of 3 feeds (one broken, one followed already counted out) on the card: listed, then imported:
    "Subscribed to 2 shows, 1 failed"."""
    srv = rig.srv
    fork_show(srv)
    srv.show("forest", "Forest Fork", "Ann Oak", [srv.episode("o1", "Trees", T0)])
    srv.show("third", "Third Show", "Cy", [srv.episode("t1", "T", T0)])
    rig.subscribe("third")
    opml = rig.card / "subs.opml"
    outlines = "".join(f'<outline type="rss" text="{t}" xmlUrl="{u}"/>' for t, u in (
        ("Fork Talk", srv.feed_url("fork")), ("Forest Fork", srv.feed_url("forest")),
        ("Broken", srv.url("/feed/missing.xml")), ("Third", srv.feed_url("third"))))
    opml.write_text(f'<?xml version="1.0"?><opml version="2.0"><body>{outlines}</body></opml>')
    (rig.card / "Podcasts").mkdir()
    (rig.card / "Podcasts/old.OPML").write_text("<opml/>")
    (rig.card / "LocalSend").mkdir()
    (rig.card / "LocalSend/phone.opml").write_text("<opml/>")
    (rig.card / "notes.txt").write_text("x")
    out = rig.run([*WIFI, "pod files", f"pod import {opml}", *["wait 100", "pod state"] * 10, "podwait idle 30000"])
    files = re.findall(r"^podfile: (.*)$", out, re.M)
    assert sorted(files) == sorted(str(rig.card / f) for f in ("subs.opml", "Podcasts/old.OPML",
                                                                "LocalSend/phone.opml")), files
    assert re.search(r"^podstate: busy=importing i=\d n=3$", out, re.M), out
    assert toasts(out) == ["Subscribed to 2 shows, 1 failed"], toasts(out)
    titles = sorted(t for (t,) in rig.db("SELECT title FROM shows"))
    assert titles == ["Forest Fork", "Fork Talk", "Third Show"], titles
    return "OPML files listed (root, Podcasts/, LocalSend/); import: 2 subscribed, 1 failed"


def case_unsubscribe(rig):
    """Unsubscribe keeping the downloads (the show kept, not subscribed, with its downloaded episode and its file), and
    deleting them (the show, the file and its folder go); a delete of one download first."""
    srv = rig.srv
    fork_show(srv)
    srv.show("forest", "Forest Fork", "Ann Oak", [srv.episode("o1", "Trees", T0), srv.episode("o2", "Moss", T0 + 9)])
    rig.subscribe("fork")
    rig.subscribe("forest")
    f1, o1, o2 = rig.episode_id("f1"), rig.episode_id("o1"), rig.episode_id("o2")
    rig.run([*WIFI, f"pod download {f1}", f"pod download {o1}", f"pod download {o2}", "podwait idle 30000"])
    assert len(rig.files()) == 3, rig.files()
    fork = rig.db("SELECT id FROM shows WHERE title = 'Fork Talk'")[0][0]
    forest = rig.db("SELECT id FROM shows WHERE title = 'Forest Fork'")[0][0]
    out = rig.run([f"pod delete {o2}", f"pod unsubscribe {fork} 0", f"pod unsubscribe {forest} 1"])
    assert f"pod: delete {o2} ok" in out and f"pod: unsubscribe {fork} ok" in out, out
    assert f"pod: unsubscribe {forest} ok" in out, out
    assert rig.files() == ["Podcasts/Fork Talk/2023-11-14 Knives Out.mp3"], rig.files()
    assert not (rig.card / "Podcasts/Forest Fork").exists()
    assert rig.db("SELECT id, subscribed FROM shows") == [(fork, 0)], rig.db("SELECT id, subscribed FROM shows")
    assert rig.db("SELECT id, file FROM episodes") == [(f1, "Podcasts/Fork Talk/2023-11-14 Knives Out.mp3")]
    return "unsubscribe: kept downloads stay with their show (not subscribed), deleted ones go with their folder"


def tls_rig(rig):
    """rig on an HTTPS server instead (tlsserve.py: its future certificate is what an unset clock sees), with the
    clock's retries 20 times sooner."""
    srv = PodServer(tls=True).__enter__()
    rig.srv = srv
    rig.env.update(R1NET_SEARCH_URL=srv.url("/search"), R1NET_TEST_ROOTS=str(TLS_CA), R1_WIFI_RETRY_SCALE="0.05")
    return srv


def with_rig(case):
    def run_case():
        with tempfile.TemporaryDirectory(prefix="r1pod-") as tmp, PodServer() as srv:
            return case(Rig(Path(tmp), srv))
    run_case.__name__ = case.__name__
    return run_case


def main():
    cases = [with_rig(c) for c in (case_subscribe_via_search, case_crash_leftovers, case_refresh_new, case_latest_button, case_resume_button, case_sleep_seek, case_resume_seek, case_replay_after_end, case_mark_after_end, case_next_forward, case_raw_aac, case_download,
                                  case_cancel, case_space, case_import, case_unsubscribe)]
    if sys.argv[1:]:
        cases = [c for c in cases if c.__name__ in sys.argv[1:]]
    failed = 0
    with ThreadPoolExecutor(max_workers=6) as pool:
        futures = [(case.__name__, pool.submit(case)) for case in cases]
        for name, f in futures:
            try:
                print(f"ok: {name}: {f.result()}")
            except Exception as e:
                failed += 1
                print(f"FAIL: {name}: {type(e).__name__}: {e}")
    if failed:
        print(f"check_podcasts: {failed} failed")
        sys.exit(1)


if __name__ == "__main__":
    main()
