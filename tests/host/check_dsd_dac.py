#!/usr/bin/env python3
"""DSD gain belongs to local DSD playback, across USB and Bluetooth DAC modes.

Uses the real app with a restored, paused DSF and minimal DAC device fakes.
volume-raw observes the production attenuation calculation before the ALSA write.
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/r1player"
FIX = REPO / "build/fixtures"
UDC = "13500000.otg"
START_BT = ["bt-fake device AA:BB:CC:DD:EE:11 Phone paired", "btdacact start", "wait 500"]


def run(cmd, env):
    r = subprocess.run(cmd, env=env, text=True, capture_output=True, timeout=40)
    out = r.stdout + r.stderr
    assert r.returncode == 0, out
    assert "verify: cannot read" not in out, f"unknown verify command\n{out}"
    return out


def check_gain(base, bluetooth):
    root = base / "card"
    root.mkdir()
    path = root / "dsd.dsf"
    shutil.copy(FIX / "dsd64_1k.dsf", path)
    state = base / "state"
    state.mkdir()
    (state / "settings.ini").write_text("setup.done=1\n")
    (state / "state").write_text(
        "r1player-state 1\nfolder=DSD\nindex=0\nposition_ms=0\nshuffle=0\nseed=7\n"
        f"shuffle_first=0\nrepeat=0\nvolume=15\ncount=1\npath={path}\nend\n")

    # Minimal fake USB gadget / UDC / UAC / BT sink fixtures.
    cfg = base / "configfs"
    g = cfg / "usb_gadget/adb_demo"
    (g / "functions/ffs.adb").mkdir(parents=True)
    (g / "configs/c.1").mkdir(parents=True)
    (g / "configs/c.1/ffs.adb").symlink_to(g / "functions/ffs.adb")
    for name, v in (("idVendor", "0x18d1"), ("idProduct", "0xd002"), ("bDeviceClass", "0x00"),
                    ("bDeviceSubClass", "0x00"), ("bDeviceProtocol", "0x00"), ("UDC", UDC)):
        (g / name).write_text(v + "\n")
    (g / "strings/0x409").mkdir(parents=True)
    (g / "strings/0x409/manufacturer").write_text("ingenic\n")
    (g / "strings/0x409/product").write_text("composite-adb\n")
    udc = base / "udc"
    (udc / UDC).mkdir(parents=True)
    (udc / UDC / "state").write_text("configured\n")
    role = base / "tcs1421_cfg"
    role.write_text("NormalDRP\n")
    charger = base / "axp_reg18"
    charger.write_text("0x0a")
    ffs = base / "ffs/hid"
    ffs.mkdir(parents=True)
    node = base / "uac_sa"
    os.mkfifo(node)
    Path(str(node) + ".rate").write_text("48000\n")
    sinks = base / "btsink"
    sinks.mkdir()

    env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
    env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
               R1_STATE_DIR=str(state), R1_LIBRARY_ROOT=str(root), R1_LIBRARY_DB=str(base / "db/library.db"),
               R1_CONFIGFS=str(cfg), R1_UDC=str(udc), R1_TCS1421_CFG=str(role), R1_CHARGER=str(charger),
               R1_UAC_NODE=str(node), R1_HID_FAKE=str(base / "hid.log"), R1_FFS_DIR=str(ffs),
               R1_DSD_GAIN="-6", R1_DOP="0")
    if bluetooth:
        env.update(R1_BT_FAKE="1", R1_BT_SINK=str(sinks))

    run([str(BIN), "--scan"], env)
    start = START_BT if bluetooth else ["dacact start", "wait 500"]
    mode = "btdacact" if bluetooth else "dacact"
    script = base / "verify.txt"
    script.write_text("\n".join(["wait 600", "volume-raw", *start, "volume-raw",
                                 f"{mode} stop", "wait 200", "volume-raw", "quit"]) + "\n")
    fd = os.open(node, os.O_RDWR | os.O_NONBLOCK)
    try:
        out = run([str(BIN)], dict(env, R1_VERIFY=str(script)))
    finally:
        os.close(fd)
    raw = re.findall(r"^volume-raw: (-?\d+)$", out, re.M)
    # Local level 15 with -6 dB: 138. DAC level 25, PCM: 106.
    assert raw == ["138", "106", "138"], f"DSD gain leaked into DAC mode: {raw}\n{out}"
    print(f"ok: {'Bluetooth' if bluetooth else 'USB'} DAC excludes DSD gain and restores it on exit")


def main():
    for bluetooth in (False, True):
        with tempfile.TemporaryDirectory(prefix="r1dsddac-") as tmp:
            check_gain(Path(tmp), bluetooth)


if __name__ == "__main__":
    main()
