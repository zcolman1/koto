#!/usr/bin/env python3
"""Standardized on-device performance benchmark runner for koto (HiBy R1).

Usage:
    tools/perf/bench.py <outdir> [options]

Examples:
    # Default realistic session, quiet vs lossless FLAC, 2 cold rounds each:
    tools/perf/bench.py build/perf/baseline

    # Quick smoke check (1 round, ~32 s per mode):
    tools/perf/bench.py build/perf/smoke --scenario quick --rounds 1

    # Heavy profile (full-screen Control Panel, hero morph, night tint, 10-band EQ):
    tools/perf/bench.py build/perf/heavy --profile heavy --modes flac,flac-eq

    # Compare two runs:
    tools/perf/compare.py build/perf/baseline build/perf/candidate

What makes runs standardized:
  1. Isolated R1_STATE_DIR (/tmp/koto-perf-state) with pinned settings.ini and a
     pre-populated multi-album FLAC queue (volume=0 muted DAC, repeat=1), and one
     saved equalizer setting, so the Control Panel's tile switches it. Never
     modifies /data/koto or the user's real settings/queue.
  2. Deterministic 60-album A-Z corpus cached at /data/mnt/sd_0/.koto-perf/
     (ignored by normal koto library scans; optional --library card).
  3. Fresh r1player process per round/mode so every run starts from identical
     cold cover/SQLite caches, with tmpfs per-run log (no flash-write jitter).
  4. Waits for the startup auto-scan to finish before sending any touches.
  5. Auto-detects touch driver rate (92 Hz patched vs 46 Hz stock) and pins
     r1touch's PRNG seed (R1_TOUCH_SEED) for repeatable tap phase distribution.
  6. Records full environment metadata (meta.json) and structured results
     (summary.json) for reproducible cross-commit comparisons.
  7. Checks koto's log for what the walk had to do (the scenario's `#@ log` lines)
     and ends with an error if it left its path: its numbers are of other pages.

However it ends, /tmp is cleared on the R1 and koto started again (--no-restore: not).
"""
import argparse
import hashlib
import json
import os
import shlex
import signal
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Dict, List

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))

import corpus  # noqa: E402
import framestats  # noqa: E402
import scenarios  # noqa: E402

REMOTE_STATE = "/tmp/koto-perf-state"
REMOTE_LOG = "/tmp/koto-perf.log"
REMOTE_MARKS = "/tmp/koto-perf-marks.txt"
REMOTE_SCENARIO = "/tmp/koto-perf-scenario.txt"
REMOTE_PLAY = "/tmp/koto-perf-play.txt"
REMOTE_PROF = "/tmp/koto-perf.prof"
REMOTE_BIN = "/tmp/r1player"
REMOTE_TOUCH = "/tmp/r1touch"

# Same 10-filter parametric EQ used in tools/bench/dsp_bench.c.
TEN_BAND_EQ = (
    "eq=custom "
    "peq=1:ls:80:4.0:0.71;1:peak:160:-3.0:4.00;1:peak:320:2.0:2.00;"
    "1:peak:640:-2.0:8.00;1:peak:1250:3.0:1.41;1:peak:2500:-4.0:6.00;"
    "1:peak:5000:2.5:3.00;1:peak:8000:-3.0:8.00;1:peak:12000:2.0:2.00;1:hs:10000:3.0:0.71"
)

# A saved setting (src/app/eqstore.c) with the same filters, off at the start. Without one the Control Panel's
# Equalizer tile opens the Equalizer page instead of switching, and the walk never comes back from it.
EQ_FILE = "name=Benchmark\nkind=parametric\npeq=" + TEN_BAND_EQ.split("peq=", 1)[1] + "\n"

# Stock cst8xx_touch.ko md5 prefixes: half the patched driver's report rate (docs/device-notes.md).
STOCK_TOUCH_MD5 = ("9ac0d319", "5925e643")  # firmware 1.6, 2.0

