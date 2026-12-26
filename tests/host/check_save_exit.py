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
BIN = REPO / "build/host/koto"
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
        # Not this computer's own charger: on a laptop that is plugged in, no cable could come.
        self.env["R1_POWER_SUPPLY"] = str(REPO / "tests/fixtures/power_supply/discharging")

    def check(self, what, out):
        ini = self.ini.read_text().splitlines()
        assert "night.warmth=37" in ini, f"{what}: the setting is lost: {ini}\n{out}"
        assert "unknown=kept" in ini and "setup.done=1" in ini, f"{what}: {ini}"
        place = self.state / "position"
        text = (self.state / "state").read_text() + (place.read_text() if place.exists() else "")
        assert "volume=21" in text.splitlines(), f"{what}: the volume is lost: {text}\n{out}"
        print(f"ok: {what}")

    def run(self, what, lines, *said, never=None):
        self.script.write_text("\n".join(["wait 300", *lines]) + "\n")
        r = subprocess.run([str(BIN)], env=dict(self.env, R1_PREFS_WAIT_MS="600000"), text=True,
                           capture_output=True, timeout=40)
        out = r.stdout + r.stderr
        at = -1
        for text in said:  # in this order
            at = out.find(text, at + 1)
            assert at >= 0, f"{what}: no {text!r}\n{out}"
        assert never is None or never not in out, f"{what}: {never!r}\n{out}"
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
        rig().run("a power off", [*CHANGE, "battery 1 0", "battery 1 0"],
                  "ui: powering off", "power: would power off")
        # Power off (left) and Restart (right), held on the power page: said on the screen before anything closes
        page = [*CHANGE, "key power down", "wait 1300", "key power up", "wait 300"]
        rig().run("a power off from the power page", [*page, "finger 124 354", "wait 2000"],
                  "power: the power page: power off", "ui: powering off", "btstack: off", "power: would power off")
        rig().run("a restart from the power page", [*page, "finger 356 354", "wait 2000"],
                  "power: the power page: restart", "ui: restarting", "btstack: off", "power: would reboot")
        rig().run("the empty battery's warning over an open power page",
                  [*page, "battery 1 0", "battery 1 0", "wait 300", "dump", *page[len(CHANGE):], "dump", "quit"],
                  "power: the battery is empty", never="Press and hold")
        rig().run("the power page once a cable has called the power off off",
                  [*CHANGE, "battery 1 0", "battery 1 0", "wait 100", "cable 1", *page[len(CHANGE):], "dump", "quit"],
                  "power: a cable came: staying on", "Press and hold")
        # A hold that slides off Restart is over, though the volume pop-up (Bluetooth's: the host has no mixer) is
        # there, under the page
        phones = "AA:BB:CC:DD:EE:11"
        r = rig()
        r.env["R1_BT_FAKE"] = "1"
        r.run("a hold let go over the volume pop-up",
              [*CHANGE, f"bt-fake device {phones} Phones paired", "bt on", "wait 500", f"bt connect {phones}", "wait 500",
               f"bt-fake pcm {phones} up", "wait 500", *page[len(CHANGE):], "key voldown down",
               "key voldown up", "wait 200", "volpop", "finger 400 354", "wait 100", "finger 445 180", "wait 1500",
               "finger up", "quit"], "volpop: shown=1", never="power: the power page")
        # The lock half dragged up as the page opens goes back to its place under it
        off_on = ["key power down", "key power up", "wait 300"] * 2
        rig().run("the lock dragged up under the power page",
                  [*CHANGE, *off_on, "lock", "finger 240 700", *(f"wait 50\nfinger 240 {y}" for y in range(680, 500, -20)),
                   "wait 100", "dumpg", *page[len(CHANGE):], "finger up", "wait 600", "dumpg", "tap 240 720", "wait 600",
                   "lock", "quit"],
                  "lock: up=1", "dumpg: 227 575 ", "dumpg: 227 755 ", "Press and hold", "lock: up=1")  # the glyph at its foot
        r = rig()
        r.run("a restart into the stock player", [*CHANGE, "boot-stock"],
              "ui: restarting", "power: would reboot")
        assert (r.state / "boot-stock").exists()
        rig().run("a re-execute", [*CHANGE, "uevent remove block mmcblk0p1 DEVTYPE=partition"], "koto: restart (")
        rig().kill_at("a standby", ["key power down", "key power up", "wait 100", *CHANGE[:2], "jack 1",
                                    "key volup down", "key volup up"],
                      "power: awake", 0, R1_PREFS_WAIT_MS="600000")
        rig().kill_at("a crash three seconds later", [*CHANGE, "mark changed"], "mark: changed", 3)


if __name__ == "__main__":
    main()
