"""The start script (tools/packer/overlays/r1player/usr/bin/koto.sh) with a fake player, a fake
stock script and fake i2cget/i2cset. Plain POSIX sh; each test also runs under the stock image's
own busybox ash (qemu-mipsel) when the extracted rootfs and qemu are there."""
import os
import shutil
import signal
import subprocess
import time
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "packer/overlays/r1player/usr/bin/koto.sh"
ROOTFS = Path(os.environ.get("R1_STOCK_ROOTFS", Path.home() / "code/hiby/analysis/rootfs"))


@pytest.fixture(params=["sh", "busybox"])
def shell(request):
    if request.param == "sh":
        return ["/bin/sh"]
    if not (shutil.which("qemu-mipsel") and (ROOTFS / "bin/busybox").exists()):
        pytest.skip("no qemu-mipsel or stock rootfs for busybox ash")
    return ["qemu-mipsel", "-L", str(ROOTFS), str(ROOTFS / "bin/busybox"), "sh"]


def script(path, body):
    path.write_text("#!/bin/sh\n" + body)
    path.chmod(0o755)


def make_env(tmp_path, player_body="exit 0\n", reg="0x0a"):
    state = tmp_path / "state"
    state.mkdir()
    script(tmp_path / "player", f'echo start >> "{tmp_path}/starts"\necho hello\n{player_body}')
    script(tmp_path / "stock", f'echo run >> "{tmp_path}/stock-runs"\n')
    # Never the host's own i2c tools: the fakes come first on PATH.
    bin_dir = tmp_path / "bin"
    bin_dir.mkdir()
    (tmp_path / "reg").write_text(reg + "\n")
    script(bin_dir / "i2cget", f'cat "{tmp_path}/reg"\n')
    script(bin_dir / "i2cset", f'echo "$*" >> "{tmp_path}/i2cset"\n')
    # Bluetooth before stock: killall and pidof are fakes by path (never the host's processes); pidof finds one
    # running while the file "bt-running" exists; the radio's rfkill is a file. No stock bt init unless a test
    # makes one (bt_init).
    script(bin_dir / "fake-killall", f'echo "$*" >> "{tmp_path}/killall"\n')
    script(bin_dir / "fake-pidof", f'[ -e "{tmp_path}/bt-running" ]\n')
    # The reboot: recorded ("-" for none, or its arguments), then init's TERM to the script, as a real one's
    # rcK sends it (S92's stop), unless the file "no-reboot" exists (init stuck).
    script(bin_dir / "fake-reboot", f'echo "${{*:--}}" >> "{tmp_path}/reboots"\n'
           f'[ -e "{tmp_path}/no-reboot" ] || kill -TERM $PPID\n')
    (tmp_path / "rfkill").write_text("1\n")
    env = {"PATH": f"{bin_dir}:{os.environ['PATH']}", "LC_ALL": "C", "R1SH_STATE": str(state),
           "R1SH_PLAYER": str(tmp_path / "player"), "R1SH_STOCK": str(tmp_path / "stock"),
           "R1SH_STOPPING": str(tmp_path / "stopping"), "R1SH_ALIVE": str(tmp_path / "alive"),
           "R1SH_BEAT": "0.2", "R1SH_OLD_STATE": str(tmp_path / "r1player"),
           "R1SH_KILLALL": str(bin_dir / "fake-killall"), "R1SH_PIDOF": str(bin_dir / "fake-pidof"),
           "R1SH_RFKILL": str(tmp_path / "rfkill"), "R1SH_STOCK_BT": str(tmp_path / "stock-bt-init"),
           "R1SH_REBOOT": str(bin_dir / "fake-reboot"), "R1SH_REBOOT_WAIT": "1"}
    return state, env


def bt_init(tmp_path, body=""):
    """A stock bt init that records its start (its argument, and the radio's state then) and its pid, then runs body."""
    script(tmp_path / "stock-bt-init", f'echo "$1 rfkill=$(cat "{tmp_path}/rfkill")" >> "{tmp_path}/bt-runs"\n'
           f'echo $$ > "{tmp_path}/bt-pid"\n{body}')


