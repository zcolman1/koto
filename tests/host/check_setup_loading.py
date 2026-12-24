#!/usr/bin/env python3
"""After setup: USB asks once at Home, as long as a host is still attached; and the covers can be left to the background."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
BIN = ROOT / "build/host/koto"
TRACK = ROOT / "build/fixtures/lib/The Beatles/Abbey Road/01.flac"


def check(initial, change, expect_prompt, leave=False):
    with tempfile.TemporaryDirectory(prefix="koto-setup-") as tmp:
        base = Path(tmp)
        card = base / "card"
        card.mkdir()
        (card / "track.flac").write_bytes(TRACK.read_bytes())
        dev = base / "mmcblk0p1"
        dev.touch()
        (base / "mounts").write_text(f"{dev} {card.resolve()} exfat rw 0 0\n")
        udc = base / "udc" / "controller"
        udc.mkdir(parents=True)
        (udc / "state").write_text(initial + "\n")
        # The ready message alone lasts longer than this timeout. Home gets a fresh second.
        (base / "settings.ini").write_text(f"display.timeout={30 if leave else 1}\n")
        commands = ["wait 250", "dump", "tapon Get started", "tapon Continue", "tapon Not now",
                    *["tapon Continue"] * 2, "tapon Finish", "wait 150"]
        if change:
            commands.append("udc " + change)
        if leave:  # within the ready message, a scan with covers to make: two quick taps are one
            checked = 0 if leave == "no cover yet" else 3
            made = int(checked > 0)
            commands += ["await scanned 5000", "scanevent started", "wait 100", "dump", f"scanevent covers {checked} 10",
                         "wait 400", "dump", "wait 5200", "dump", "tapon Continue in background"]
            if leave == "failed":
                commands.append("scanevent failed")
            commands += ["wait 500", "dump"]
            if leave != "failed":
                commands += [f"scanevent covers 5 10 {made}", "wait 100"]
            commands += ["dump", "depth", "scanevent done 1", "wait 500", "dump", "quit"]
        else:
            commands += ["wait 850", "dump", "wait 800", "dump", "quit"]
        script = base / "verify.txt"
        script.write_text("\n".join(commands) + "\n")
        env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                   R1_STATE_DIR=tmp, R1_LIBRARY_ROOT=str(card), R1_LIBRARY_DB=str(base / "db/library.db"),
                   R1_VERIFY=str(script), R1_UDC=str(udc.parent), R1_CARD_DEV=str(dev),
                   R1_CONFIGFS=str(base / "configfs"), R1_MOUNTS=str(base / "mounts"))
        run = subprocess.run([str(BIN)], env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             timeout=20)
        out = run.stdout
        if leave:
            assert run.returncode == 0 and out.count("dump: end") == 7 and "tapon: none" not in out, out
            _, listing, early, covers, home, progress, done, _ = out.split("dump: end")
            assert "Continue in background" not in listing, out  # nothing to go on with yet
            # Waiting comes first: the way out shows only once the covers have taken a while.
            assert "Preparing album covers" in early and "Continue in background" not in early, out
            assert "Continue in background" in covers and "Preparing album covers" in covers and f"{checked * 10}%" in covers, out
            assert "Home" in home and "Preparing album covers" not in home, out
            if leave == "failed":
                assert "of 10" not in home, out
            else:
                assert f"{checked} of 10" in home and "5 of 10" in progress, out
            assert "Home" in done and "of 10" not in done, out
            print(f"ok: left while the covers are made, {leave}")
            return
        assert run.returncode == 0 and out.count("dump: end") == 3, out
        setup, loading, home, _ = out.split("dump: end")
        assert "Welcome" in setup and "USB connected" not in setup, out
        assert "Library ready" in loading and "USB connected" not in loading, out
        assert "Home" in home and ("USB connected" in home) == expect_prompt, out
        print(f"ok: USB {initial} at startup, {change or 'unchanged'} during loading")


if __name__ == "__main__":
    check("configured", None, True)
    check("configured", "not attached", False)
    check("not attached", "configured", True)
    check("not attached", None, False, "covers")
    check("not attached", None, False, "failed")
    check("not attached", None, False, "no cover yet")
