import os
import subprocess
import time
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
DEPLOY = REPO / "tools" / "deploy.sh"
LIB = REPO / "tools" / "deploy_lib.sh"

# A stand-in for adb that records its arguments (NUL-separated, one call per
# line) instead of talking to a device. `push` and `wait-for-device` succeed.
FAKE_ADB = """#!/bin/sh
printf '%s\\0' "$@" >> "$ADB_LOG"
printf '\\n' >> "$ADB_LOG"
"""


def adb_calls(log):
    return [c.split("\0")[:-1] for c in log.read_text().split("\n") if c]


def deploy(tmp_path, args, env_extra=None):
    bindir = tmp_path / "bin"
    bindir.mkdir(exist_ok=True)
    adb = bindir / "adb"
    adb.write_text(FAKE_ADB)
    adb.chmod(0o755)
    log = tmp_path / "adb.log"
    env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
    env.update(PATH=f"{bindir}:{env['PATH']}", ADB_LOG=str(log), **(env_extra or {}))
    binary = tmp_path / "build/target/koto"
    binary.parent.mkdir(parents=True, exist_ok=True)
    binary.touch()
    r = subprocess.run([str(DEPLOY), *args], capture_output=True, text=True, env=env, cwd=tmp_path)
    return r, adb_calls(log) if log.exists() else []


def remote_command_of(calls):
    shell_calls = [c for c in calls if c[0] == "shell"]
    assert len(shell_calls) == 4  # kill old copy, kill script, kill player, run
    assert len(shell_calls[-1]) == 2  # one command string
    return shell_calls[-1][1]


def test_shquote_escapes_single_quotes():
    out = subprocess.run(
        ["bash", "-c", f". {LIB}; shquote \"it's a b\""], capture_output=True, text=True
    )
    assert out.stdout == "'it'\\''s a b'"


def test_stock_script_is_killed_before_the_player(tmp_path):
    r, calls = deploy(tmp_path, ["build/target/koto"])
    assert r.returncode == 0, r.stderr
    shells = [c[1] for c in calls if c[0] == "shell"]
    assert "iby_player.sh" in shells[0]
    assert "killall hiby_player" in shells[2]


def test_start_script_is_stopped_too(tmp_path):
    r, calls = deploy(tmp_path, ["build/target/koto"])
    assert r.returncode == 0, r.stderr
    shells = [c[1] for c in calls if c[0] == "shell"]
    assert "oto.sh" in shells[0] and "1player.sh" in shells[0] and "iby_player.sh" in shells[0]  # bracketed so grep skips itself
    assert "killall koto" in shells[2] and "killall r1player" in shells[2] and "killall hiby_player" in shells[2]


def test_running_copy_is_stopped_before_the_push(tmp_path):
    r, calls = deploy(tmp_path, ["build/target/koto"])
    assert r.returncode == 0, r.stderr
    verbs = [c[0] for c in calls]
    kill = next(i for i, c in enumerate(calls) if c[0] == "shell" and "killall 'koto'" in c[1])
    assert kill < verbs.index("push")
    assert "killall -9 'koto'" in calls[kill][1]


def test_start_scripts_are_stopped_before_any_player_is_killed(tmp_path):
    # r1player.sh would count the killed player as a crash and respawn it.
    r, calls = deploy(tmp_path, ["build/target/koto"])
    assert r.returncode == 0, r.stderr
    shells = [c[1] for c in calls if c[0] == "shell"]
    script = next(i for i, c in enumerate(shells) if "1player.sh" in c and "iby_player.sh" in c)
    first_kill = next(i for i, c in enumerate(shells) if "killall" in c)
    assert script < first_kill


def test_forwards_r1_variables_and_quotes_arguments(tmp_path):
    env = {"R1_PCM": "hw:1,0", "R1_KEYS": "/a b:/it's", "NOT_R1": "x"}
    args = ["/data/mnt/sd_0/Music/My Album", "it's", "", "$HOME;ls"]
    r, calls = deploy(tmp_path, ["build/target/koto", *args], env)
    assert r.returncode == 0, r.stderr
    cmd = remote_command_of(calls)
    assert "NOT_R1" not in cmd
    # Run the string with a real shell against a stand-in binary: the program
    # must see exactly the original variables and arguments.
    fake = tmp_path / "tmp"
    fake.mkdir()
    prog = fake / "koto"
    prog.write_text('#!/bin/sh\nprintf "%s\\0" "$R1_PCM" "$R1_KEYS" "$@"\n')
    prog.chmod(0o755)
    local = cmd.replace("/tmp/koto", str(prog)).replace("chmod +x", "true")
    out = subprocess.run(["sh", "-c", local], capture_output=True, text=True, env={"PATH": os.environ["PATH"]})
    assert out.returncode == 0, out.stderr
    assert out.stdout.split("\0")[:-1] == ["hw:1,0", "/a b:/it's", *args]


