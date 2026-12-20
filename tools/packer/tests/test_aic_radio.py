"""koto's radio.c with HiBy's own scripts for the newer R1s' AIC8800D40, taken from the stock image: their paths
are moved under a temporary root, and the kernel's side (drivers, rfkill, hci0, wlan0) is faked there by the
commands they call. It shows that the calls fit the scripts, not that the chip does what the scripts want."""
import os
import re
import shutil
import signal
import subprocess
from pathlib import Path

import pytest

import upt

REPO = Path(__file__).resolve().parents[3]
SCRIPTS = ["usr/bin/aic_radio.sh", "usr/bin/wifi_off.sh", "usr/bin/bt_enable_aic.sh", "usr/bin/bt_disable",
           "etc/init.d/S52wifi_aic_init_config", "module_driver/aic8800_fdrv.load"]
DRIVER = r"""
#include "src/device/radio.h"
#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	static const char *const names[] = {"wifi-load", "wifi-off", "bt-on", "bt-off"};
	for (int i = 1; i < argc; i++) {
		bool ok = false;
		if (strcmp(argv[i], "aic") == 0) ok = radio_aic();
		if (strcmp(argv[i], "sleep") == 0) ok = radio_sleep();
		for (int a = 0; a < 4; a++) if (strcmp(argv[i], names[a]) == 0) ok = radio_run((radio_act_t)a);
		printf("= %s %d\n", argv[i], ok);
	}
}
"""
FAKES = {
    "insmod": 'echo "$*" >>"$R/insmod"; [ -e "$R/no-chip" ] && { echo "insmod: no chip" >&2; exit 1; }\n'
              'mkdir -p "$R/sys/module/aic8800_fdrv" "$R/sys/class/net/wlan0"; echo x >"$R/sys/class/net/wlan0/address"\n',
    "rmmod": '[ -e "$R/stuck" ] && exit 1; rm -r "$R/sys/module/$1" "$R/sys/class/net/wlan0"\n',
    "hciattach": 'echo "$*" >"$R/hciattach"; [ "$(cat "$R/sys/class/rfkill/rfkill0/state")" = 1 ] || exit 1\n'
                 'trap \'rmdir "$R/sys/class/bluetooth/hci0"; rm "$R/pid"; exit 0\' TERM\n'
                 'echo $$ >"$R/pid"; mkdir "$R/sys/class/bluetooth/hci0"; while :; do sleep 0.05; done\n',
    "killall": 'case "$*" in *hciattach*) [ -e "$R/pid" ] && kill "$(cat "$R/pid")";; esac\n',
    "pidof": "exit 1\n",
    "bt-adapter": '[ -d "$R/sys/class/bluetooth/hci0" ]\n',
    **{name: "exit 0\n" for name in ("ifconfig", "hciconfig", "bt_test", "sdptool", "dmesg")},
}


@pytest.fixture
def radio(stock_upt, tmp_path):
    if not shutil.which("cc"):
        pytest.skip("no cc")
    root = tmp_path / "root"
    for name in SCRIPTS:
        text = upt.stock_file(stock_upt, tmp_path / name.replace("/", "_"), name).decode()
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(re.sub(r"(?<![\w.}/])/(?=(run|sys|usr|etc|tmp|data|module_driver|dev/ttyS0)\b)", f"{root}/", text))
    for d in ("run", "tmp", "dev", "bin", "usr/data", "sys/class/bluetooth", "sys/class/rfkill/rfkill0",
              "sys/module/aic8800_bsp", "sys/module/aic8800_btlpm"):
        (root / d).mkdir(parents=True, exist_ok=True)
    (root / "dev/ttyS0").symlink_to("/dev/null")  # a character device
    for name, text in {"run/r1_wireless_type": "aic", "run/aic_combo_power_gate": "1", "run/r1_wireless_loaded": "ok",
                       "usr/data/macaddr.txt": "02:00:00:00:00:01", "sys/class/rfkill/rfkill0/name": "bluetooth",
                       "sys/class/rfkill/rfkill0/state": "0"}.items():
        (root / name).write_text(text + "\n")
    for name, body in FAKES.items():
        (root / "bin" / name).write_text(f'#!/bin/sh\nR="{root}"\n{body}')
        (root / "bin" / name).chmod(0o755)
    (tmp_path / "main.c").write_text(DRIVER)
    subprocess.run(["cc", "-std=gnu11", f"-I{REPO}", "-o", tmp_path / "radio", tmp_path / "main.c",
                    REPO / "src/device/radio.c", REPO / "src/device/child.c"], check=True)
    env = {"PATH": f"{root}/bin:{os.environ['PATH']}", "R1_RADIO_ROOT": str(root), "LC_ALL": "C"}

    def run(*acts):
        r = subprocess.run([tmp_path / "radio", *acts], env=env, capture_output=True, text=True, timeout=60)
        return [int(line.split()[2]) for line in r.stdout.splitlines() if line.startswith("= ")], r.stdout

    yield root, run
    if (root / "pid").exists():
        os.kill(int((root / "pid").read_text()), signal.SIGKILL)


def radios_gone(root):
    return (not (root / "sys/module/aic8800_fdrv").exists() and not (root / "sys/class/bluetooth/hci0").exists()
            and (root / "sys/class/rfkill/rfkill0/state").read_text().strip() == "0")


def test_both_radios_come_up_and_a_suspend_finds_them_off(radio):
    root, run = radio
    got, out = run("aic", "wifi-load", "bt-on")
    assert got == [1, 1, 1], out
    assert (root / "sys/class/net/wlan0").is_dir() and (root / "sys/class/bluetooth/hci0").is_dir()
    assert (root / "insmod").read_text().split()[0].endswith("/module_driver/aic8800_fdrv.ko")
    got, out = run("wifi-off")  # Bluetooth stays
    assert got == [1] and not (root / "sys/class/net/wlan0").exists(), out
    assert (root / "sys/class/bluetooth/hci0").is_dir()
    got, out = run("wifi-load", "sleep")
    assert got == [1, 1] and radios_gone(root), out
    got, out = run("bt-on", "bt-off", "bt-off")  # off again is fine
    assert got == [1, 1, 1] and radios_gone(root), out


def test_a_radio_that_stays_on_stops_the_suspend(radio):
    root, run = radio
    (root / "stuck").write_text("")
    got, out = run("wifi-load", "sleep")
    assert got == [1, 0] and "radio: still on: Wi-Fi\n" in out, out


def test_a_dead_chip_fails_with_its_reason_and_may_sleep(radio):
    root, run = radio
    (root / "no-chip").write_text("")
    got, out = run("wifi-load", "sleep")
    assert got == [0, 1] and "radio: wifi-load: insmod: no chip" in out, out


def test_a_broadcom_r1_is_not_taken_for_one(radio):
    root, run = radio
    (root / "run/r1_wireless_type").write_text("bcm\n")
    assert run("aic")[0] == [0]
    (root / "run/r1_wireless_type").unlink()  # firmware 1.6
    assert run("aic")[0] == [0]
