#!/usr/bin/env python3
"""The charge limit through the real app, on a fake supply and charge register: holds charging above
the limit, shows the battery light while held, lets a low battery charge over it, and a clean exit
always leaves charging on. Settings' slider sets it once the finger lets go, and the Control Panel's tile
switches it off and on again. The rule's edges are in the unit suite's test_charge_limit_rule."""
import os
import re
from pathlib import Path
import subprocess
import tempfile

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/koto"
TILE = ["panel open", "wait 800", "tap 78 176", "wait 300", "panel close", "wait 800"]  # the first tile
TRACK_Y = 658  # the slider's


def at(pct):
    """The slider's place for a limit: 50 to 100 (Off) over x 40 to 440."""
    return f"{40 + (pct - 50) * 8} {TRACK_Y}"


def main():
    with tempfile.TemporaryDirectory(prefix="r1chargelimit-") as tmp:
        base = Path(tmp)
        state = base / "state"
        state.mkdir()
        charger = base / "charger"
        charger.write_text("0x0a")
        leds = base / "leds"
        for attr in ("red/brightness", "red/trigger", "blue/brightness"):
            path = leds / attr
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("stale")
        supply = base / "power_supply"
        for attr, value in {"battery/type": "Battery", "battery/capacity": "70", "battery/status": "Charging",
                            "usb/type": "USB", "usb/online": "1"}.items():
            path = supply / attr
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(value)
        env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                   R1_STATE_DIR=str(state), R1_LIBRARY_ROOT=str(base / "none"),
                   R1_LIBRARY_DB=str(base / "db/library.db"),
                   R1_CHARGER=str(charger), R1_LEDS=str(leds), R1_POWER_SUPPLY=str(supply))
        settings = state / "settings.ini"
        held = "power: charge limit: charging held off at 70 %"

        def start(limit, capacity="70", cable="1", script_lines=()):
            limit = "" if limit is None else f"power.charge_limit={limit}\n"
            settings.write_text(f"setup.done=1\nlock.on=0\ncpanel.tiles_order=chargelimit,dark\n{limit}")
            (supply / "battery/capacity").write_text(capacity)
            (supply / "usb/online").write_text(cable)
            charger.write_text("0x0a")
            script = base / "verify.txt"
            script.write_text("\n".join(["wait 200", *script_lines, "quit"]) + "\n")
            r = subprocess.run([str(BIN)], env=dict(env, R1_VERIFY=str(script)),
                               text=True, capture_output=True, timeout=300)
            out = r.stdout + r.stderr
            assert r.returncode == 0, out
            return out

        def saved(key="power.charge_limit"):
            m = re.search(rf"^{re.escape(key)}=(.*)$", settings.read_text(), re.M)
            return m and m[1]

        def blue():
            return (leds / "blue/brightness").read_text().strip()

        out = start(60)
        assert held in out, out
        assert blue() == "50", "charge limit: the light still shows charging while held"
        assert charger.read_text().strip() == "0x0a", "charge limit: the exit left charging off"
        print("ok: holds above the limit, the light shows the battery, a clean exit resumes charging")

        assert "charge limit" not in start(60, capacity="50")
        assert "charge limit" not in start(60, cable="0")
        assert "charge limit" not in start(0)
        print("ok: no hold below the limit, with no cable or with the limit off")

        out = start(5, capacity="8")
        assert "power: charge limit: charging held off at 8 %" in out, out
        assert "power: low battery: 8 % on the cable: charging on until 30 %, over the charge limit's hold" in out, out
        red = (leds / "red/trigger").read_text().strip(), (leds / "red/brightness").read_text().strip()
        assert red == ("breathing", "50") and blue() == "0", f"low battery: the light {red} blue {blue()}"
        print("ok: a low battery on the cable charges over the charge limit, and the light shows charging")

        sheet = ["go settings", "wait 500", "tapon Power", "wait 500", "tapon Charge limit", "wait 600"]
        # Past the battery's 70 % and back with the finger down: nothing is set, the charger is left alone.
        out = start(80, script_lines=[*sheet, f"finger {at(80)}", "wait 200", f"finger {at(60)}", "wait 200", "dump",
                                      f"finger {at(80)}", "wait 200", "finger up", "wait 200"])
        assert re.search(r"^dump: \d+ 60 %$", out, re.M), out
        assert "charge limit" not in out and saved() == "80", out
        out = start(80, script_lines=[*sheet, f"drag {at(80)} {at(65)} 300", "wait 200"])
        assert out.count(held) == 1 and saved() == "65", out
        out = start(95, script_lines=[*sheet, "tap 350 736", "wait 200", "dump"])  # plus, from the last limit
        assert re.search(r"^dump: \d+ Off$", out, re.M) and saved() == "0", out
        start(63, script_lines=[*sheet, "tap 240 300", "wait 400"])
        assert saved() == "63", "charge limit: opening the slider changed a limit set by hand"
        print("ok: the slider sets the limit when the finger lets go, Off at its end")

        out = start(63, script_lines=[*sheet[:4], *TILE, "dump", "tick", *TILE, "dump"])
        off, on = out.split("tick: ")
        assert re.search(r"^dump: \d+ Off$", off, re.M) and not re.search(r"^dump: \d+ 63 %$", off, re.M), out
        assert re.search(r"^dump: \d+ 63 %$", on, re.M) and saved() == "63", out
        start(63, script_lines=TILE)
        assert (saved(), saved("power.charge_limit_last")) == ("0", "63")
        start(None, script_lines=TILE)
        assert saved() == "80"
        print("ok: the tile switches the limit off and on again at the same %, 80 at first, and the Power page follows")


if __name__ == "__main__":
    main()