BASE_SETTINGS: Dict[str, str] = {
    "setup.done": "1",
    "ui.lang": "en",
    "display.timeout": "0",
    "display.brightness": "50",
    "power.standby": "0",
    "power.indicator_lights": "0",
    "wifi.on": "0",
    "bt.on": "0",
    "audio.require_output": "0",
    "audio.replaygain": "off",
    "nav.page_slide": "1",
    "nav.swipe_back": "1",
    "nav.swipe_forward": "1",
    "ui.np_open": "mini",
    "albums.view": "grid",
    "albums.flow": "0",
    "albums.sort": "title",
    "albums.favourites": "0",
    "albums.azstrip_autohide": "1",
    "tracks.sort": "title",
    "tracks.favourites": "0",
    "lock.on": "0",
    "ui.np_on_play": "0",
    "ui.volume_size": "50",
    "cpanel.bg": "blur",
    "cpanel.slider": "line",
    "cpanel.volume": "1",
    "cpanel.rows": "2",
    "cpanel.tiles_order": "dark,night,eq,shuffle,repeat,bt,wifi,sleep",
    "cpanel.widgets": "listening,upnext",
    "eq.on": "0",
    "eq.active": "1",
    "night.on": "0",
    "night.schedule": "off",
}

PROFILES: Dict[str, Dict[str, str]] = {
    "default": {
        "display.appearance": "dark",
        "ui.np": "blur",
        "ui.np_open": "mini",
        "ui.mini": "same",
        "np.blur.strength": "75",
        "np.blur.softness": "3",
        "np.blur.sat": "150",
        "np.reflection": "1",
        "np.refl.floor": "0",
        "np.refl.strength": "50",
        "np.refl.fade": "150",
        "np.refl.reach": "100",
        "nav.hero_morph": "0",
        "ui.pages": "blur",
        "ui.pages_reach": "page",
        "cpanel.full": "0",
    },
    "swipe": {
        "display.appearance": "dark",
        "ui.np": "blur",
        "ui.np_open": "swipe",
        "ui.mini": "same",
        "np.blur.strength": "75",
        "np.blur.softness": "3",
        "np.blur.sat": "150",
        "np.reflection": "1",
        "np.refl.floor": "0",
        "np.refl.strength": "50",
        "np.refl.fade": "150",
        "np.refl.reach": "100",
        "nav.hero_morph": "0",
        "ui.pages": "blur",
        "ui.pages_reach": "page",
        "cpanel.full": "0",
    },
    "light": {
        "display.appearance": "light",
        "ui.np": "blur",
        "ui.mini": "same",
        "np.blur.strength": "75",
        "np.blur.softness": "3",
        "np.blur.sat": "150",
        "np.reflection": "1",
        "np.refl.floor": "0",
        "np.refl.strength": "50",
        "np.refl.fade": "150",
        "np.refl.reach": "100",
        "nav.hero_morph": "0",
        "ui.pages": "blur",
        "ui.pages_reach": "page",
        "cpanel.full": "0",
    },
    "heavy": {
        "display.appearance": "dark",
        "ui.np": "blur",
        "ui.mini": "same",
        "np.blur.strength": "75",
        "np.blur.softness": "3",
        "np.blur.sat": "150",
        "np.reflection": "1",
        "np.refl.floor": "0",
        "np.refl.strength": "50",
        "np.refl.fade": "150",
        "np.refl.reach": "100",
        "nav.hero_morph": "1",
        "ui.pages": "blur",
        "ui.pages_reach": "page",
        "cpanel.full": "1",
        "cpanel.bg": "blur",
        "cpanel.slider": "bar",
        "cpanel.rows": "1",
        "cpanel.widgets": "recent,most,listening,upnext",
        "night.on": "1",
        "night.warmth": "50",
    },
    "stress": {
        "display.appearance": "dark",
        "ui.np": "blur",
        "ui.np_open": "mini",
        "ui.mini": "same",
        "np.blur.strength": "75",
        "np.blur.softness": "3",
        "np.blur.sat": "150",
        "np.reflection": "1",
        "np.refl.floor": "0",
        "np.refl.strength": "50",
        "np.refl.fade": "150",
        "np.refl.reach": "100",
        "nav.hero_morph": "1",
        "ui.pages": "blur",
        "ui.pages_reach": "page",
        "albums.azstrip_autohide": "0",
        "cpanel.full": "1",
        "cpanel.bg": "blur",
        "cpanel.slider": "bar",
        "cpanel.volume": "1",
        "cpanel.rows": "1",
        "cpanel.widgets": "recent,most,listening,upnext",
        "night.on": "1",
        "night.warmth": "50",
    },
    "stress-swipe": {
        "display.appearance": "dark",
        "ui.np": "blur",
        "ui.np_open": "swipe",
        "ui.mini": "same",
        "np.blur.strength": "75",
        "np.blur.softness": "3",
        "np.blur.sat": "150",
        "np.reflection": "1",
        "np.refl.floor": "0",
        "np.refl.strength": "50",
        "np.refl.fade": "150",
        "np.refl.reach": "100",
        "nav.hero_morph": "1",
        "ui.pages": "blur",
        "ui.pages_reach": "page",
        "albums.azstrip_autohide": "0",
        "cpanel.full": "1",
        "cpanel.bg": "blur",
        "cpanel.slider": "bar",
        "cpanel.volume": "1",
        "cpanel.rows": "1",
        "cpanel.widgets": "recent,most,listening,upnext",
        "night.on": "1",
        "night.warmth": "50",
    },
    "plain": {
        "display.appearance": "dark",
        "ui.np": "plain",
        "ui.mini": "plain",
        "np.reflection": "0",
        "nav.hero_morph": "0",
        "ui.pages": "gradient",
        "ui.pages_reach": "header",
        "cpanel.full": "0",
        "cpanel.bg": "plain",
    },
}

