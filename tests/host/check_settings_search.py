#!/usr/bin/env python3
"""The search of Settings (needs `make host fixtures`): the magnifying glass opens it, letters find settings, a tap opens
the setting's page with its row in view and lit and changes nothing, and Back finds the results as they were. The settings opened are
listed while the field is empty. Also that
every row of every page of Settings is found, or is left out below on purpose: a new setting cannot be missed."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/koto"
CONTENT = (120, 708)  # a page's rows: under the header, over the mini player

# The pages with none of their rows in the search, and why.
LEFT_OUT_PAGES = {
    "SCR_SETUP": "the first start's, each in Settings too",
    "SCR_DATETIME_SET": "the clock's wheels: Set manually",
    "SCR_BT_PAIR": "the devices in range",
    "SCR_BT_DEVICE": "one device's",
    "SCR_BT_SENDERS": "the paired phones and computers",
    "SCR_WIFI": "its switch, which the Wi-Fi row leads to, and the networks",
    "SCR_DAC_USB": "not in Settings, and opening it starts the DAC",
    "SCR_DAC_BT": "not in Settings, and opening it starts the DAC",
    "SCR_AMBIENT": "not in Settings",
    "SCR_EQ_EDIT": "one preset's",
    "SCR_BUTTONS": "what each key does: Button actions",
    "SCR_LISTENING_STATS": "nothing to set",
}
# The rows left out on the other pages.
TILES = ("Dark mode, Bluetooth, Wi-Fi, Sleep, Equalizer, Night mode, Shuffle, Repeat, Lock, Lock screen, Side keys, "
         "Screen timeout, Sleep when idle, ReplayGain, High gain, USB DAC, Bluetooth DAC, LocalSend, Rescan, Ambient, "
         "Charge limit, Up next, Battery, Listening time, Recently played, Recently added, Most played, "
         "Continue listening, Sleep timer, Output, Favourites, New episodes, Storage")
LOOKS = "Side buttons, Gradient, Blurred cover, Cover colour, Plain, Duotone, Mesh"
LEFT_OUT = {
    "SCR_CPTILES": TILES,  # the tiles and widgets: words of the Control Panel row
    "SCR_PAGESET": f"Compact, Centred, Poster, {LOOKS}, Whole page, Header",  # choices: words of Album pages and Playlists
    "SCR_ACCENT_ON": "Blue (default)",  # a choice
    "SCR_LASTFM": "Last.fm needs the card, Scrobbles to send, Last sent, Not accepted",  # they only tell
    "SCR_BLUETOOTH": "Turning on\u2026",  # the same
}

KEYS = {c: (24 + 48 * i, 513) for i, c in enumerate("qwertyuiop")}
KEYS.update({c: (48 + 48 * i, 591) for i, c in enumerate("asdfghjkl")})
KEYS.update({c: (96 + 48 * i, 670) for i, c in enumerate("zxcvbnm")})
KEYS[" "] = (216, 748)


class Rig:
    def __init__(self, base):
        self.base = Path(base)

    def run(self, *lines, prefs=()):
        """One koto on a state directory of its own: its output and its settings.ini afterwards."""
        d = Path(tempfile.mkdtemp(prefix="run-", dir=self.base))
        (d / "settings.ini").write_text("\n".join(["setup.done=1", *prefs]) + "\n")
        (d / "verify.txt").write_text("\n".join(["wait 300", *lines, "quit"]) + "\n")
        (d / "lib").mkdir()
        shutil.copy(REPO / "build/fixtures/album_1.flac", d / "lib/a.flac")
        env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_AUTOSCAN="1", R1_NO_REEXEC="1",
                   R1_BT_FAKE="1", R1_STATE_DIR=str(d), R1_LIBRARY_ROOT=str(d / "lib"), R1_LIBRARY_DB=str(d / "library.db"),
                   R1_VERIFY=str(d / "verify.txt"))
        r = subprocess.run([str(BIN)], env=env, text=True, capture_output=True, timeout=120)
        out = r.stdout + r.stderr
        assert r.returncode == 0, out[-3000:]
        assert "setfind: error" not in out, out
        return out, (d / "settings.ini").read_text()


def typed(text):
    return [line for c in text for line in (f"tap {KEYS[c][0]} {KEYS[c][1]}", "wait 80")]


SLIDE = ["pageslide 1"]  # as on the R1: a page that slid in is shown again at the slide's end
OPEN = ["go settings", "wait 500", "tap 452 86", "wait 600"]


def dumps(out):
    """Each dumpg's labels: [(x, y, text)]."""
    found, now = [], []
    for line in out.splitlines():
        if line == "dumpg: end":
            found.append(now)
            now = []
        m = re.match(r"dumpg: (-?\d+) (-?\d+) -?\d+ -?\d+ (.*)$", line)
        if m:
            now.append((int(m[1]), int(m[2]), m[3]))
    return found