def test_restore_reboots_only(tmp_path):
    r, calls = deploy(tmp_path, ["--restore"])
    assert r.returncode == 0
    assert [c[0] for c in calls] == ["wait-for-device", "shell"]
    assert calls[1] == ["shell", "reboot"]


def test_detach_runs_in_the_background_with_the_log(tmp_path):
    env = {"R1_PCM": "hw:1,0", "R1_FAKE": "a b"}
    r, calls = deploy(tmp_path, ["--detach", "build/target/koto", "it's"], env)
    assert r.returncode == 0, r.stderr
    assert "push" in [c[0] for c in calls]
    cmd = remote_command_of(calls)
    assert "setsid nohup" in cmd
    assert "/data/koto/koto.log" in cmd
    # The shell must start from / (not a directory that goes away), keep the
    # program's stdin off the shell, outlive the start by a moment, and check it.
    assert "cd /" in cmd and "< /dev/null &" in cmd
    assert "sleep 2" in cmd and "pidof 'koto'" in cmd
    assert cmd.index("& }") < cmd.index("sleep 2") < cmd.index("pidof")
    # Run with a real shell against a stand-in binary: it gets the variables and
    # arguments, writes to the log, and the shell returns without waiting.
    fake = tmp_path / "tmp"
    fake.mkdir()
    prog = fake / "koto"
    prog.write_text('#!/bin/sh\nsleep 1\nprintf "%s|" "$R1_PCM" "$R1_FAKE" "$@"\n')
    prog.chmod(0o755)
    logdir = tmp_path / "data"
    local = (cmd.replace("/tmp/koto", str(prog)).replace("/data/r1player", str(tmp_path / "old"))
             .replace("/data/koto", str(logdir))
             .replace("chmod +x", "true").replace("sleep 2", "sleep 0.3")
             .replace("pidof 'koto'", "pgrep -x koto"))  # a script's pid, not a binary's
    t0 = time.monotonic()
    out = subprocess.run(["sh", "-c", local], capture_output=True, text=True, env={"PATH": os.environ["PATH"]})
    assert out.returncode == 0, out.stderr
    assert time.monotonic() - t0 < 0.9, "the shell waited for the program"
    assert "koto running" in out.stdout, out.stdout
    log = logdir / "koto.log"
    for _ in range(50):
        if log.exists() and log.read_text().endswith("it's|"):
            break
        time.sleep(0.1)
    assert log.read_text() == "hw:1,0|a b|it's|"


def test_detach_needs_a_binary(tmp_path):
    r, calls = deploy(tmp_path, ["--detach"])
    assert r.returncode == 2
    assert "push" not in [c[0] for c in calls]


def test_detach_moves_the_old_folder_before_making_the_new(tmp_path):
    # The rename from r1player: a trial on an R1 not yet updated must find the saved state, so the
    # move comes before the mkdir that would otherwise stand in its way.
    r, calls = deploy(tmp_path, ["--detach", "build/target/koto"])
    assert r.returncode == 0, r.stderr
    cmd = remote_command_of(calls)
    assert cmd.index("mv /data/r1player /data/koto") < cmd.index("mkdir -p /data/koto")
    old, new = tmp_path / "data" / "r1player", tmp_path / "data" / "koto"
    old.mkdir(parents=True)
    (old / "settings.ini").write_text("kept\n")
    move = cmd[:cmd.index("mkdir -p /data/koto")] + "mkdir -p /data/koto"
    move = move.replace("/data/r1player", str(old)).replace("/data/koto", str(new)).replace("chmod +x", "true")
    out = subprocess.run(["sh", "-c", move], capture_output=True, text=True, env={"PATH": os.environ["PATH"]})
    assert out.returncode == 0, out.stderr
    assert (new / "settings.ini").read_text() == "kept\n"
    assert old.is_symlink() and os.readlink(old) == "koto"


@pytest.mark.parametrize("args", [["build/target/kotoo"], ["--detach", "build/target/kotoo"]])
def test_a_missing_binary_stops_nothing_on_the_device(tmp_path, args):
    r, calls = deploy(tmp_path, args)
    assert r.returncode == 2
    assert "no such file: build/target/kotoo" in r.stderr
    assert calls == []
