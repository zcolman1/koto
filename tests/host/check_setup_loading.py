#!/usr/bin/env python3
"""USB asks once at Home after setup, as long as a host is still attached."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
BIN = ROOT / "build/host/koto"
TRACK = ROOT / "build/fixtures/lib/The Beatles/Abbey Road/01.flac"


def check(initial, change, expect_prompt):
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
        (base / "settings.ini").write_text("display.timeout=1\n")
        commands = ["wait 250", "dump", "tapon Get started", "tapon Continue", "tapon Not now",
                    *["tapon Continue"] * 2, "tapon Finish", "wait 150"]
        if change:
            commands.append("udc " + change)
        commands += ["wait 850", "dump", "wait 800", "dump", "quit"]
        script = base / "verify.txt"
        script.write_text("\n".join(commands) + "\n")
        env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                   R1_STATE_DIR=tmp, R1_LIBRARY_ROOT=str(card), R1_LIBRARY_DB=str(base / "db/library.db"),
                   R1_VERIFY=str(script), R1_UDC=str(udc.parent), R1_CARD_DEV=str(dev),
                   R1_CONFIGFS=str(base / "configfs"), R1_MOUNTS=str(base / "mounts"))
        run = subprocess.run([str(BIN)], env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             timeout=12)
        out = run.stdout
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