def results(labels):
    """A dump of the search page: [(name, where)] as the rows show them."""
    rows = sorted((y, t) for x, y, t in labels if x == 24 and 115 < y < 700)
    texts = [re.sub(r"#[0-9a-fA-F]{6} ([^#]*)#", r"\1", t) for _, t in rows]
    return list(zip(texts[::2], texts[1::2]))


def check_finds(rig):
    """What a few queries find, best first, and where each is."""
    want = {
        "sl": [("Slide between pages", "Controls \u00b7 Lists and gestures"), ("Slider style", "Controls \u00b7 Control Panel"),
               ("Volume pop-up", "Sound")],  # no sleep on a computer: its rows are dim, so not found
        "led": [("Indicator lights", "Power")],
        "warm": [("Warmth", "Display \u00b7 Night mode")],
        "gain hi": [("High gain", "Sound")],
        "zoom": [("Zoom from cover", "Display \u00b7 Album pages")],
        "transition": [("Transition", "Now Playing \u00b7 Mini player")],
        "wifi": [("Wi-Fi", "Settings")],
    }
    lines = []
    for q in want:
        lines += [*OPEN, *typed(q), "wait 300", "dumpg"]
    got = dumps(rig.run(*lines)[0])
    for (q, first), labels in zip(want.items(), got, strict=True):
        assert results(labels)[:len(first)] == first, (q, results(labels))
    out = rig.run(*OPEN, "dumpg", *typed("zzz"), "wait 300", "dumpg", "tap 440 86", "wait 300", "dumpg")[0]
    empty, none, cleared = ([t for _, _, t in d] for d in dumps(out))
    assert "No results" not in empty and not results(dumps(out)[0]), empty
    assert "No results" in none, none
    assert "zzz" not in cleared and "No results" not in cleared and not results(dumps(out)[2]), cleared


def check_opens(rig):
    """A result's page, its row in view and lit; nothing set; Back, the results again; Back, Settings."""
    cases = [("crossf", "Crossfade", "Sound"), ("about", "About", "System"), ("indic", "Indicator lights", "Power"),
             ("high ga", "High gain", "Sound"), ("require", "Require output", "Sound"),
             ("volume po", "Volume pop", "Sound"), ("warmth", "Warmth", "Night mode"), ("header b", "Header buttons", "Accent"),
             ("zoom", "Zoom from cover", "Album pages"), ("show ti", "Show time", "Date & time"), ("auto pre", "Auto preamp", "Equalizer"),
             ("slider s", "Slider style", "Control Panel"), ("mini pl", "Mini player", "Lists and gestures"),
             ("storage", "Storage", "System"), ("appear", "Appearance", "Display")]

    def one(case):
        query, name, title = case
        out, ini = rig.run(*SLIDE, *OPEN, *typed(query), "wait 300", "dumpg", "tap 200 160", "wait 900", "setlit", "depth", "dumpg",
                           "wait 1800", "setlit", "back", "wait 600", "dumpg", "depth", "back", "wait 600", "dumpg")
        before, page, after, settings = dumps(out)
        assert results(before)[0][0].startswith(name), (case, results(before))
        lit = re.findall(r"^setlit: (.*)$", out, re.M)
        y, h, what = lit[0].split(" ", 2)
        assert what.startswith(name), (case, lit)
        assert CONTENT[0] <= int(y) and int(y) + int(h) <= CONTENT[1], (case, lit)
        assert lit[1] == "none", (case, lit)
        assert any(t == title for _, _, t in page), (case, page)
        assert results(after) == results(before), (case, results(after))
        assert any(t == query for _, _, t in after), (case, after)
        assert any(t == "Settings" for _, _, t in settings) and not any(t == query for _, _, t in settings), (case, settings)
        assert re.findall(r"^depth: (\d+)$", out, re.M) == ["4", "3"], out
        return ini

    with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 4)) as pool:
        inis = list(pool.map(one, cases))
    plain = rig.run("go settings", "wait 500")[1]
    for case, ini in zip(cases, inis):
        ini = re.sub(r"^search\.settings=.*\n", "", ini, flags=re.M)  # the recent ones
        assert ini == plain, (case, "a setting changed", ini, plain)