def run(shell, env, timeout=30):
    return subprocess.run(shell + [str(SCRIPT)], env=env, capture_output=True, text=True, timeout=timeout)


def count(path):
    return len(path.read_text().split()) if path.exists() else 0


def starts_file(state):
    p = state / "starts"
    return p.read_text().strip() if p.exists() else None


def wait_for(cond, timeout=10):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if cond():
            return True
        time.sleep(0.05)
    return False


def lines(path):
    return path.read_text().splitlines() if path.exists() else []


def test_three_failed_starts_in_one_boot_reboot_into_stock(tmp_path, shell):
    # koto has drawn in this boot: stock would not (device-notes), so it comes at the next boot.
    state, env = make_env(tmp_path, "exit 1\n")
    env["R1SH_CRASH_WINDOW"] = "0"  # the count of starts alone
    (state / "crashes").write_text("2\n")  # the builds before: their count goes
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 3
    assert count(tmp_path / "stock-runs") == 0
    assert lines(tmp_path / "reboots") == ["-"]  # init's reboot (rcK), not -f
    assert (state / "boot-stock").exists()
    assert starts_file(state) is None
    assert not (state / "crashes").exists()
    assert "three failed starts; restarting into the stock player" in (state / "koto.log").read_text()


def test_three_failed_starts_at_boot_run_stock_at_once(tmp_path, shell):
    # The count from the boots before: nothing has drawn yet, stock now, no reboot.
    state, env = make_env(tmp_path)
    (state / "starts").write_text("3\n")
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 0
    assert count(tmp_path / "stock-runs") == 1
    assert not (tmp_path / "reboots").exists()
    assert starts_file(state) is None
    assert "three failed starts; starting the stock player" in (state / "koto.log").read_text()


def test_starts_cut_short_by_power_offs_run_stock(tmp_path, shell):
    # A hang at boot and the power key held until the R1 goes off, three times: the fourth boot is stock's.
    state, env = make_env(tmp_path, "exec sleep 100\n")
    for boot in range(1, 4):
        p = subprocess.Popen(shell + [str(SCRIPT)], env=env, start_new_session=True,
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        assert wait_for(lambda: count(tmp_path / "starts") == boot), boot
        os.killpg(p.pid, signal.SIGKILL)
        p.wait()
        assert starts_file(state) == str(boot)
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 3
    assert count(tmp_path / "stock-runs") == 1
    assert starts_file(state) is None


def test_a_healthy_start_clears_the_count(tmp_path, shell):
    # koto deletes starts once healthy; a crash after that is not a failed start. The fourth run stops.
    state, env = make_env(tmp_path, f'rm -f "{tmp_path}/state/starts"\n'
                          f'[ "$(wc -l < "{tmp_path}/starts")" -ge 4 ] && touch "{tmp_path}/stopping"\nexit 1\n')
    env["R1SH_CRASH_WINDOW"] = "0"
    (state / "starts").write_text("2\n")
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 4
    assert count(tmp_path / "stock-runs") == 0


def test_three_crashes_in_ten_minutes_reboot_into_stock(tmp_path, shell):
    state, env = make_env(tmp_path, f'rm -f "{tmp_path}/state/starts"\nexit 1\n')
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 3
    assert count(tmp_path / "stock-runs") == 0
    assert lines(tmp_path / "reboots") == ["-"]
    assert (state / "boot-stock").exists()
    assert "three crashes" in (state / "koto.log").read_text()
    # The next boot: stock at once, boot-stock gone, no reboot; the one after: koto again. No loop.
    (tmp_path / "reboots").unlink()
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "stock-runs") == 1 and count(tmp_path / "starts") == 3
    assert not (state / "boot-stock").exists() and not (tmp_path / "reboots").exists()
    env["R1SH_ONCE"] = "1"
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 4 and count(tmp_path / "stock-runs") == 1


def test_a_hung_player_is_killed_and_counted(tmp_path, shell):
    # Its main loop beat once (the second move), then stopped: 3 checks, not the start-up's grace.
    state, env = make_env(tmp_path, f'echo 1 > "{tmp_path}/alive"\nsleep 0.5\necho 2 > "{tmp_path}/alive"\n'
                          'exec sleep 100\n')
    env["R1SH_ONCE"] = "1"
    env["R1SH_GRACE"] = "100"
    t0 = time.monotonic()
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert time.monotonic() - t0 < 10
    assert "heartbeat stopped at '2'" in (state / "koto.log").read_text()
    assert starts_file(state) == "1"
    assert count(tmp_path / "stock-runs") == 0


