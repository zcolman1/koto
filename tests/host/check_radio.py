#!/usr/bin/env python3
"""Host check: internet radio (radio.c, radiostream.c, the player's hooks) against radioserver.py with the real host
r1net (R1NET_RADIO_URL), driven by the verify script's `radio-*` commands, `radiostate` and `radiowait`.

Run from the repo root after `make host fixtures`. Each case has a rig of its own (a card, its user.db with the stations
saved in it, a state directory, a server) and runs side by side with the others. The PCM is the null one: a station
plays as fast as the server sends it, 8 times its rate. Wi-Fi is wifistack's fake with a saved network in range (none
in the no-connection case); the radio's linger is 500 ms and its waits a quarter of the device's (R1_RADIO_WAIT_SCALE):
5 s for a connection or the format line, then 0.5, 1.25 and 2.5 s between reconnects. The cases read behaviour only:
the log (toasts are logged "radio: toast: <text>", titles "radio: title: <text>"), `radiostate`, `wifistate`, `queue`,
user.db and what the server saw. `check_radio.py check_play ...` runs only those named.
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import socket
import sqlite3
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from paced_pcm import PacedFifo  # noqa: E402
from radioserver import RadioServer  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/r1player"
NET = REPO / "build/host/r1net"
FIX = REPO / "build/fixtures"
WIFI = ["wifi-fake net Home -50 psk saved"]
ON = "wifi.on=1\n"
TITLES = ("Artist A - Song One", "Artist B - Song Two", "Artist C - Song Three")
COULDNT = "Couldn't play this station"
LOST = "Lost the station"
NO_WIFI = "No Wi-Fi"
STATE = re.compile(r"^radio: play=(\w+) station=(\S*) title=(.*?) failures=(\d+) child=(\d) wifi_ours=(\d) "
                   r"results=(\d+) stations=(\d+) search=(\w+)$", re.M)


def states(out):
    """Each `radiostate` of a run, as a dict."""
    return [dict(play=m[0], station=m[1], title=m[2], failures=int(m[3]), child=int(m[4]), wifi_ours=int(m[5]),
                 results=int(m[6]), stations=int(m[7]), search=m[8]) for m in STATE.findall(out)]


def toasts(out):
    return re.findall(r"^radio: toast: (.*)$", out, re.M)


def titles(out):
    return re.findall(r"^radio: title: (.*)$", out, re.M)


def wifistates(out):
    return [int(m) for m in re.findall(r"^wifistate: on=(\d)", out, re.M)]


def waits(out):
    """Each `radiowait` answer: (what, ok)."""
    return re.findall(r"^radiowait: (\S+) (ok|timeout)$", out, re.M)


class Rig:
    def __init__(self, base, srv):
        self.base = base
        self.srv = srv
        self.card = base / "card"
        self.card.mkdir()
        self.state = base / "state"
        self.state.mkdir()
        self.env = {k: v for k, v in os.environ.items() if not k.startswith(("R1_", "R1NET_"))}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                        R1_WIFI_FAKE="1", R1_LIBRARY_ROOT=str(self.card), R1_LIBRARY_DB=str(base / "db/library.db"),
                        R1_STATE_DIR=str(self.state), R1_NET_BIN=str(NET), R1_POD_WIFI_LINGER_MS="300",
                        R1_RADIO_WIFI_LINGER_MS="500", R1_RADIO_WAIT_SCALE="0.25", R1NET_RADIO_URL=srv.url(""))
        (self.state / "settings.ini").write_text("setup.done=1\n")
        self.made = False

    def mp3(self, name, uuid=None, **settings):
        """An MP3 station at /s/<name> (uuid u-<name>) in the directory; its uuid."""
        uuid = uuid or f"u-{name}"
        self.srv.stream(f"/s/{name}", "radio.mp3", "audio/mpeg", kbps=128, titles=TITLES, **settings)
        self.srv.station(uuid, f"{name.title()} FM", f"/s/{name}", "MP3", 128, country="Netherlands")
        return uuid

    def save(self, *uuids):
        """The directory's stations of these uuids saved in user.db, in this order (a run of the app makes it)."""
        if not self.made:
            self.run(["wait 10"])
            self.made = True
        con = sqlite3.connect(self.base / "db/user.db")
        try:
            by = {s["stationuuid"]: s for s in self.srv.stations}
            for i, u in enumerate(uuids):
                s = by[u]
                con.execute("INSERT INTO stations(uuid, name, url, codec, bitrate, country, favicon, position, homepage) "
                            "VALUES(?,?,?,?,?,?,?,?,?)", (u, s["name"], s["url_resolved"], s["codec"], s["bitrate"],
                                                          s["country"], s["favicon"], i, s["homepage"]))
            con.commit()
        finally:
            con.close()

    def run(self, script, settings=None, env=None, timeout=120, on_mark=None):
        """The app on the script; its log. settings: settings.ini's text from here on. on_mark(text) runs, while the
        app does, at each `mark <text>` line."""
        if settings is not None:
            (self.state / "settings.ini").write_text("setup.done=1\n" + settings)
        path = self.state / "verify.txt"
        path.write_text("\n".join(["wait 300", *script, "quit"]) + "\n")
        p = subprocess.Popen([str(BIN)], env=dict(self.env, R1_VERIFY=str(path), **(env or {})), text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        lines = []

        def read():
            for line in p.stdout:
                lines.append(line)
                m = re.match(r"^mark: (.*)$", line)
                if m and on_mark:
                    on_mark(m[1])

        reader = threading.Thread(target=read, daemon=True)
        reader.start()
        try:
            p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
        reader.join(5)
        out = "".join(lines)
        assert p.returncode == 0, f"exit {p.returncode}\n{out}"
        assert "verify: cannot read" not in out, f"a verify command is unknown\n{out}"
        return out

    def db(self, sql, *args):
        con = sqlite3.connect(self.base / "db/user.db")
        try:
            return con.execute(sql, args).fetchall()
        finally:
            con.close()

    def children(self):
        """The radio-play processes of this rig's server that run now."""
        r = subprocess.run(["pgrep", "-f", f"radio-play {self.srv.url('/')}"], capture_output=True, text=True)
        return r.stdout.split()


def check_search(rig):
    """Two stations found (by name and by tag, merged), one saved: stations=1, both queries asked. Saved again, a
    second, reordered and one removed."""
    rig.srv.stream("/s/a", "radio.mp3", "audio/mpeg")
    rig.srv.station("u-jazz", "Jazz One", "/s/a", "MP3", 128, tags=["jazz"], clicks=5, favicon=rig.srv.url("/logo.png"))
    rig.srv.station("u-smooth", "Smooth", "/s/a", "AAC", 64, tags=["chill", "jazz"], clicks=9)
    rig.srv.station("u-rock", "Rock", "/s/a", "MP3", 128, tags=["rock"])
    out = rig.run([*WIFI, "radio-search jazz", "radiostate", "radiowait searched 15000", "radiostate",
                   "radio-save u-smooth", "radiostate", "radio-save u-jazz", "radio-order u-jazz,u-smooth",
                   "radio-unsave u-smooth", "radiostate"], settings=ON)
    asking, found, saved, after = states(out)
    assert asking["search"] == "searching", asking
    assert found["search"] == "done" and found["results"] == 2 and found["stations"] == 0, found
    assert saved["stations"] == 1, saved
    assert after["stations"] == 1, after
    assert ("name", "jazz") in rig.srv.queries and ("tag", "jazz") in rig.srv.queries, rig.srv.queries
    assert rig.db("SELECT uuid, position FROM stations") == [("u-jazz", 0)], rig.db("SELECT * FROM stations")
    assert toasts(out) == [], out
    return "found by name and tag, saved, reordered, removed; both queries asked"


def check_play(rig):
    """A saved MP3 station plays: a click counted, the server's first title then the next. Paused: no child. Played
    again: a child, playing."""
    u = rig.mp3("one")
    rig.save(u)
    out = rig.run([*WIFI, f"radio-play {u}", "radiostate", "radiowait playing 15000", "wait 1500", "radiostate",
                   "key play down", "key play up", "wait 300", "radiostate", "key play down", "key play up",
                   "radiostate", "radiowait playing 15000", "radiostate"], settings=ON)
    first, playing, paused, again, back = states(out)
    assert first["play"] == "connecting" and first["station"] == u and first["child"] in (0, 1), first
    assert playing["play"] == "playing" and playing["child"] == 1 and playing["failures"] == 0, playing
    assert playing["title"] in TITLES, playing
    seen = titles(out)
    assert seen[:2] == list(TITLES[:2]), seen
    assert paused["play"] == "idle" and paused["child"] == 0, paused
    assert again["play"] == "connecting" and again["child"] == 1, again
    assert back["play"] == "playing" and back["child"] == 1, back
    assert rig.srv.clicks.count(u) == 2, rig.srv.clicks
    assert toasts(out) == [], out
    return "playing, the titles in turn; paused: no child; again: playing"


def check_formats(rig):
    """AAC, HE-AAC, Ogg Vorbis (two chained songs, looped) and Opus play: playing after 3 s, titles seen."""
    kinds = [("aac", "radio.aac", "audio/aac", "AAC", 128), ("he", "radio_he.aac", "audio/aacp", "AAC+", 24),
             ("vorbis", "radio_chained.ogg", "application/ogg", "OGG", 0), ("opus", "radio.opus", "audio/ogg", "OPUS", 0)]
    for name, fixture, kind, codec, kbps in kinds:
        rig.srv.stream(f"/s/{name}", fixture, kind, kbps=kbps, titles=TITLES)
        rig.srv.station(f"u-{name}", name, f"/s/{name}", codec, kbps)
    rig.save(*[f"u-{k[0]}" for k in kinds])
    done = []
    for name, *_ in kinds:
        out = rig.run([*WIFI, f"radio-play u-{name}", "radiowait playing 15000", "wait 3000", "radiostate"],
                      settings=ON)
        s = states(out)[-1]
        assert s["play"] == "playing" and s["failures"] == 0 and s["station"] == f"u-{name}", (name, s, out)
        assert len(set(titles(out))) >= 2, (name, titles(out), out)
        assert toasts(out) == [] and "radio: drop" not in out, (name, out)
        done.append(name)
    return "playing: " + ", ".join(done)


def check_next_prev(rig):
    """Next and previous over three saved stations: on in order, wrapping at both ends (Previous never restarts the
    station); nothing stops at the end."""
    a, b, c = rig.mp3("a"), rig.mp3("b"), rig.mp3("c")
    rig.save(a, b, c)
    step = ["radiowait playing 15000", "radiostate"]
    out = rig.run([*WIFI, f"radio-play {b}", *step, "key next down", "key next up", *step, "key next down",
                   "key next up", *step, "key prev down", "key prev up", *step, "key prev down", "key prev up", *step,
                   "key prev down", "key prev up", *step, "queue"], settings=ON)
    got = [s["station"] for s in states(out)]
    assert got == [b, c, a, c, b, a], got
    assert all(s["play"] == "playing" for s in states(out)), states(out)
    assert re.search(r"^queue: n=3 current=0$", out, re.M), out
    assert toasts(out) == [], out
    return "b, c, a (wrapped), c (back over the start), b, a"


def check_drop(rig):
    """The stream drops: reconnecting, then playing again, failures 0 once there is sound."""
    u = rig.mp3("one", drop_after=400000)
    rig.save(u)
    out = rig.run([*WIFI, f"radio-play {u}", "radiowait playing 15000", "radiowait reconnecting 15000", "radiostate",
                   "radiowait playing 15000", "radiostate"], settings=ON)
    down, back = states(out)
    assert down["play"] == "reconnecting" and down["failures"] == 1, down
    assert back["play"] == "playing" and back["failures"] == 0 and back["child"] == 1, back
    assert rig.srv.connects["/s/one"] >= 2, rig.srv.connects
    assert rig.srv.clicks == [u], rig.srv.clicks  # the person's start counts; a reconnect does not
    assert toasts(out) == [], out
    return "reconnecting, then playing with the count reset"


def check_no_answer(rig):
    """No format line (headers, then nothing) and a page that is not audio: "Couldn't play this station"."""
    quiet = rig.mp3("quiet", stall_after=0)
    page = rig.mp3("page", html=True)
    rig.save(quiet, page)
    got = []
    for u in (quiet, page):
        out = rig.run([*WIFI, f"radio-play {u}", "radiowait connecting 5000", "radiowait idle 20000", "radiostate"],
                      settings=ON)
        s = states(out)[-1]
        assert toasts(out) == [COULDNT], (u, out)
        assert s["play"] == "idle" and s["child"] == 0, (u, s)
        got.append(u)
    return "no answer and a wrong format: Couldn't play this station"


def check_wifi_off_by_person(rig):
    """The person turns Wi-Fi off mid-play (the radio had turned it on): it is never turned on again; the reconnects
    fail and the station is lost."""
    u = rig.mp3("one")
    rig.save(u)
    out = rig.run([*WIFI, f"radio-play {u}", "radiowait playing 20000", "wifi off", "radiowait reconnecting 5000",
                   "wifistate", "radiowait idle 20000", "radiostate", "wifistate"], settings="wifi.on=0\n")
    s = states(out)[-1]
    assert toasts(out) == [LOST], out
    assert s["play"] == "idle" and s["child"] == 0 and s["wifi_ours"] == 0, s
    assert wifistates(out) == [0, 0], out
    assert out.count("radio: turning Wi-Fi on") == 1, out
    return "Wi-Fi left off; Lost the station"


def check_icy_and_pls(rig):
    """A station answering `ICY 200 OK`, and one whose address gives a .pls playlist, play."""
    icy = rig.mp3("icy", status="ICY")
    rig.srv.stream("/s/target", "radio.mp3", "audio/mpeg", kbps=128, titles=TITLES)
    pls = rig.mp3("pls", pls="/s/target")
    rig.save(icy, pls)
    out = rig.run([*WIFI, f"radio-play {icy}", "radiowait playing 15000", "radiostate", f"radio-play {pls}",
                   "radiowait connecting 5000", "radiowait playing 15000", "radiostate"], settings=ON)
    a, b = states(out)
    assert a["play"] == "playing" and a["station"] == icy, a
    assert b["play"] == "playing" and b["station"] == pls, b
    assert rig.srv.connects.get("/s/target", 0) >= 1, rig.srv.connects
    assert toasts(out) == [], out
    return "ICY 200 OK and a .pls play"


def with_rig(case):
    def run_case():
        with tempfile.TemporaryDirectory(prefix="r1radio-") as tmp, RadioServer() as srv:
            return case(Rig(Path(tmp), srv))
    run_case.__name__ = case.__name__
    return run_case


def main():
    cases = [with_rig(c) for c in (check_search, check_play, check_formats, check_next_prev,
                                   check_drop, check_no_answer, check_wifi_off_by_person, check_icy_and_pls)]
    if sys.argv[1:]:
        cases = [c for c in cases if c.__name__ in sys.argv[1:]]
    failed = 0
    with ThreadPoolExecutor(max_workers=7) as pool:
        futures = [(case.__name__, pool.submit(case)) for case in cases]
        for name, f in futures:
            try:
                print(f"ok: {name}: {f.result()}")
            except Exception as e:
                failed += 1
                print(f"FAIL: {name}: {type(e).__name__}: {e}")
    if failed:
        print(f"check_radio: {failed} failed")
        sys.exit(1)
    print("ok: check_radio")


if __name__ == "__main__":
    main()