VALID_MODES = ("quiet", "flac", "flac-eq")


def merged_settings(profile: str) -> Dict[str, str]:
    if profile not in PROFILES:
        raise ValueError(f"unknown profile {profile!r}; choose from {', '.join(PROFILES)}")
    merged = dict(BASE_SETTINGS)
    merged.update(PROFILES[profile])
    return merged


def render_settings(profile: str) -> str:
    merged = merged_settings(profile)
    return "".join(f"{k}={merged[k]}\n" for k in sorted(merged))


def state_files(profile: str, music_root: str, queue_paths: List[str]) -> Dict[str, str]:
    """What R1_STATE_DIR holds at a run's start, by relative path."""
    files = {"settings.ini": render_settings(profile), "eq/1.eq": EQ_FILE}
    if queue_paths:
        files["state"] = render_state(music_root, queue_paths)
    return files


def render_state(music_root: str, rel_paths: List[str], volume: int = 0) -> str:
    abs_paths = [f"{music_root.rstrip('/')}/{p.lstrip('/')}" for p in rel_paths]
    lines = [
        "r1player-state 1",
        f"folder={music_root}",
        "origin=Benchmark",
        "index=0",
        "position_ms=0",
        "shuffle=0",
        "seed=1",
        "shuffle_first=0",
        "repeat=1",
        f"volume={volume}",
        f"count={len(abs_paths)}",
    ]
    for p in abs_paths:
        lines.append(f"path={p}")
    lines.append("end")
    return "\n".join(lines) + "\n"