def test_a_player_hung_in_its_start_up_is_killed_after_the_grace(tmp_path, shell):
    state, env = make_env(tmp_path, f'echo 1 > "{tmp_path}/alive"\nexec sleep 100\n')
    env["R1SH_ONCE"] = "1"
    env["R1SH_GRACE"] = "8"
    t0 = time.monotonic()
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert 1.4 < time.monotonic() - t0 < 10
    assert "heartbeat stopped at '1'" in (state / "koto.log").read_text()


def test_a_long_start_up_is_not_killed(tmp_path, shell):
    # A library migration before the main loop: one beat, then 1.2 s (6 checks) without one.
    state, env = make_env(tmp_path, f'echo 1 > "{tmp_path}/alive"\nsleep 1.2\n'
                          f'i=1\nwhile [ $i -lt 10 ]; do i=$((i+1)); echo $i > "{tmp_path}/alive"; sleep 0.1; done\n')
    env["R1SH_ONCE"] = "1"
    env["R1SH_GRACE"] = "20"
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert "heartbeat" not in (state / "koto.log").read_text()


def test_a_chain_of_short_re_executes_is_not_killed(tmp_path, shell):
    # The review's case: each image lives less than a beat. koto's count goes on from the file's
    # (alive.c), so it keeps moving; 12 images, then a power off.
    alive, gen = tmp_path / "alive", tmp_path / "gen"
    state, env = make_env(tmp_path, f"""b=$(cat "{alive}" 2>/dev/null); b=$((${{b:-0}} + 1)); echo $b > "{alive}"
g=$(cat "{gen}" 2>/dev/null); g=$((${{g:-0}} + 1)); echo $g > "{gen}"
[ $g -ge 12 ] && {{ touch "{tmp_path}/stopping"; exit 0; }}
sleep 0.15
echo $((b + 1)) > "{alive}"
sleep 0.01
exec "{tmp_path}/player"
""")
    env["R1SH_GRACE"] = "3"
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert gen.read_text().strip() == "12"
    assert "heartbeat" not in (state / "koto.log").read_text()
    assert count(tmp_path / "stock-runs") == 0


def test_a_beating_player_is_not_killed(tmp_path, shell):
    state, env = make_env(tmp_path, f'i=0\nwhile [ $i -lt 20 ]; do i=$((i+1)); echo $i > "{tmp_path}/alive"; sleep 0.1; done\n')
    env["R1SH_ONCE"] = "1"
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert "heartbeat" not in (state / "koto.log").read_text()


@pytest.mark.skipif(os.geteuid() == 0, reason="root writes anywhere")
@pytest.mark.parametrize("case", ["read-only", "missing"])
def test_an_unwritable_state_folder_runs_stock_at_once(tmp_path, shell, case):
    # /data read-only after an error, or not mounted at all: stock, never a spin.
    state, env = make_env(tmp_path)
    if case == "read-only":
        (state / "starts").write_text("0\n")
        (state / "koto.log").write_text("old\n")
        for f in (state / "starts", state / "koto.log", state):
            f.chmod(0o555)
    else:
        ro = tmp_path / "ro"
        ro.mkdir()
        ro.chmod(0o555)
        env["R1SH_STATE"] = str(ro / "koto")
    try:
        r = run(shell, env, timeout=10)
    finally:
        state.chmod(0o755)
        (tmp_path / "ro").exists() and (tmp_path / "ro").chmod(0o755)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 0
    assert count(tmp_path / "stock-runs") == 1
    assert not (tmp_path / "reboots").exists()  # a boot's own decision: no reboot, nothing to loop


