#!/usr/bin/env python3
"""Host check: the Sound settings applied: max volume, high gain, the digital filter, the DSP
sent on a change, the debounced pref write flushed at quit, and the cap lowered during a sleep fade."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tests/host"))
from paced_pcm import PacedFifo  # noqa: E402

BIN = REPO / "build/host/r1player"
FIX = REPO / "build/fixtures"
RATE_44K = 44100 * 4


def run(command, env, timeout=40):
    r = subprocess.run(command, env=env, text=True, capture_output=True, timeout=timeout)
    out = r.stdout + r.stderr
    if r.returncode:
        raise AssertionError(out)
    assert "verify: cannot read" not in out, f"unknown verify command\n{out}"
    return out


def values(out, name):
    return re.findall(rf"^{name}: (\S+)$", out, re.M)


class Rig:
    """No card, no queue: a state directory with settings.ini and a state file at a level."""

    def __init__(self, base):
        self.base = base
        self.n = 0

    def play(self, script, settings="", volume=30):
        self.n += 1
        d = self.base / f"run{self.n}"
        d.mkdir()
        (d / "settings.ini").write_text("setup.done=1\n" + settings)
        (d / "state").write_text("r1player-state 1\nfolder=\nindex=0\nposition_ms=0\nshuffle=0\nseed=1\n"
                                 f"shuffle_first=0\nrepeat=0\nvolume={volume}\ncount=0\nend\n")
        (d / "verify.txt").write_text("\n".join(["wait 400", *script, "quit"]) + "\n")
        env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                   R1_STATE_DIR=str(d), R1_LIBRARY_ROOT=str(d / "none"), R1_LIBRARY_DB=str(d / "db/library.db"),
                   R1_VERIFY=str(d / "verify.txt"))
        return run([str(BIN)], env), d


def check_apply(rig):
    out, d = rig.play(["volume", "sound-set max 20", "volume", "key volup down", "key volup up", "wait 100",
                       "volume", "volume-raw", "sound-set high 1", "volume-raw", "dacfilter", "sound-set filter 3",
                       "dacfilter", "sound-set rg track", "sound"])
    vols = values(out, "volume")
    assert vols == ["30", "20", "20"], f"max: the levels {vols}\n{out}"
    print("ok: max 20 lowers the level 30 to 20, and volume up at the cap stays 20")
    raws = [int(r) for r in values(out, "volume-raw")]
    assert raws == [116, 104], f"high gain: the raw {raws}\n{out}"
    print("ok: high gain writes the same level 12 raw (6 dB) louder")
    assert values(out, "dacfilter") == ["0", "3"], f"filter: {values(out, 'dacfilter')}\n{out}"
    print("ok: the filter is written at start-up and on a change")
    assert re.search(r"^dsp: rg=track ", out, re.M), f"rg: no DSP sent\n{out}"
    assert "sound: rg=track preamp=0 balance=0 filter=3 high=1 max=20" in out.splitlines(), out
    saved = (d / "settings.ini").read_text().splitlines()
    for line in ("volume.max=20", "audio.high_gain=1", "audio.dac_filter=3", "audio.replaygain=track"):
        assert line in saved, f"not saved: {line}\n{saved}"
    assert re.search(r"^volume=20$", (d / "state").read_text(), re.M), (d / "state").read_text()
    print("ok: a ReplayGain change is sent to the engine; the prefs and the capped level are saved")


def check_startup(rig):
    out, d = rig.play(["volume", "dacfilter", "volume-raw", "wait 2500"],
                      settings="volume.max=25\naudio.dac_filter=2\naudio.high_gain=1\n", volume=40)
    assert values(out, "volume") == ["25"], f"start-up: {values(out, 'volume')}\n{out}"
    assert values(out, "dacfilter") == ["2"], f"start-up: {values(out, 'dacfilter')}\n{out}"
    assert values(out, "volume-raw") == ["94"], f"start-up: high gain at 25 {values(out, 'volume-raw')}\n{out}"
    assert re.search(r"^volume=25$", (d / "state").read_text(), re.M), (d / "state").read_text()
    print("ok: start-up: a saved level above the cap is the cap (saved), the filter and high gain are applied")


def check_flush(rig):
    out, d = rig.play(["sound-set preamp 5", "sound-set preamp 6", "sound-set balance -3"])
    saved = (d / "settings.ini").read_text().splitlines()
    assert "audio.preamp_tdb=6" in saved and "audio.balance_db=-3" in saved, f"flush: {saved}\n{out}"
    print("ok: the pending pref write is on disk after a quit within the debounce")


def check_cap_in_fade(base):
    """The cap lowered under the level during a sleep fade: never made louder; restore puts back the cap."""
    root = base / "music"
    book_rel = "Audiobooks/Long/long.m4b"
    book_path = root / book_rel
    book_path.parent.mkdir(parents=True)
    subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-y", "-f", "lavfi", "-i", "sine=frequency=330:duration=60",
                    "-ac", "2", "-ar", "44100", "-c:a", "aac", "-b:a", "48k", "-metadata", "album=Long Book",
                    "-metadata", "genre=Audiobook", "-f", "ipod", str(book_path)],
                   check=True, capture_output=True)
    d = base / "fade"
    d.mkdir()
    (d / "settings.ini").write_text("setup.done=1\n")
    (d / "state").write_text("r1player-state 1\nfolder=\nindex=0\nposition_ms=0\nshuffle=0\nseed=1\n"
                             "shuffle_first=0\nrepeat=0\nvolume=15\ncount=0\nend\n")
    env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
    env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
               R1_STATE_DIR=str(d), R1_LIBRARY_ROOT=str(root), R1_LIBRARY_DB=str(base / "db/library.db"))
    run([str(BIN), "--scan"], env)
    (d / "verify.txt").write_text("\n".join([
        "wait 400", f"book {book_rel}", "wait 300", "sleep 15", "wait 2000", "volume-raw",
        "sound-set max 10", "volume-raw", "await playing 0 20000", "playing", "volume", "quit"
    ]) + "\n")
    fifo = PacedFifo(d / "pcm.fifo", RATE_44K)
    try:
        out = run([str(BIN)], dict(env, R1_VERIFY=str(d / "verify.txt"), R1_PCM=fifo.pcm,
                                   R1_SLEEP_MINUTE_MS="400"))
    finally:
        fifo.close()
    playing = [int(p) for p in re.findall(r"^playing: (\d)$", out, re.M)]
    assert playing == [0] and "sleep: fired" in out, f"cap in fade: the timer did not fire\n{out}"
    raws = [int(r) for r in values(out, "volume-raw")]
    assert len(raws) == 2 and raws[0] > 126 and raws[1] >= raws[0], f"cap in fade: made louder {raws}\n{out}"
    vols = [int(v) for v in re.findall(r"^sleep: volume (\d+)$", out.split("volume-raw:", 2)[2], re.M)]
    assert vols[-1:] == [10], f"cap in fade: the restore {vols}\n{out}"
    assert values(out, "volume") == ["10"], f"cap in fade: {values(out, 'volume')}\n{out}"
    assert re.search(r"^volume=10$", (d / "state").read_text(), re.M), (d / "state").read_text()
    print("ok: the cap lowered in a sleep fade: the fade carries on from the cap and the restore is the cap")


def main():
    with tempfile.TemporaryDirectory(prefix="r1soundapply-") as tmp:
        rig = Rig(Path(tmp))
        check_apply(rig)
        check_startup(rig)
        check_flush(rig)
        check_cap_in_fade(Path(tmp))


if __name__ == "__main__":
    main()