def build_scenario_text(name_or_path: str, profile: str) -> tuple:
    """Returns (scenario_name, scenario_text). Built-ins adapt to the profile; files are read verbatim."""
    if name_or_path in scenarios.BUILTIN_SCENARIOS:
        return name_or_path, scenarios.BUILTIN_SCENARIOS[name_or_path](merged_settings(profile))
    p = Path(name_or_path)
    if p.is_file():
        return p.stem, p.read_text()
    cand = HERE / "scenarios" / f"{name_or_path}.txt"
    if cand.is_file():
        return cand.stem, cand.read_text()
    raise SystemExit(
        f"bench: scenario not found: {name_or_path} "
        f"(built-ins: {', '.join(scenarios.BUILTIN_SCENARIOS)}; checked {p} and {cand})"
    )


def _adb(*args, check=True, timeout=180) -> subprocess.CompletedProcess:
    r = subprocess.run(["adb", *[str(a) for a in args]], capture_output=True, text=True, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError(f"adb {args} failed ({r.returncode}): {r.stdout}{r.stderr}")
    return r


def _adb_shell(cmd: str, check=True, timeout=180) -> str:
    return _adb("shell", cmd, check=check, timeout=timeout).stdout.replace("\r\n", "\n")


def _file_sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _text_sha256(text: str) -> str:
    return hashlib.sha256(text.encode()).hexdigest()


def _git_head() -> str:
    try:
        r = subprocess.run(
            ["git", "-C", str(REPO), "describe", "--always", "--dirty"],
            capture_output=True, text=True, check=True,
        )
        return r.stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def _stop_players():
    # Stop start scripts first (koto.sh restarts the player; hiby_player.sh reboots on exit).
    _adb_shell(
        'for p in $(ps | grep -E "[k]oto.sh|[r]1player.sh|[h]iby_player.sh" | awk "{print \\$1}"); do kill $p 2>/dev/null; done'
    )
    _adb_shell(
        "killall r1player koto hiby_player 2>/dev/null; "
        "i=0; while [ $i -lt 5 ] && pidof r1player koto hiby_player >/dev/null; do sleep 1; i=$((i+1)); done; "
        "killall -9 r1player koto hiby_player 2>/dev/null; true"
    )


def _restore_koto():
    has_sh = _adb_shell("[ -x /usr/bin/koto.sh ] && echo YES || echo NO").strip()
    if has_sh == "YES":
        _adb_shell("setsid nohup /usr/bin/koto.sh >/dev/null 2>&1 </dev/null & sleep 1")


def _detect_device_info() -> dict:
    driver_md5 = _adb_shell("md5sum /module_driver/cst8xx_touch.ko 2>/dev/null | awk '{print $1}'").strip()
    kernel = _adb_shell("uname -r").strip()
    bat_cap = _adb_shell("cat /sys/class/power_supply/battery/capacity 2>/dev/null || echo -1").strip()
    bat_mv = _adb_shell("cat /sys/class/power_supply/battery/voltage_now 2>/dev/null || echo -1").strip()
    usb_on = _adb_shell("cat /sys/class/power_supply/usb/online 2>/dev/null || echo -1").strip()
    headset = _adb_shell("cat /sys/class/switch/headset/state 2>/dev/null || echo -1").strip()
    return {
        "touch_driver_md5": driver_md5,
        "kernel": kernel,
        "battery_pct": bat_cap,
        "battery_mv": bat_mv,
        "usb_online": usb_on,
        "headset_plugged": headset,
    }


def _discover_card_queue() -> List[str]:
    """Picks up to 6 tracks from the live SD card library for --library card mode."""
    out = _adb_shell(
        "find /data/mnt/sd_0 -maxdepth 4 -type f "
        "\\( -name '*.flac' -o -name '*.mp3' -o -name '*.m4a' -o -name '*.ogg' -o -name '*.opus' \\) "
        "! -path '/data/mnt/sd_0/.*' 2>/dev/null | head -n 6"
    )
    paths = [line.strip() for line in out.splitlines() if line.strip()]
    prefix = "/data/mnt/sd_0/"
    return [p[len(prefix):] if p.startswith(prefix) else p for p in paths]


def _sample_memory() -> dict:
    """Reads live VmRSS/VmHWM of /tmp/r1player and system MemAvailable/MemFree on the R1."""
    out = _adb_shell(
        "p=$(pidof r1player | awk '{print $1}'); "
        "if [ -n \"$p\" ]; then grep -E '^(VmRSS|VmHWM):' /proc/$p/status 2>/dev/null; fi; "
        "grep -E '^(MemAvailable|MemFree):' /proc/meminfo 2>/dev/null || true",
        check=False,
    )
    mem = {"vm_rss_kb": 0, "vm_hwm_kb": 0, "mem_avail_kb": 0, "mem_free_kb": 0}
    mapping = {
        "VmRSS:": "vm_rss_kb",
        "VmHWM:": "vm_hwm_kb",
        "MemAvailable:": "mem_avail_kb",
        "MemFree:": "mem_free_kb",
    }
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] in mapping:
            try:
                mem[mapping[parts[0]]] = int(parts[1])
            except ValueError:
                pass
    return mem