@pytest.mark.skipif(os.geteuid() == 0, reason="root writes anywhere")
def test_a_state_folder_unwritable_after_a_crash_still_reboots_and_the_boot_runs_stock(tmp_path, shell):
    state, env = make_env(tmp_path, f'chmod 444 "{tmp_path}/state/starts"\nchmod 555 "{tmp_path}/state"\nexit 1\n')
    try:
        r = run(shell, env)
        assert r.returncode == 0, r.stderr
        assert count(tmp_path / "starts") == 1 and count(tmp_path / "stock-runs") == 0
        assert lines(tmp_path / "reboots") == ["-"]
        assert not (state / "boot-stock").exists()
        log = (state / "koto.log").read_text()
        assert "the state folder cannot be written; restarting into the stock player" in log
        assert "cannot write boot-stock" in log
        # The boot after: /data still read-only, so stock at once, with no reboot.
        r = run(shell, env)
        assert r.returncode == 0, r.stderr
        assert count(tmp_path / "starts") == 1 and count(tmp_path / "stock-runs") == 1
        assert lines(tmp_path / "reboots") == ["-"]
    finally:
        state.chmod(0o755)


@pytest.mark.parametrize("why", ["boot-stock", "starts"])
def test_koto_run_in_this_boot_before_the_script_reboots_into_stock(tmp_path, shell, why):
    # The script started again in a boot where koto has drawn (its heartbeat file is there).
    state, env = make_env(tmp_path)
    (tmp_path / "alive").write_text("7\n")
    (state / ("boot-stock" if why == "boot-stock" else "starts")).write_text("" if why == "boot-stock" else "3\n")
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 0 and count(tmp_path / "stock-runs") == 0
    assert lines(tmp_path / "reboots") == ["-"]
    assert (state / "boot-stock").exists()
    assert starts_file(state) is None


def test_a_reboot_that_never_comes_is_forced_then_stock_runs_here(tmp_path, shell):
    state, env = make_env(tmp_path, f'rm -f "{tmp_path}/state/starts"\nexit 1\n')
    (tmp_path / "no-reboot").write_text("")
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert lines(tmp_path / "reboots") == ["-", "-f"]
    assert count(tmp_path / "stock-runs") == 1
    assert not (state / "boot-stock").exists()  # stock ran: the next boot is koto's
    log = (state / "koto.log").read_text()
    assert "no reboot after 1 s; forcing one" in log
    assert "no reboot; starting the stock player in this boot" in log


def test_a_log_that_cannot_be_opened_is_dev_null(tmp_path, shell):
    state, env = make_env(tmp_path)
    env["R1SH_ONCE"] = "1"
    (state / "koto.log").mkdir()
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 1


