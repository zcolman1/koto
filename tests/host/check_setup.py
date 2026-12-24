#!/usr/bin/env python3
"""First-run Setup: every step in order and back, Wi-Fi joined from it, and the clock it leaves behind."""
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timedelta, timezone
import os
from pathlib import Path
import re
import subprocess
import tempfile
from zoneinfo import ZoneInfo

ROOT = Path(__file__).resolve().parents[2]
BIN = ROOT / "build/host/koto"
SYDNEY = "clock.zone=Australia/Sydney\nclock.offset_min=660\n"
NETS = ["wifi-fake net HomeNet -50 open", "wifi-fake net Office -60 psk", "wifi-fake password Office hunter2024"]


def run(commands, settings=""):
    """(the output, settings.ini after it)"""
    with tempfile.TemporaryDirectory(prefix="koto-setup-") as tmp:
        base = Path(tmp)
        (base / "card").mkdir()
        (base / "settings.ini").write_text(settings)
        script = base / "verify.txt"
        script.write_text("\n".join([*NETS, "wait 250", *commands, "quit"]) + "\n")
        env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1", R1_WIFI_FAKE="1",
                   R1_STATE_DIR=tmp, R1_LIBRARY_ROOT=str(base / "card"), R1_LIBRARY_DB=str(base / "db/library.db"),
                   R1_VERIFY=str(script))
        r = subprocess.run([str(BIN)], env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=40)
        assert r.returncode == 0 and "tapon: none" not in r.stdout, r.stdout
        return r.stdout, (base / "settings.ini").read_text()


def pages(out):
    """The labels of each dump."""
    return [re.findall(r"^dump: \d+ (.+)$", d, re.M) for d in out.split("dump: end")[:-1]]


def shown_clock(out):
    return [datetime.strptime(m, "%Y-%m-%d %H:%M") for m in re.findall(r"^dtread: (\S+ \S+) zone=", out, re.M)]


def near(a, b):
    return abs(a - b) <= timedelta(minutes=2)


def steps():
    go = ["wait 350", "dump"]
    out, ini = run([*go[1:], "tapon Get started", *go, "tapon Continue", *go, "tapon Not now", *go, "tapon Continue", *go,
                    "tapon Continue", *go, "tapon Back", *go, "tapon Continue", "wait 350", "tapon Finish", "wait 300"])
    titles = ["Welcome", "Appearance", "Wi-Fi", "Date & time", "Your library", "Now Playing", "Your library"]
    seen = pages(out)
    assert len(seen) == len(titles), out
    for title, labels in zip(titles, seen):
        assert title in labels, (title, labels)
        assert not (set(titles) - {title}) & set(labels), (title, labels)  # one page at a time
    assert "setup.done=1" in ini and "wifi.on=1" not in ini, ini


def quick_taps():
    """Taps faster than the pages slide each count once, and end on a whole page."""
    out, _ = run(["pageslide 1", "taps 5 240 743 90", "wait 500", "dump", "tapon Back", "wait 20", "tapon Back", "wait 500", "dump",
                  *["tapon Back", "wait 300"] * 3, "dump", "tapon Get started", "wait 300", "dump"])
    seen = pages(out)
    assert "Now Playing" in seen[0] and "Your library" not in seen[0], out
    assert "Date & time" in seen[1] and "Your library" not in seen[1], out
    assert "Welcome" in seen[2] and "Appearance" in seen[3], out  # back to the first page, and on again


def wifi():
    """An open network: back in Setup by itself, connected; the clock follows the network, the zone moves only what is
    shown, and there is nothing to set by hand."""
    out, ini = run(["tapon Get started", "tapon Continue", "wait 350", "tapon Choose network", "wait 1200",
                    "tapon HomeNet", "wait 2400", "dump", "tapon Continue", "wait 400", "dump", "dtread",
                    "tapon Time zone", "wait 400", "tapon UTC", "wait 500", "dtread"], SYDNEY)
    joined, clock = pages(out)
    assert "HomeNet" in joined and "Connected" in joined and "Continue" in joined and "Not now" not in joined, joined
    assert "Set manually" not in clock and "Time zone" in clock, clock
    before, after = shown_clock(out)
    now = datetime.now(timezone.utc)
    assert near(before, now.astimezone(ZoneInfo("Australia/Sydney")).replace(tzinfo=None)), out
    assert near(after, now.replace(tzinfo=None)), out
    assert "wifi.on=1" in ini and "clock.zone=UTC" in ini, ini


def zone_summary():
    """Settings updates the manual time summary as soon as a synced clock changes zone."""
    out, _ = run(["go wifi", "wait 1200", "tapon HomeNet", "wait 2300", "go datetime", "wait 550",
                  "tapon Time zone", "wait 500", "tapon UTC", "wait 550", "dump", "dtread"],
                 SYDNEY + "setup.done=1\nwifi.on=1\nclock.24h=1\n")
    now, = shown_clock(out)
    assert near(now, datetime.now(timezone.utc).replace(tzinfo=None)), out
    # The summary was drawn just before dtread, possibly in the preceding minute.
    times = tuple(t.strftime(", %H:%M") for t in (now, now - timedelta(minutes=1)))
    assert any(label.endswith(times) for label in pages(out)[0]), out


def late_sync():
    """A Wi-Fi sync while the wheels are open supersedes the pending manual edit."""
    out, _ = run(["wifi-fake slow-clock 4000", "tapon Get started", "tapon Continue", "wait 350",
                  "tapon Choose network", "wait 1200", "tapon HomeNet", "wait 1300", "tapon Continue",
                  "wait 400", "tapon Set manually", "wait 500", "drag 420 300 420 200 300", "wait 700",
                  "dtread", "wait 2500", "tapon Setup", "wait 700", "dump", "dtread"], "clock.zone=UTC\n")
    edited, saved = shown_clock(out)
    assert edited.year > saved.year and near(saved, datetime.now(timezone.utc).replace(tzinfo=None)), out
    assert "The time is set over Wi-Fi." in pages(out)[0] and "Set manually" not in pages(out)[0], out


def by_hand():
    """No network: Set manually is there, its wheels start at the time now, and a moved one sets the clock."""
    out, _ = run(["tapon Get started", "tapon Continue", "tapon Not now", "wait 400", "dump", "dtread",
                  "tapon Set manually", "wait 500", "drag 420 300 420 200 300", "wait 700", "tapon Setup", "wait 500",
                  "dump", "dtread", "tapon Continue", "wait 350", "dump"], SYDNEY)
    clock, later, library = pages(out)
    assert "Set manually" in clock, clock
    was, now = shown_clock(out)
    assert now.year > was.year and str(now.year) in " ".join(later), out
    assert "Your library" in library, library


if __name__ == "__main__":
    cases = [steps, quick_taps, wifi, zone_summary, late_sync, by_hand]
    with ThreadPoolExecutor(len(cases)) as pool:
        for case, done in [(c, pool.submit(c)) for c in cases]:
            done.result()
            print(f"ok: {case.__name__}")