def _start_instance(env_vars: Dict[str, str], files: Dict[str, str], work_dir: Path):
    """Starts a fresh isolated /tmp/r1player instance and waits for startup settle."""
    _stop_players()
    _adb_shell(f"rm -rf {REMOTE_STATE} {REMOTE_LOG} {REMOTE_PROF} && mkdir -p {REMOTE_STATE}/eq")

    local = work_dir / "_push"
    for rel, text in files.items():
        local.write_text(text)
        _adb("push", local, f"{REMOTE_STATE}/{rel}")
    local.unlink(missing_ok=True)

    env_prefix = " ".join(f"{k}={shlex.quote(v)}" for k, v in sorted(env_vars.items()))
    launch = (
        f"cd / && {{ {env_prefix} setsid nohup {REMOTE_BIN} > {REMOTE_LOG} 2>&1 < /dev/null & }}; "
        f"sleep 1; pidof r1player >/dev/null && echo RUNNING || echo DEAD"
    )
    out = _adb_shell(launch).strip()
    if "RUNNING" not in out:
        log = _adb_shell(f"cat {REMOTE_LOG} 2>/dev/null || true")
        raise RuntimeError(f"r1player failed to start:\n{log}")

    wait_scan = env_vars.get("R1_NO_AUTOSCAN") != "1"
    deadline = time.monotonic() + 45.0
    saw_framelog = False
    while time.monotonic() < deadline:
        tail = _adb_shell(
            f"grep -E 'framelog: t0|library: scan |library: no card' {REMOTE_LOG} 2>/dev/null || true"
        )
        if "framelog: t0" in tail:
            saw_framelog = True
            if not wait_scan:
                time.sleep(1.5)  # let minibar cover bake & fl_flush settle
                return
        if saw_framelog and ("library: scan " in tail or "library: no card" in tail):
            time.sleep(1.0)
            return
        time.sleep(0.5)

    if not saw_framelog:
        log = _adb_shell(f"tail -n 40 {REMOTE_LOG} 2>/dev/null || true")
        raise RuntimeError(f"timed out waiting for framelog: t0:\n{log}")
    print("bench: warning: startup scan did not finish within 45 s", file=sys.stderr, flush=True)