def check_leads(rig):
    """A row that only leads to a page: its page itself."""
    out = rig.run(*OPEN, *typed("equal"), "wait 300", "tap 200 160", "wait 750", "setlit", "dumpg", "depth")[0]
    assert "setlit: none" in out and "depth: 4" in out, out
    assert any(t == "Equalizer" for _, _, t in dumps(out)[0]), out


def check_scroll(rig):
    """Back from a result far down a long list: the same results at the same place, the keyboard still down."""
    out = rig.run(*SLIDE, *OPEN, *typed("s"), "tap 400 748", "wait 400", "drag 240 600 240 250 300", "wait 900", "dumpg",
                  "tap 200 400", "wait 900", "depth", "back", "wait 700", "dumpg")[0]
    before, after = dumps(out)
    assert "depth: 4" in out, out
    assert len(results(before)) > 5 and results(before) == results(after), (before, after)
    assert [y for _, y, _ in before] == [y for _, y, _ in after], (before, after)


def check_recent(rig):
    """The settings opened, newest first and kept; not one that is not there now; each a tap away; Clear."""
    def opened(q):
        return [*OPEN, *typed(q), "wait 300", "tap 200 160", "wait 900"]

    def names(labels):
        rows = sorted((y, t) for x, y, t in labels if x == 68 and 115 < y < 470)
        return [t for _, t in rows][::2]

    ini = rig.run(*SLIDE, *opened("max"), *opened("volume sl"), *opened("about"), *opened("max"), prefs=["cpanel.full=1"])[1]
    kept = re.search(r"^search\.settings=.*$", ini, re.M)[0]
    assert len(kept.split("=")[1].split("\t")) == 3, kept
    out, ini = rig.run(*SLIDE, *OPEN, "dumpg", "tap 200 290", "wait 900", "setlit", "back", "wait 700", "dumpg", *typed("zoom"), "wait 200", "dumpg",
                       "tap 440 86", "wait 200", "dumpg", "tap 440 143", "wait 300", "dumpg", prefs=[kept])
    first, back, typing, emptied, cleared = dumps(out)
    assert names(first) == ["Max volume", "About"], first  # the slider is the full screen panel's
    assert any(t == "Sound" for _, _, t in first), first
    assert re.search(r"^setlit: \d+ \d+ About$", out, re.M), out
    assert names(back) == ["About", "Max volume"] == names(emptied), (back, emptied)
    assert results(typing)[0][0] == "Zoom from cover" and not names(typing), typing
    assert not names(cleared) and not any(t.lower() == "recent" for _, _, t in cleared), cleared
    assert not re.search(r"^search\.settings=.+$", ini, re.M), ini


def screens():
    m = re.search(r"typedef enum \{ (SCR_HOME.*?) \} screen_id_t", (REPO / "src/ui/nav.h").read_text())
    return [n.strip() for n in m[1].split(",")]


def check_changes(rig):
    """What changes while the search shows, from the Control Panel, is followed: Bluetooth's pairing comes and goes."""
    flip = ["panel open", "wait 900", "tap 186 176", "wait 1500", "panel close", "wait 700", "dumpg"]
    out = rig.run(*OPEN, *typed("pair"), "wait 300", "dumpg", *flip, *flip)[0]
    got = [[n for n, _ in results(d)] for d in dumps(out)]
    assert ["Pair new device" in g for g in got] == [False, True, False], got


