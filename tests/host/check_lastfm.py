#!/usr/bin/env python3
"""Host check: scrobbling (lastfm.c, r1net's Last.fm jobs on podnet's queue) against lastfmserver.py with the real host
r1net (R1NET_LASTFM_URL, R1NET_LASTFM_KEY=KEY, R1NET_LASTFM_SECRET=SECRET), driven by the verify script's `lastfm`
commands.

Run from the repo root after `make host fixtures`. Needs ffmpeg. Each case has a rig of its own (a card with FLACs of
exact lengths, its library and user.db, a state directory, a server) and runs side by side with the others. Wi-Fi is
wifistack's fake with a saved network in range (none in the no-network cases); the Wi-Fi linger is 300 ms. A counted
play is real: the track plays through a FIFO read at 16 times its rate, Now Playing open, so a 32 s track counts after
about a second, with 16 s listened. The cases read behaviour only: the log (toasts are logged "<module>: toast: <text>"),
`lastfmstate`, `wifistate`, user.db, settings.ini and what the server took. `check_lastfm.py check_saved ...` runs only those named.
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lastfmserver import KEY, SECRET, LastFmServer  # noqa: E402
from paced_pcm import PacedFifo  # noqa: E402
from podserver import PodServer  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/r1player"
NET = REPO / "build/host/r1net"
WIFI = ["wifi-fake net Home -50 psk saved"]
RATE = 44100 * 4 * 16  # the FIFO: 44.1 kHz, 16-bit stereo, 16 times over
# Now Playing asks for a position every 500 ms of the track: each is credited whole however fast the FIFO runs
PLAY = ["np", "wait 200", "key play down", "key play up", "await playing 1 5000"]
SONGS = ("Song A", "Song B", "Song C")
NO_WIFI_TOAST = "No Wi-Fi"
UNREACHABLE = "Couldn't reach Last.fm"
REFUSED = "Last.fm refused the request"
DAILY = "Last.fm's daily limit reached"
NO_KEY = "Last.fm isn't set up on this build"
STATE = re.compile(r"^lastfm: signed_in=(\d) stale=(\d) sending=(\d) signing_in=(\d) auto=(\d) user=(.*?) waiting=(\d+) "
                   r"rejected=(\d+) last_sent=(\d+) problem=(.*?) signin_msg=(.*)$", re.M)


def states(out):
    """Each `lastfmstate` of a run, as a dict with numbers."""
    return [dict(signed_in=int(m[0]), stale=int(m[1]), sending=int(m[2]), signing_in=int(m[3]), auto=int(m[4]),
                 user=m[5], waiting=int(m[6]), rejected=int(m[7]), last_sent=int(m[8]), problem=m[9], signin_msg=m[10])
            for m in STATE.findall(out)]


def toasts(out):
    return re.findall(r"^(?:lastfm|podcasts): toast: (.*)$", out, re.M)


def wifistates(out):
    return [int(m) for m in re.findall(r"^wifistate: on=(\d)", out, re.M)]


class Rig:
    def __init__(self, base, srv, pod=None):
        self.base = base
        self.srv = srv
        srv.delay = 0.2  # `lastfmwait sending` always sees a send
        self.card = base / "card"
        self.card.mkdir()
        self.state = base / "state"
        self.state.mkdir()
        self.env = {k: v for k, v in os.environ.items() if not k.startswith(("R1_", "R1NET_"))}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                        R1_WIFI_FAKE="1", R1_LIBRARY_ROOT=str(self.card), R1_LIBRARY_DB=str(base / "db/library.db"),
                        R1_STATE_DIR=str(self.state), R1_NET_BIN=str(NET), R1_POD_WIFI_LINGER_MS="300",
                        R1NET_LASTFM_URL=srv.url(), R1NET_LASTFM_KEY=KEY, R1NET_LASTFM_SECRET=SECRET)
        if pod:
            self.env["R1NET_SEARCH_URL"] = pod.url("/search")
        (self.state / "settings.ini").write_text("setup.done=1\n")
        self.nruns = 0

    def track(self, rel, seconds=32, **tags):
        """A FLAC of exactly that length (its tags as given: artist, title, album, genre) on the card."""
        path = self.card / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        meta = [a for k, v in tags.items() for a in ("-metadata", f"{k}={v}")]
        subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-y", "-f", "lavfi", "-i",
                        f"sine=frequency=330:sample_rate=44100:duration={seconds}", "-ac", "2", *meta, "-c:a", "flac",
                        str(path)], check=True, capture_output=True)
        return path

    def songs(self, names=SONGS):
        """A track for each name, by "Artist" on "Album"; their relative paths."""
        rels = []
        for i, name in enumerate(names):
            rel = f"Artist/Album/{i + 1:02} {name}.flac"
            self.track(rel, artist="Artist", title=name, album="Album", track=str(i + 1))
            rels.append(rel)
        return rels

    def scan(self):
        r = subprocess.run([str(BIN), "--scan"], env=self.env, text=True, capture_output=True, timeout=60)
        assert r.returncode == 0, r.stdout + r.stderr

    def signed_in(self, user="colman", extra=""):
        """settings.ini's text for that user signed in: a session the server takes."""
        return f"lastfm.user={user}\nlastfm.session={self.srv.session(user)}\n{extra}"

    def run(self, script, settings=None, queue=None, env=None, timeout=120, may_time_out=False):
        """The app on the script, its PCM a FIFO at RATE; its log. settings: settings.ini's text from here on. queue:
        music restored paused at its first (relative paths)."""
        self.nruns += 1
        if settings is not None:
            (self.state / "settings.ini").write_text("setup.done=1\n" + settings)
        if queue:
            (self.state / "state").write_text(
                "r1player-state 1\nfolder=Seed\nindex=0\nposition_ms=0\nshuffle=0\nseed=1\nshuffle_first=0\nrepeat=0\n"
                f"volume=15\ncount={len(queue)}\n" + "".join(f"path={self.card / p}\n" for p in queue) + "end\n")
        path = self.state / "verify.txt"
        path.write_text("\n".join(["wait 300", *script, "quit"]) + "\n")
        fifo = PacedFifo(self.base / f"pcm{self.nruns}.fifo", RATE)
        try:
            r = subprocess.run([str(BIN)], env=dict(self.env, R1_VERIFY=str(path), R1_PCM=fifo.pcm, **(env or {})),
                               text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
        finally:
            fifo.close()
        assert r.returncode == 0, f"exit {r.returncode}\n{r.stdout}"
        assert "verify: cannot read" not in r.stdout, f"a verify command is unknown\n{r.stdout}"
        if not may_time_out:
            assert not re.search(r"^lastfmwait: .* timeout$", r.stdout, re.M), r.stdout
        return r.stdout

    def db(self, sql, *args):
        con = sqlite3.connect(self.base / "db/user.db")
        try:
            return con.execute(sql, args).fetchall()
        finally:
            con.close()

    def library(self, sql, *args):
        con = sqlite3.connect(self.base / "db/library.db")
        try:
            con.execute(sql, args)
            con.commit()
        finally:
            con.close()

    def seed(self, titles, start=None):
        """user.db (a run of the app makes it) with these plays waiting, oldest first."""
        if not (self.base / "db/user.db").exists():
            self.run(["wait 10"])
        now = start if start is not None else int(time.time()) - 86400
        con = sqlite3.connect(self.base / "db/user.db")
        try:
            con.executemany("INSERT INTO scrobbles(artist, title, album, started, duration_s) VALUES(?,?,?,?,?)",
                            [("Artist", t, "Album", now + i * 200, 200) for i, t in enumerate(titles)])
            con.commit()
        finally:
            con.close()

    def rows(self):
        return [t for (t,) in self.db("SELECT title FROM scrobbles ORDER BY id")]

    def clear(self):
        """No plays waiting, and the server as new but for its sessions."""
        con = sqlite3.connect(self.base / "db/user.db")
        try:
            con.execute("DELETE FROM scrobbles")
            con.commit()
        finally:
            con.close()
        srv = self.srv
        srv.ignored.clear()
        srv.reject_batch_with.clear()
        srv.errors.clear()
        srv.stalls.clear()
        srv.requests.clear()
        srv.accepted.clear()

    def settings(self):
        return (self.state / "settings.ini").read_text()


def check_signin(rig):
    """A wrong password: "Wrong username or password", not signed in. The right one: signed in, the username as Last.fm
    gives it, the session in settings.ini and the password nowhere; Wi-Fi, off before, on for it and off again. A name
    and password of quotes, &, +, % and non-Latin text sign in too. No connection: "No Wi-Fi"."""
    out = rig.run([*WIFI, "wifistate", "lastfm-signin colman wrong-pass", "lastfmstate", "wifistate",
                   "lastfmwait idle 25000", "lastfmstate", "lastfm-signin colman right-pass", "lastfmwait idle 25000",
                   "lastfmstate", "wait 1000", "wifistate"])
    busy, wrong, right = states(out)
    assert busy["signing_in"] == 1 and busy["signed_in"] == 0, busy
    assert wrong["signed_in"] == 0 and wrong["signing_in"] == 0, wrong
    assert wrong["signin_msg"] == "Wrong username or password", wrong
    assert right["signed_in"] == 1 and right["user"] == "colman" and right["signin_msg"] == "", right
    text = rig.settings()
    assert f"lastfm.session={rig.srv.session('colman')}" in text and "lastfm.user=colman" in text, text
    assert "pass" not in text, text
    assert wifistates(out) == [0, 1, 0], out
    assert toasts(out) == [], out

    rig.srv.delay = 0
    tricky = 'p&a+s%s"q"パス'
    out = rig.run([*WIFI, f"lastfm-signin コルマン {tricky}", "lastfmwait idle 25000", "lastfmstate"])
    s = states(out)[-1]
    assert s["signed_in"] == 1 and s["user"] == "コルマン" and s["signin_msg"] == "", s
    assert rig.srv.bad_sigs == [], rig.srv.bad_sigs

    out = rig.run(["lastfm-signout", "lastfm-signin colman right-pass", "lastfmwait idle 25000", "lastfmstate"])
    s = states(out)[-1]
    assert s["signed_in"] == 0 and s["signin_msg"] == "No Wi-Fi", s
    assert toasts(out) == [NO_WIFI_TOAST], toasts(out)
    return "wrong: the message; right: signed in, Wi-Fi back off; quotes & + % and non-Latin; no network: the message"


def check_sent_on_connect(rig):
    """Wi-Fi off, 2 plays counted, Wi-Fi on: the server has both in order, each timestamp within 5 s of the time it
    counted less the time listened (the half of 32 s); nothing waits, last_sent set, no toast."""
    songs = rig.songs(SONGS[:2])
    rig.scan()
    settings = rig.signed_in()
    before = int(time.time())
    out = rig.run([*WIFI, *PLAY, "lastfmwait waiting=2 20000", "wifistate", "lastfmstate", "wifi on",
                   "lastfmwait waiting=0 20000", "lastfmstate"], settings=settings, queue=songs)
    off, on = states(out)
    assert off["waiting"] == 2 and off["sending"] == 0 and off["last_sent"] == 0, off
    assert wifistates(out) == [0], out
    assert on["waiting"] == 0 and on["problem"] == "" and on["last_sent"] >= before, on
    assert rig.srv.titles() == ["Song A", "Song B"], rig.srv.titles()
    counted = dict(rig.db("SELECT path, last FROM plays"))
    for p, rel in zip(rig.srv.accepted, songs):
        expect = counted[rel] - 16
        assert abs(p["timestamp"] - expect) <= 5, (p, expect)
        assert p["artist"] == "Artist" and p["album"] == "Album" and p["duration"] == 32, p
    assert rig.srv.accepted[0]["sk"] == rig.srv.session("colman")
    assert toasts(out) == [], toasts(out)
    return "2 plays at Wi-Fi's connect, in order, the times right, no toast"


def check_three_batches(rig):
    """120 plays waiting with Wi-Fi connected, and a counted play during the send: 121 in order, no batch over 50, none
    twice, nothing left."""
    songs = rig.songs(("New Song",))
    rig.scan()
    titles = [f"T{i:03}" for i in range(120)]
    rig.seed(titles)
    rig.srv.delay = 1.5
    out = rig.run([*WIFI, "lastfmwait sending 8000", *PLAY, "lastfmwait waiting=0 40000", "lastfmstate"],
                  settings=rig.signed_in(extra="wifi.on=1\n"), queue=songs)
    assert "lastfm: a play saved, a send runs" in out, out
    got = rig.srv.titles()
    assert got == titles + ["New Song"], got
    sizes = [len(b) for b in rig.srv.batches()]
    assert len(sizes) >= 3 and max(sizes) == 50 and sum(sizes) == 121, sizes
    s = states(out)[-1]
    assert s["waiting"] == 0 and s["sending"] == 0 and s["problem"] == "" and s["rejected"] == 0, s
    stamps = [p["timestamp"] for p in rig.srv.accepted]
    assert stamps == sorted(stamps), stamps
    assert toasts(out) == [], toasts(out)
    return f"121 plays in order, batches of {sizes}, none twice, a play arriving during them"


def failure_run(rig, settings, script=(), queue=None, env=None, starts=("lastfmwait sending 8000",)):
    """The seeded plays' automatic send, at Wi-Fi's connect, to its end; its log and the last state."""
    out = rig.run([*WIFI, *starts, "lastfmwait idle 20000", "lastfmstate", *script],
                  settings=settings, queue=queue, env=env)
    return out, states(out)[-1]


def check_failures(rig):
    """Each row of the spec's table on the server's script."""
    songs = rig.songs(("New Song",))
    rig.scan()
    srv = rig.srv
    wifi_on = "wifi.on=1\n"
    rig.seed([])

    # ignored 3: gone, counted, the rest go on
    srv.ignored["Song B"] = 3
    rig.seed(SONGS)
    out, s = failure_run(rig, rig.signed_in(extra=wifi_on))
    assert s["waiting"] == 0 and s["rejected"] == 1 and s["problem"] == "" and s["last_sent"] > 0, s
    assert srv.titles() == ["Song A", "Song C"], srv.titles()
    assert "lastfm: a play was not accepted: code 3" in out, out

    assert "lastfm.too_old=1" in rig.settings()

    # Code 1 can mean an expired play. Only count expired entries that were actually rejected.
    rig.clear()
    srv.ignored.update({"Song A": 1, "Song B": 1, "Song C": 4})
    rig.seed(["Song A", "Accepted"], start=int(time.time()) - 15 * 86400)
    rig.seed(["Song B", "Song C"])
    out, s = failure_run(rig, rig.signed_in(extra=wifi_on + "lastfm.auto=0\nlastfm.rejected=4\n"),
                         starts=("lastfm-send", "lastfmwait waiting=0 15000"))
    assert toasts(out) == ["Sent 1, 3 not accepted"], toasts(out)
    assert s["rejected"] == 7 and s["waiting"] == 0, s
    for key in ("too_old", "metadata", "future"):
        assert f"lastfm.{key}=1" in rig.settings(), key

    # ignored 5: kept, the send stops with its text; it goes at the next moment
    rig.clear()
    srv.ignored["Song B"] = 5
    rig.seed(SONGS)
    out, s = failure_run(rig, rig.signed_in(extra=wifi_on))
    assert s["waiting"] == 1 and s["rejected"] == 0 and s["problem"] == DAILY, s
    assert rig.rows() == ["Song B"] and srv.titles() == ["Song A", "Song C"], rig.rows()
    assert len(srv.requests) == 1, srv.requests
    srv.ignored.clear()
    out, s = failure_run(rig, None)
    assert s["waiting"] == 0 and s["problem"] == "" and srv.titles() == ["Song A", "Song C", "Song B"], s

    # error 9: stale, kept, plays go on being saved, no automatic send; a good sign-in clears it and sends
    rig.clear()
    settings = rig.signed_in(extra=wifi_on)
    srv.revoke("colman")
    rig.seed(SONGS)
    stale = [*PLAY, "lastfmwait waiting=4 15000", "wifi off", "wait 300", "wifi on", "wait 1500", "lastfmstate",
             "lastfm-send", "lastfmstate", "lastfm-signin colman right-pass", "lastfmwait waiting=0 20000",
             "lastfmstate"]
    out, s = failure_run(rig, settings, stale, queue=songs)
    first, moved, by_hand, after = states(out)
    assert first["stale"] == 1 and first["waiting"] == 3 and first["signed_in"] == 1 and first["problem"] == "", first
    assert moved["stale"] == 1 and moved["waiting"] == 4 and moved["sending"] == 0, moved
    assert by_hand["sending"] == 0, by_hand
    assert after["stale"] == 0 and after["waiting"] == 0 and after["problem"] == "", after
    assert len(srv.requests) == 2, srv.batches()  # the one that found it stale, the one after the sign-in
    assert srv.titles() == [*SONGS, "New Song"], srv.titles()
    assert srv.accepted[0]["sk"] == srv.session("colman"), srv.accepted[0]
    assert "lastfm.stale=0" in rig.settings(), rig.settings()

    # error 6, a batch of 3 with one bad play: one at a time, two accepted, one not; batches again after it
    rig.clear()
    srv.reject_batch_with["Song B"] = 6
    rig.seed(SONGS)
    out, s = failure_run(rig, rig.signed_in(extra=wifi_on))
    assert s["waiting"] == 0 and s["rejected"] == 1 and s["problem"] == "", s
    assert srv.titles() == ["Song A", "Song C"], srv.titles()
    assert srv.batches() == [list(SONGS), ["Song A"], ["Song B"], ["Song C"]], srv.batches()

    # one at a time ends where that batch ended, when none of them is at fault: batches again
    rig.clear()
    srv.error_next(6)
    rig.seed(SONGS[:2])
    out, s = failure_run(rig, rig.signed_in(extra=wifi_on))
    assert s["waiting"] == 0 and s["rejected"] == 0, s
    assert srv.batches() == [list(SONGS[:2]), ["Song A"], ["Song B"]], srv.batches()

    # the errors that keep everything and stop, with their text
    for code, text in ((11, UNREACHABLE), (16, UNREACHABLE), (29, UNREACHABLE), (13, REFUSED), (10, REFUSED)):
        rig.clear()
        srv.error_next(code)
        rig.seed(SONGS)
        out, s = failure_run(rig, rig.signed_in(extra=wifi_on))
        assert s["waiting"] == 3 and s["problem"] == text and s["sending"] == 0 and s["stale"] == 0, (code, s)
        assert len(srv.requests) == 1 and srv.titles() == [], (code, srv.batches())
        assert toasts(out) == [], (code, toasts(out))

    # an answer that is not XML, and a network that is not there
    rig.clear()
    srv.garbage_next()
    rig.seed(SONGS)
    out, s = failure_run(rig, rig.signed_in(extra=wifi_on))
    assert s["waiting"] == 3 and s["problem"] == UNREACHABLE, s
    out, s = failure_run(rig, None, env={"R1NET_LASTFM_URL": "http://127.0.0.1:9/"}, starts=("wait 1500",))
    assert s["waiting"] == 3 and s["problem"] == UNREACHABLE, s
    return "ignored 3 and 5, errors 9, 6, 11, 13, 16, 29, not XML, no network: as the table says"


def check_wifi_drop(rig):
    """The server stalls and Wi-Fi goes off: the send ends, all kept; Wi-Fi on: sent, once each. A quit mid-send (the
    server had taken them): all kept, sent once more, nothing left."""
    srv = rig.srv
    rig.seed(SONGS)
    srv.stall_next(1, hold=2)  # no answer, then the connection goes: what a lost network looks like to r1net
    out = rig.run([*WIFI, "lastfmwait sending 8000", "wait 300", "wifi off", "lastfmstate", "lastfmwait idle 30000",
                   "lastfmstate", "wifi on", "lastfmwait waiting=0 20000", "lastfmstate"],
                  settings=rig.signed_in(extra="wifi.on=1\n"))
    sending, ended, sent = states(out)
    assert sending["sending"] == 1 and sending["waiting"] == 3, sending
    assert ended["sending"] == 0 and ended["waiting"] == 3 and ended["problem"] == UNREACHABLE, ended
    assert sent["sending"] == 0 and sent["waiting"] == 0 and sent["problem"] == "", sent
    assert srv.titles() == list(SONGS), srv.titles()

    rig.clear()
    rig.seed(SONGS)
    srv.stall_next(1, hold=120, accept=True)
    out = rig.run([*WIFI, "lastfmwait sending 8000", "wait 800", "lastfmstate"])
    assert states(out)[-1]["sending"] == 1, out
    assert rig.rows() == list(SONGS), rig.rows()
    assert srv.titles() == list(SONGS), srv.titles()
    out = rig.run([*WIFI, "lastfmwait sending 8000", "lastfmwait idle 20000", "lastfmstate"])
    s = states(out)[-1]
    assert s["waiting"] == 0 and s["problem"] == "", s
    assert srv.titles() == list(SONGS) * 2, srv.titles()
    return "Wi-Fi off mid-send: the send ends, sent once on the next connect; a quit: kept, sent once more"


def check_signout_mid_send(rig):
    """A sign-out while the server stalls: nothing waits, not signed in, no session in the settings; a later sign-in as
    someone else sends nothing of the old plays."""
    srv = rig.srv
    rig.seed(SONGS)
    srv.stall_next(1)
    out = rig.run([*WIFI, "lastfmwait sending 8000", "wait 300", "lastfm-signout", "lastfmstate", "wait 500",
                   "lastfmstate"], settings=rig.signed_in(extra="wifi.on=1\nlastfm.rejected=4\nlastfm.last_sent=5\n"))
    for s in states(out):
        assert s["signed_in"] == 0 and s["waiting"] == 0 and s["sending"] == 0 and s["user"] == "", s
        assert s["rejected"] == 0 and s["last_sent"] == 0 and s["problem"] == "", s
    assert rig.rows() == [], rig.rows()
    text = rig.settings()
    assert not re.search(r"^lastfm\.session=.", text, re.M) and not re.search(r"^lastfm\.user=.", text, re.M), text
    assert "podcasts: r1net lastfm-send cancelled" in out, out
    out = rig.run([*WIFI, "wait 500", "lastfm-signin other other-pass", "lastfmwait idle 20000", "wait 500",
                   "lastfmstate"])
    s = states(out)[-1]
    assert s["signed_in"] == 1 and s["user"] == "other" and s["waiting"] == 0, s
    assert srv.accepted == [] and len(srv.requests) == 1, srv.batches()
    return "sign-out mid-send: the plays and the session gone; the next account sends none of them"


def check_nothing_secret(rig):
    """Across sign-ins (wrong and right) and sends (one that fails), the log and every r1net command line hold no
    password, session key or secret, and no username."""
    argv = rig.base / "argv.txt"
    wrapper = rig.base / "r1net-wrapper"
    wrapper.write_text(f'#!/bin/sh\nprintf \'%s\\n\' "$*" >> "{argv}"\nexec "{NET}" "$@"\n')
    wrapper.chmod(0o755)
    rig.seed(SONGS)
    rig.srv.error_next(11)
    out = rig.run([*WIFI, "wait 800", "lastfm-signin colman wrong-pass", "lastfmwait idle 15000",
                   "lastfm-signin colman right-pass", "lastfmwait sending 15000", "lastfmwait idle 15000",
                   "lastfm-send",
                   "lastfmwait waiting=0 15000", "lastfm-signout", "wait 300"],
                  settings="wifi.on=1\n", env={"R1_NET_BIN": str(wrapper)})
    assert rig.srv.titles() == list(SONGS), rig.srv.titles()
    assert toasts(out) == ["Sent 3 scrobbles"], toasts(out)
    lines = argv.read_text().split("\n")[:-1]
    assert lines == ["lastfm-signin", "lastfm-signin", "lastfm-send", "lastfm-send"], lines
    sk = rig.srv.session("colman")
    for secret in ("wrong-pass", "right-pass", sk, SECRET, "colman"):
        assert secret not in out, f"{secret} in the log\n{out}"
        assert secret not in argv.read_text(), f"{secret} on a command line"
    return "no password, session key, secret or username in the log or on a command line"


def with_rig(case):
    def run_case():
        with tempfile.TemporaryDirectory(prefix="r1lastfm-") as tmp, LastFmServer() as srv:
            result = case(Rig(Path(tmp), srv))
            assert srv.bad_sigs == [], f"wrong signatures: {srv.bad_sigs}"
            return result
    run_case.__name__ = case.__name__
    return run_case


def main():
    cases = [with_rig(c) for c in (check_signin, check_sent_on_connect, check_three_batches, check_failures,
                                   check_wifi_drop, check_signout_mid_send, check_nothing_secret)]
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
        print(f"check_lastfm: {failed} failed")
        sys.exit(1)
    print("ok: check_lastfm")


if __name__ == "__main__":
    main()