def _run_one(
    mode: str,
    round_idx: int,
    out_dir: Path,
    base_env: Dict[str, str],
    files: Dict[str, str],
    scenario_txt: str,
    touch_report_us: int,
    seed: int,
    profile_cpu: bool,
) -> dict:
    env = dict(base_env)
    if mode == "flac-eq":
        env["R1_DSP"] = TEN_BAND_EQ
    if profile_cpu:
        env["R1_PROFILE"] = REMOTE_PROF

    print(f"  [{mode} r{round_idx}] starting fresh r1player ...", flush=True)
    _start_instance(env, files, out_dir)

    touch_env = f"R1_TOUCH_REPORT_US={touch_report_us} R1_TOUCH_SEED={seed}"
    if mode in ("flac", "flac-eq"):
        _adb_shell(f"{touch_env} {REMOTE_TOUCH} {REMOTE_PLAY}")

    print(f"  [{mode} r{round_idx}] running scenario ...", flush=True)
    _adb_shell(f"{touch_env} {REMOTE_TOUCH} {REMOTE_SCENARIO} > {REMOTE_MARKS}", timeout=300)

    if profile_cpu:
        _adb_shell("killall -USR2 r1player 2>/dev/null; sleep 1")

    # Wait >400 ms so fl_flush writes buffered framelog lines, sample live RAM, then SIGTERM.
    time.sleep(1.0)
    mem = _sample_memory()
    _stop_players()

    log_local = out_dir / f"log-{mode}-r{round_idx}.txt"
    marks_local = out_dir / f"marks-{mode}-r{round_idx}.txt"
    _adb("pull", REMOTE_LOG, log_local)
    _adb("pull", REMOTE_MARKS, marks_local)
    if profile_cpu:
        prof_local = out_dir / f"prof-{mode}-r{round_idx}.txt"
        _adb("pull", REMOTE_PROF, prof_local, check=False)

    stats = framestats.analyze(str(log_local), str(marks_local))
    stats["mem"] = mem
    stats["astray"] = scenarios.missing_log_lines(scenario_txt, log_local.read_text(errors="replace"))
    for rx in stats["astray"]:
        print(f"  [{mode} r{round_idx}] WARNING: koto never logged /{rx}/: the walk left its path", flush=True)
    stats_local = out_dir / f"stats-{mode}-r{round_idx}.json"
    stats_local.write_text(json.dumps(stats, indent=2) + "\n")
    return stats