def check_all_rows(rig):
    """Every row of Settings is found or is in LEFT_OUT. The pages made again at each show have been shown."""
    made = [x for p in ("cptiles", "npset", "datetime", "eq") for x in (f"go {p}", "wait 400")]
    names, pages, missing, left = screens(), set(), [], set()
    for prefs in ((), ("cpanel.full=1",)):
        out = rig.run(*made, "setrows", prefs=prefs)[0]
        for n, is_, text in re.findall(r"^setrow: (\d+) (\w+) (.*)$", out, re.M):
            page = names[int(n)]
            if is_ != "missing" or not text or page in LEFT_OUT_PAGES:  # "": a device's or a preset's, named as it is shown
                pages.add(page)
            elif text in LEFT_OUT.get(page, "").split(", "):
                left.add((page, text))
            else:
                missing.append((page, text))
        found = {names[int(n)] for n, _, _ in re.findall(r"^setrow: (\d+) (found|page) (.*)$", out, re.M)}
        every = {names[int(n)] for n in re.findall(r"^setpage: (\d+) \d+$", out, re.M)}
        unknown = every - found - set(LEFT_OUT_PAGES) - {"SCR_FILEPICK", "SCR_FILEPICK2"}
        assert not unknown, f"no row of these pages is in the settings search (setfind.h), nor are they in LEFT_OUT_PAGES: {unknown}"
        assert not found & set(LEFT_OUT_PAGES), f"in LEFT_OUT_PAGES, but found: {found & set(LEFT_OUT_PAGES)}"
    assert not missing, f"not in the settings search (setfind.h), nor in LEFT_OUT: {missing}"
    stale = {(p, t) for p, ts in LEFT_OUT.items() for t in ts.split(", ")} - left
    assert not stale, f"in LEFT_OUT, but there is no such row: {stale}"


def check_there(rig):
    """What the search leaves out as it is not there now is what its page hides or dims, in several states."""
    pages = ("settings display colour controls power library-settings system bluetooth lastfm lists accenton sound lockset "
             "npset cptiles night pageset eq datetime").split()
    states = [(), ("ui.np_open=swipe", "cpanel.full=1", "lock.screen=1", "night.schedule=1",
                    "lastfm.session=x", "lastfm.user=ann", "lastfm.stale=1"), ("lock.screen=0", "lock.on=0"),
              ("bt.on=1", "power.standby=0")]
    lines = [x for p in pages for x in (f"go {p}", "wait 250", "setthere")]
    loaded = ["queueadd end {}/build/fixtures/album_1.flac".format(REPO), "wait 300"]
    seen = {}
    with ThreadPoolExecutor(max_workers=4) as pool:
        outs = list(pool.map(lambda p: rig.run(*(loaded if p else ()), *lines, prefs=p)[0], states))
    for prefs, out in zip(states, outs):
        rows = re.findall(r"^setthere: (\d+) (\d) (\d) (.*)$", out, re.M)
        assert len({r[0] for r in rows}) == len(pages), (prefs, {r[0] for r in rows})
        wrong = [r for r in rows if r[1] != r[2]]
        assert not wrong, (prefs, wrong)
        for n, there, _, name in rows:
            seen.setdefault((n, name), set()).add(there)
    names = screens()
    both = {(names[int(n)], name) for (n, name), v in seen.items() if len(v) == 2}
    for want in (("SCR_LOCKSET", "Customise"), ("SCR_NPSET", "Style"), ("SCR_LISTS", "Mini player"), ("SCR_CPTILES", "Volume slider"),
                 ("SCR_NIGHT", "From"), ("SCR_BLUETOOTH", "Pair new device"),
                 ("SCR_LASTFM", "Sign in"), ("SCR_LASTFM", "Sign in again")):
        assert want in both, (want, "was never both there and not", both)


CHECKS = [check_finds, check_opens, check_leads, check_scroll, check_recent, check_changes, check_all_rows, check_there]

if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="r1-setsearch-") as tmp:
        rig = Rig(tmp)
        with ThreadPoolExecutor(max_workers=3) as pool:
            jobs = [(c, pool.submit(c, rig)) for c in CHECKS]
            failed = False
            for c, job in jobs:
                try:
                    job.result()
                    print(f"{c.__name__}: ok")
                except AssertionError as e:
                    failed = True
                    print(f"{c.__name__}: FAIL {str(e)[:3000]}")
    raise SystemExit(failed)
