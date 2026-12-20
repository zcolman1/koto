#!/usr/bin/env python3
"""A setting and the volume changed just before the end are on the disk after every way out: a quit (SIGTERM),
a power off, a restart into the stock player, a re-execute, and before a standby (killed right after it). The
writer thread is held off (R1_PREFS_WAIT_MS), so only the exit's own write can have put them there. Then a
plain kill -9 three seconds after the change (the volume waits two for another), with the thread as it is."""
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/r1player"
CHANGE = ["night-set warmth 11", "night-set warmth 37", "key volup down", "key volup up"]


class Rig:
    def __init__(self, base):
        self.state = base / "state"
        self.state.mkdir(parents=True)
        self.ini = self.state / "settings.ini"
        self.ini.write_text("setup.done=1\npower.standby_after=10\nunknown=kept\n")
        dev, mounts = base / "mmcblk0p1", base / "mounts"
        dev.touch()
        mounts.touch()
        (base / "lib").mkdir()
        mount = base / "mount"
        mount.write_text(f'#!/bin/sh\necho "$5 $6 $2 rw 0 0" >> "{mounts}"\n')
        umount = base / "umount"
        umount.write_text(f'#!/bin/sh\n: > "{mounts}"\n')
        mount.chmod(0o755)
        umount.chmod(0o755)
        self.script = base / "verify.txt"
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                        R1_STATE_DIR=str(self.state), R1_LIBRARY_ROOT=str(base / "lib"),
                        R1_LIBRARY_DB=str(base / "db/library.db"), R1_VERIFY=str(self.script), R1_FAKE_SUSPEND="5",
                        R1_CARD_DEV=str(dev), R1_CARD_DISK=str(dev), R1_MOUNTS=str(mounts),
                        R1_MOUNT_BIN=str(mount), R1_UMOUNT_BIN=str(umount))

    def check(self, what, out):
        ini = self.ini.read_text().splitlines()
        assert "night.warmth=37" in ini, f"{what}: the setting is lost: {ini}\n{out}"
        assert "unknown=kept" in ini and "setup.done=1" in ini, f"{what}: {ini}"
        place = self.state / "position"
        text = (self.state / "state").read_text() + (place.read_text() if place.exists() else "")
        assert "volume=21" in text.splitlines(), f"{what}: the volume is lost: {text}\n{out}"
        print(f"ok: {what}")

    def run(self, what, lines, said):
        self.script.write_text("\n".join(["wait 300", *lines]) + "\n")
        r = subprocess.run([str(BIN)], env=dict(self.env, R1_PREFS_WAIT_MS="600000"), text=True,
                           capture_output=True, timeout=40)
        out = r.stdout + r.stderr
        assert said in out, f"{what}: no {said!r}\n{out}"
        self.check(what, out)

    def kill_at(self, what, lines, line, after, **env):
        """kill -9, `after` seconds from the log line."""
        self.script.write_text("\n".join(["wait 300", *lines, "wait 60000"]) + "\n")
        p = subprocess.Popen([str(BIN)], env=dict(self.env, **env), text=True, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT)
        out = ""
        for text in p.stdout:
            out += text
            if line in text:
                break
        time.sleep(after)
        p.send_signal(signal.SIGKILL)
        out += p.communicate()[0]
        assert line in out, f"{what}: no {line!r}\n{out}"
        self.check(what, out)


def main():
    with tempfile.TemporaryDirectory(prefix="r1saveexit-") as tmp:
        base = Path(tmp)
        n = iter(range(100))

        def rig():
            return Rig(base / str(next(n)))

        rig().run("a quit", [*CHANGE, "quit"], "btstack: off")
        rig().run("a power off", [*CHANGE, "battery 1 0", "battery 1 0"], "power: would power off")
        r = rig()
        r.run("a restart into the stock player", [*CHANGE, "boot-stock"],
              "power: would reboot")
        assert (r.state / "boot-stock").exists()
        rig().run("a re-execute", [*CHANGE, "uevent remove block mmcblk0p1 DEVTYPE=partition"], "r1player: restart (")
        rig().kill_at("a standby", ["key power down", "key power up", "wait 100", *CHANGE[:2], "jack 1",
                                    "key volup down", "key volup up"],
                      "power: awake", 0, R1_PREFS_WAIT_MS="600000")
        rig().kill_at("a crash three seconds later", [*CHANGE, "mark changed"], "mark: changed", 3)


if __name__ == "__main__":
    main()