def main():
    ap = argparse.ArgumentParser(description="Standardized on-device koto performance benchmark runner.")
    ap.add_argument("outdir", type=Path, help="output directory for logs, marks, meta.json, summary.json")
    ap.add_argument("--binary", type=Path, default=REPO / "build/target/r1player", help="target r1player binary")
    ap.add_argument("--host-binary", type=Path, default=REPO / "build/host/r1player", help="host r1player binary (for stress corpus)")
    ap.add_argument("--r1touch", type=Path, default=REPO / "build/target/r1touch", help="target r1touch binary")
    ap.add_argument("--scenario", default="session", help="scenario name (session, quick) or file path")
    ap.add_argument("--profile", choices=sorted(PROFILES), default="default", help="standardized settings profile")
    ap.add_argument("--modes", default="quiet,flac", help="comma-separated audio workloads: quiet,flac,flac-eq")
    ap.add_argument("--rounds", type=int, default=2, help="cold-start rounds per mode (default: 2)")
    ap.add_argument("--library", choices=["corpus", "stress", "card"], default=None,
                    help="library tier (default: stress when --profile stress, else corpus)")
    ap.add_argument("--corpus-cache", type=Path, default=None)
    ap.add_argument("--rebuild-corpus", action="store_true", help="force regenerate and rescan the benchmark corpus")
    ap.add_argument("--touch-us", type=int, default=None, help="override R1_TOUCH_REPORT_US (default: auto from driver)")
    ap.add_argument("--seed", type=int, default=42, help="base PRNG seed for r1touch tap phase jitter")
    ap.add_argument("--no-pace", action="store_true", help="set R1_NO_PACE=1 (for pacing A/B tests)")
    ap.add_argument("--profile-cpu", action="store_true", help="enable R1_PROFILE sampling profiler")
    ap.add_argument("--no-restore", action="store_true", help="do not restart /usr/bin/koto.sh after finishing")
    args = ap.parse_args()

    modes = [m.strip() for m in args.modes.split(",") if m.strip()]
    for m in modes:
        if m not in VALID_MODES:
            ap.error(f"unknown mode {m!r}; valid modes: {', '.join(VALID_MODES)}")
    if args.rounds < 1:
        ap.error("--rounds must be >= 1")

    for need, hint in ((args.binary, "make target"), (args.r1touch, "make build/target/r1touch")):
        if not need.is_file():
            raise SystemExit(f"bench: missing {need} (run `{hint}` first)")

    scenario_name, scenario_txt = build_scenario_text(args.scenario, args.profile)
    args.outdir.mkdir(parents=True, exist_ok=True)
    scenario_local = args.outdir / "scenario.txt"
    scenario_local.write_text(scenario_txt)

    print("bench: waiting for R1 over ADB ...", flush=True)
    _adb("wait-for-device")
    dev = _detect_device_info()

    if args.touch_us is not None:
        touch_us = args.touch_us
    elif dev["touch_driver_md5"].startswith(STOCK_TOUCH_MD5):
        touch_us = 21700
    else:
        touch_us = 10900

    library_mode = args.library or ("stress" if args.profile.startswith("stress") else "corpus")
    corpus_cache = args.corpus_cache or (
        REPO / ("build/perf-corpus-stress" if library_mode == "stress" else "build/perf-corpus")
    )

    per_mode_runs: Dict[str, List[dict]] = {m: [] for m in modes}
    # A stopped run (Ctrl-C, SIGTERM, a failed push) leaves the R1 as it was too.
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    try:
        # Ensure corpus is present & scanned (before stopping player, or right after).
        corpus_manifest = None
        if library_mode == "corpus":
            _stop_players()
            corpus_manifest = corpus.ensure_device_corpus(corpus_cache, args.binary, force=args.rebuild_corpus)
            lib_root = corpus.REMOTE_MUSIC
            lib_db = corpus.REMOTE_DB
            queue_paths = corpus_manifest["queue_paths"]
        elif library_mode == "stress":
            _stop_players()
            corpus_manifest = corpus.ensure_stress_corpus(corpus_cache, args.host_binary, force=args.rebuild_corpus)
            lib_root = corpus.STRESS_REMOTE_MUSIC
            lib_db = corpus.STRESS_REMOTE_DB
            queue_paths = corpus_manifest["queue_paths"]
        else:
            lib_root = "/data/mnt/sd_0"
            lib_db = None
            queue_paths = _discover_card_queue()
            if not queue_paths and any(m != "quiet" for m in modes):
                raise SystemExit("bench: no audio files found on /data/mnt/sd_0 for playback mode")

        files = state_files(args.profile, lib_root, queue_paths)
        settings_txt = files["settings.ini"]

        # Push binaries & touch scripts once.
        _stop_players()
        _adb("push", args.binary, REMOTE_BIN)
        _adb("push", args.r1touch, REMOTE_TOUCH)
        _adb("push", scenario_local, REMOTE_SCENARIO)
        play_local = args.outdir / "_play.txt"
        play_local.write_text("key 164\nsleep 2500\n")
        _adb("push", play_local, REMOTE_PLAY)
        _adb_shell(f"chmod +x {REMOTE_BIN} {REMOTE_TOUCH}")

        bin_md5 = _adb_shell(f"md5sum {REMOTE_BIN} | awk '{{print $1}}'").strip()
        touch_md5 = _adb_shell(f"md5sum {REMOTE_TOUCH} | awk '{{print $1}}'").strip()

        base_env: Dict[str, str] = {
            "R1_FRAMELOG": "1",
            "R1_STATE_DIR": REMOTE_STATE,
            "R1_NO_REEXEC": "1",
            "R1_NO_AUTOSCAN": "1",
        }
        if library_mode in ("corpus", "stress"):
            base_env["R1_LIBRARY_ROOT"] = lib_root
            base_env["R1_LIBRARY_DB"] = lib_db
        if args.no_pace:
            base_env["R1_NO_PACE"] = "1"

        meta = {
            "timestamp_utc": datetime.now(timezone.utc).isoformat(),
            "git_head": _git_head(),
            "binary_md5": bin_md5,
            "r1touch_md5": touch_md5,
            "profile": args.profile,
            "settings_sha256": _text_sha256(settings_txt + files["eq/1.eq"]),
            "scenario": scenario_name,
            "scenario_sha256": _text_sha256(scenario_txt),
            "modes": modes,
            "rounds": args.rounds,
            "library_mode": library_mode,
            "corpus_hash": corpus_manifest["hash"] if corpus_manifest else None,
            "corpus_albums": corpus_manifest["albums"] if corpus_manifest else None,
            "corpus_tracks": corpus_manifest["tracks"] if corpus_manifest else None,
            "touch_report_us": touch_us,
            "touch_seed_base": args.seed,
            "no_pace": args.no_pace,
            **dev,
        }
        (args.outdir / "meta.json").write_text(json.dumps(meta, indent=2) + "\n")
        (args.outdir / "settings.ini").write_text(settings_txt)

        # Interleave modes across rounds (quiet, flac, quiet, flac) so battery/thermal drift affects both evenly.
        for r in range(1, args.rounds + 1):
            for mode in modes:
                seed = args.seed + (r - 1) * 100
                st = _run_one(
                    mode=mode,
                    round_idx=r,
                    out_dir=args.outdir,
                    base_env=base_env,
                    files=files,
                    scenario_txt=scenario_txt,
                    touch_report_us=touch_us,
                    seed=seed,
                    profile_cpu=args.profile_cpu,
                )
                per_mode_runs[mode].append(st)
    finally:
        _stop_players()
        _adb_shell(f"rm -rf {REMOTE_STATE} {REMOTE_LOG} {REMOTE_MARKS} {REMOTE_SCENARIO} {REMOTE_PLAY} {REMOTE_PROF} "
                   f"{REMOTE_BIN} {REMOTE_TOUCH}", check=False)  # /tmp is RAM: the binaries alone take 4.6 MB
        for tmp in ("_push", "_play.txt"):
            (args.outdir / tmp).unlink(missing_ok=True)
        if not args.no_restore:
            print("bench: restoring /usr/bin/koto.sh ...", flush=True)
            _restore_koto()

    summary = {
        "meta": meta,
        "modes": {m: framestats.aggregate_runs(per_mode_runs[m]) for m in modes},
    }
    (args.outdir / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")

    print("\n=== Benchmark Summary (median across rounds) ===")
    print(f"profile={args.profile}  scenario={scenario_name}  library={library_mode}  touch={touch_us}us  rounds={args.rounds}")
    for m in modes:
        agg = summary["modes"][m]
        print(f"\n-- mode: {m} (measured touch {agg['touch_hz_med']:.1f} Hz) --")
        for seg in agg["order"]:
            print(framestats.format_row(m, seg, agg["segments"][seg]))
        print(framestats.format_row(m, "ALL", agg["overall"]))
        act_line = framestats.format_actions(agg.get("actions", {}))
        if act_line:
            print(f"  {act_line}")
        mem = agg.get("mem", {})
        if mem.get("vm_rss_kb"):
            print(
                f"  memory: VmRSS {mem['vm_rss_kb'] / 1024:.1f} MiB, "
                f"VmHWM {mem['vm_hwm_kb'] / 1024:.1f} MiB, "
                f"MemAvail {mem['mem_avail_kb'] / 1024:.1f} MiB"
            )
    print(f"\nSaved to {args.outdir}")
    if any(st["astray"] for runs in per_mode_runs.values() for st in runs):
        raise SystemExit("bench: the walk left its path (see the warnings): these numbers are of other pages. "
                         "Find where with tests/host/check_perf_walk.py --shots <dir>")


if __name__ == "__main__":
    main()
