#!/usr/bin/env python3
"""The charge limit through the real app, on a fake supply and charge register: holds charging above
the limit, shows the battery light while held, lets a low battery charge over it, and a clean exit
always leaves charging on. The rule's edges are in the unit suite's test_charge_limit_rule."""
import os
from pathlib import Path
import subprocess
import tempfile

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/r1player"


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

        def start(limit, capacity="70", cable="1"):
            settings.write_text(f"setup.done=1\npower.charge_limit={limit}\n")
            (supply / "battery/capacity").write_text(capacity)
            (supply / "usb/online").write_text(cable)
            charger.write_text("0x0a")
            script = base / "verify.txt"
            script.write_text("wait 200\nquit\n")
            r = subprocess.run([str(BIN)], env=dict(env, R1_VERIFY=str(script)),
                               text=True, capture_output=True, timeout=30)
            out = r.stdout + r.stderr
            assert r.returncode == 0, out
            return out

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


if __name__ == "__main__":
    main()