def test_sigterm_ends_without_a_restart_or_a_count(tmp_path, shell):
    # init's shutdown or adb reboot: koto gets the signal too, nothing starts again, the start is not counted.
    state, env = make_env(tmp_path, f'trap \'echo term >> "{tmp_path}/terms"; exit 0\' TERM\n'
                          'while :; do sleep 0.1; done\n')
    (state / "starts").write_text("1\n")
    p = subprocess.Popen(shell + [str(SCRIPT)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    assert wait_for(lambda: starts_file(state) == "2")
    time.sleep(0.3)
    p.send_signal(signal.SIGTERM)
    _, err = p.communicate(timeout=10)
    assert p.returncode == 0, err
    assert count(tmp_path / "terms") == 1
    assert count(tmp_path / "starts") == 1
    assert count(tmp_path / "stock-runs") == 0
    assert starts_file(state) == "1"


def test_sigterm_puts_the_count_back_before_init_kills_everything(tmp_path, shell):
    # Busybox init sends TERM, then KILL a second later: koto's shutdown is slower than that.
    state, env = make_env(tmp_path, "trap '' TERM\nwhile :; do sleep 0.1; done\n")
    (state / "starts").write_text("1\n")
    p = subprocess.Popen(shell + [str(SCRIPT)], env=env, start_new_session=True,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    assert wait_for(lambda: starts_file(state) == "2")
    time.sleep(0.3)
    p.send_signal(signal.SIGTERM)
    time.sleep(1)
    os.killpg(p.pid, signal.SIGKILL)
    p.wait()
    assert starts_file(state) == "1"


def test_stopping_player_is_not_a_crash(tmp_path, shell):
    # Power off, Restart, Restart into stock and Update: koto writes the stopping file before it
    # asks init for the reboot; init's shutdown ends it. Not a crash, and nothing starts again in
    # the dying boot: boot-stock is for the next one.
    state, env = make_env(tmp_path, f'touch "{tmp_path}/stopping"\ntouch "{tmp_path}/state/boot-stock"\nexit 0\n')
    (state / "starts").write_text("1\n")
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 1
    assert count(tmp_path / "stock-runs") == 0
    assert (state / "boot-stock").exists()
    assert starts_file(state) == "1"


@pytest.mark.parametrize("reg,written", [("0x08", "-f -y 0 0x34 0x18 0x0a"), ("0x0a", None)])
def test_boot_stock_runs_stock_once_with_charging_on(tmp_path, shell, reg, written):
    state, env = make_env(tmp_path, reg=reg)
    (state / "boot-stock").write_text("")
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "stock-runs") == 1
    assert count(tmp_path / "starts") == 0
    assert not (state / "boot-stock").exists()
    i2cset = tmp_path / "i2cset"
    assert (i2cset.read_text().strip() if i2cset.exists() else None) == written


BT_NAMES = ["bluealsa", "bluetoothd", "bt-agent", "brcm_patchram_plus", "hciattach", "dbus-daemon"]


def end_bt_init(tmp_path):
    pid = tmp_path / "bt-pid"
    if pid.exists():
        try:
            os.kill(int(pid.read_text()), signal.SIGKILL)
        except ProcessLookupError:
            pass


@pytest.mark.parametrize("why", ["boot-stock", "starts"])
def test_stock_gets_its_bluetooth_start_up_in_the_background(tmp_path, shell, why):
    # koto's Bluetooth stopped (TERM to each daemon, the radio off), then stock's S80_bt_init "start" in its own
    # session, a second later, after the stock player has been started.
    state, env = make_env(tmp_path)
    (state / ("boot-stock" if why == "boot-stock" else "starts")).write_text("" if why == "boot-stock" else "3\n")
    bt_init(tmp_path, f'[ -e "{tmp_path}/stock-runs" ] && echo after >> "{tmp_path}/bt-runs"\nexec sleep 30\n')
    try:
        r = run(shell, env)
        assert r.returncode == 0, r.stderr
        assert count(tmp_path / "stock-runs") == 1
        assert (tmp_path / "killall").read_text().split("\n")[:-1] == BT_NAMES  # no -KILL: none ignored the TERM
        assert (tmp_path / "rfkill").read_text().strip() == "0"
        assert wait_for(lambda: count(tmp_path / "bt-runs") == 3), (tmp_path / "bt-runs").read_text()
        assert (tmp_path / "bt-runs").read_text() == "start rfkill=0\nafter\n"
        pid = int((tmp_path / "bt-pid").read_text())
        assert Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()[3] == str(pid), "not its own session"
    finally:
        end_bt_init(tmp_path)


def test_a_hanging_bt_init_does_not_hold_stock_up(tmp_path, shell):
    state, env = make_env(tmp_path)
    (state / "boot-stock").write_text("")
    bt_init(tmp_path, "exec sleep 60\n")
    try:
        t0 = time.monotonic()
        r = run(shell, env, timeout=20)
        assert r.returncode == 0, r.stderr
        assert time.monotonic() - t0 < 5
        assert count(tmp_path / "stock-runs") == 1
        assert wait_for(lambda: (tmp_path / "bt-pid").exists())
        os.kill(int((tmp_path / "bt-pid").read_text()), 0)  # still running, and nobody waits for it
    finally:
        end_bt_init(tmp_path)


def test_a_bluetooth_daemon_that_ignores_term_is_killed_within_seconds(tmp_path, shell):
    state, env = make_env(tmp_path)
    (state / "boot-stock").write_text("")
    (tmp_path / "bt-running").write_text("")  # pidof finds one whatever is sent
    t0 = time.monotonic()
    r = run(shell, env, timeout=20)
    assert r.returncode == 0, r.stderr
    assert 2.5 < time.monotonic() - t0 < 10
    assert (tmp_path / "killall").read_text().split("\n")[:-1] == BT_NAMES + [f"-KILL {n}" for n in BT_NAMES]
    assert count(tmp_path / "stock-runs") == 1


@pytest.mark.parametrize("case", ["missing", "not executable"])
def test_stock_runs_without_its_bt_init(tmp_path, shell, case):
    state, env = make_env(tmp_path)
    (state / "boot-stock").write_text("")
    if case == "not executable":
        (tmp_path / "stock-bt-init").write_text("#!/bin/sh\necho run >> bt-runs\n")
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "stock-runs") == 1
    assert "the stock player starts without Bluetooth" in (state / "koto.log").read_text()
    assert not (tmp_path / "bt-runs").exists()


@pytest.mark.parametrize("content", [None, "x\n", ""])
def test_missing_or_garbage_count_is_zero(tmp_path, shell, content):
    state, env = make_env(tmp_path)
    env["R1SH_ONCE"] = "1"
    if content is not None:
        (state / "starts").write_text(content)
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 1
    assert starts_file(state) == "1"


def test_log_rotates(tmp_path, shell):
    state, env = make_env(tmp_path)
    env["R1SH_ONCE"] = "1"
    (state / "koto.log").write_bytes(b"x" * 262145)
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert (state / "koto.log.1").stat().st_size == 262145
    assert (state / "koto.log").read_text() == "hello\n"


def test_missing_log_is_quiet(tmp_path, shell):
    # The first start of a fresh state directory has no log yet: no error on stderr for it.
    state, env = make_env(tmp_path)
    env["R1SH_ONCE"] = "1"
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert r.stderr == "", r.stderr
    assert (state / "koto.log").read_text() == "hello\n"


def test_small_log_is_appended(tmp_path, shell):
    state, env = make_env(tmp_path)
    env["R1SH_ONCE"] = "1"
    (state / "koto.log").write_text("old\n")
    run(shell, env)
    assert (state / "koto.log").read_text() == "old\nhello\n"
    assert not (state / "koto.log.1").exists()


def test_leftover_stopping_file_is_removed(tmp_path, shell):
    state, env = make_env(tmp_path)
    env["R1SH_ONCE"] = "1"
    (tmp_path / "stopping").write_text("")
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert count(tmp_path / "starts") == 1
    assert not (tmp_path / "stopping").exists()
    assert starts_file(state) == "1"


def test_shellcheck():
    if not shutil.which("shellcheck"):
        pytest.skip("shellcheck not installed")
    r = subprocess.run(["shellcheck", "-s", "sh", str(SCRIPT)], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout


def test_first_start_moves_the_old_folder_and_links_it(tmp_path, shell):
    # The rename from r1player: its folder becomes koto's, and the old name still reaches it.
    state, env = make_env(tmp_path)
    state.rmdir()
    old = tmp_path / "r1player"
    old.mkdir()
    (old / "settings.ini").write_text("kept\n")
    env["R1SH_STATE"] = str(tmp_path / "koto")
    env["R1SH_ONCE"] = "1"
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    koto = tmp_path / "koto"
    assert (koto / "settings.ini").read_text() == "kept\n"
    assert old.is_symlink() and os.readlink(old) == "koto"
    assert (koto / "koto.log").read_text() == "hello\n"


def test_an_empty_new_folder_does_not_block_the_move(tmp_path, shell):
    state, env = make_env(tmp_path)  # state: an empty folder, made before the first start
    old = tmp_path / "r1player"
    old.mkdir()
    (old / "settings.ini").write_text("kept\n")
    env["R1SH_ONCE"] = "1"
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert (state / "settings.ini").read_text() == "kept\n"
    assert old.is_symlink()


def test_a_used_new_folder_is_kept_and_the_old_left_alone(tmp_path, shell):
    state, env = make_env(tmp_path)
    (state / "settings.ini").write_text("new\n")
    old = tmp_path / "r1player"
    old.mkdir()
    (old / "settings.ini").write_text("old\n")
    env["R1SH_ONCE"] = "1"
    r = run(shell, env)
    assert r.returncode == 0, r.stderr
    assert (state / "settings.ini").read_text() == "new\n"
    assert not old.is_symlink() and (old / "settings.ini").read_text() == "old\n"
