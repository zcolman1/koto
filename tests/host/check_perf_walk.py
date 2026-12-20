#!/usr/bin/env python3
"""The benchmark's walk (tools/perf/scenarios.py) goes where it says: each built-in scenario is replayed on the PC
under the settings, queue and library that bench.py gives the R1, and every `#@` line of it must hold. One tap that
opens another page sends the rest of the walk astray, and the benchmark then measures the wrong pages without a word.

    tests/host/check_perf_walk.py [--all] [--shots]    (--all: every profile; --shots: a picture after each step)

Nothing is timed here, so the walks run side by side. The touches' paths are r1touch's; their speed curves are not,
so a thrown list may stop some rows away from where it does on the R1.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools/perf"))
import bench  # noqa: E402
import corpus  # noqa: E402
import scenarios  # noqa: E402

BIN = REPO / "build/host/r1player"
KEYS = {"163": "next", "165": "prev", "114": "voldown", "115": "volup"}
# One profile for each layout the walk adapts to; the others share one of these.
LAYOUTS = ["default", "swipe", "stress", "stress-swipe"]


def verify_script(text, shots):
    """The scenario in R1_VERIFY's commands: (the script, its page and sheet expectations in order)."""
    out, wants, n, last = ["pageslide start", "wait 1500"], [], 0, ""
    for raw in text.splitlines():
        if raw.startswith("#@ log "):
            continue
        if raw.startswith("#@ "):
            kind, rest = raw[3:].split(None, 1)
            if kind == "page":
                depth, label = rest.split(None, 1)
                wants.append((kind, int(depth), label, last))
                out += ["depth", "dumpg"]
            elif kind == "sheet":
                wants.append((kind, 0, rest, last))
                out += [f"reveal {rest}"]
            else:
                raise SystemExit(f"check_perf_walk: unknown expectation: {raw}")
            continue
        line = raw.split("#", 1)[0].strip()
        if not line or line.startswith("mark "):
            last = line or last
            continue
        cmd, *a = line.split()
        if cmd == "sleep":
            out.append(f"wait {a[0]}")
            if shots:
                n += 1
                out.append(f"shot {shots}/{n:03}.png")
            continue
        last = line
        if cmd == "tap":
            out.append(line)
        elif cmd in ("drag", "flick", "sdrag", "sflick"):
            out.append("drag " + " ".join(a))
        elif cmd == "hold":
            out.append(f"{line} {shots or '/dev/shm'}/perf-walk-hold-{os.getpid()}.png")
        elif cmd == "key":
            out += [f"key {KEYS[a[0]]} down", "wait 60", f"key {KEYS[a[0]]} up"]
        else:
            raise SystemExit(f"check_perf_walk: cannot replay {line!r}")
    return "\n".join([*out, "quit"]) + "\n", wants


def replies(out):
    """What koto answered, in order: ("page", depth, labels) and ("sheet", found)."""
    got, depth, labels = [], 0, []
    for line in out.splitlines():
        if m := re.match(r"depth: (\d+)$", line):
            depth, labels = int(m[1]), []
        elif line == "dumpg: end":
            got.append(("page", depth, labels))
        elif m := re.match(r"dumpg: -?\d+ -?\d+ \d+ \d+ (.*)$", line):
            labels.append(m[1])
        elif m := re.match(r"reveal: (.*)$", line):
            got.append(("sheet", m[1] != "none"))
    return got


def walk(base, lib, name, profile, keep_shots):
    """Replays one scenario; returns what went wrong."""
    d = base / f"{name}-{profile}"
    # A library of its own: koto writes its plays and looks beside it.
    shutil.copytree(lib, d / "lib")
    (d / "state").mkdir()
    shots = None
    if keep_shots:
        shots = d / "shots"
        shots.mkdir()
    queue = corpus._stress_queue_rel_paths() if profile.startswith("stress") else corpus.queue_rel_paths()
    for rel, text in bench.state_files(profile, str(d / "lib/music"), queue).items():
        (d / "state" / rel).parent.mkdir(exist_ok=True)
        (d / "state" / rel).write_text(text)
    text = bench.build_scenario_text(name, profile)[1]
    script, wants = verify_script(text, shots)
    (d / "verify.txt").write_text(script)
    env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
    env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1", R1_NO_AUTOSCAN="1",
               R1_WIFI_FAKE="1", R1_STATE_DIR=str(d / "state"), R1_LIBRARY_ROOT=str(d / "lib/music"),
               R1_LIBRARY_DB=str(d / "lib/library.db"), R1_VERIFY=str(d / "verify.txt"))
    r = subprocess.run([str(BIN)], env=env, text=True, capture_output=True, timeout=400)
    out = r.stdout + r.stderr
    (d / "out.txt").write_text(out)
    bad = [] if r.returncode == 0 else [f"koto ended with {r.returncode}"]
    got = replies(r.stdout)
    if len(got) != len(wants):
        bad.append(f"{len(got)} answers to {len(wants)} questions")
    for (kind, depth, label, last), g in zip(wants, got):
        if kind != g[0]:
            bad.append(f"after {last!r}: a {g[0]} answer to a {kind} question")
        elif kind == "sheet" and not g[1]:
            bad.append(f"after {last!r}: no sheet with {label!r}")
        elif kind == "page" and (g[1] != depth or label not in g[2]):
            bad.append(f"after {last!r}: wanted {label!r} at depth {depth}, at depth {g[1]}: "
                       f"{[t for t in g[2] if len(t) > 1][:8]}")
    bad += [f"never logged: {rx}" for rx in scenarios.missing_log_lines(text, out)]
    return len(wants) + len(scenarios.log_expectations(text)), bad


def libraries(base):
    """The two benchmark libraries as the R1 gets them, unpacked from what bench.py sends."""
    plain, stress = base / "plain", base / "stress"
    cache = REPO / "build/perf-corpus"
    corpus.build_local_corpus(cache)
    corpus.build_stress_corpus(REPO / "build/perf-corpus-stress", BIN)
    for d, tar in ((plain, cache / "corpus.tar"), (stress, REPO / "build/perf-corpus-stress/stress.tar")):
        d.mkdir()
        with tarfile.open(tar) as tf:
            tf.extractall(d, filter="data")
    env = dict({k: v for k, v in os.environ.items() if not k.startswith("R1_")}, SDL_VIDEODRIVER="dummy",
               R1_LIBRARY_ROOT=str(plain / "music"), R1_LIBRARY_DB=str(plain / "library.db"))
    r = subprocess.run([str(BIN), "--scan"], env=env, text=True, capture_output=True, timeout=180)
    assert r.returncode == 0 and "scan:" in r.stdout, f"the scan failed:\n{r.stdout}{r.stderr}"
    return plain, stress


def main():
    ap = argparse.ArgumentParser(description="Replay the benchmark's walk on the PC and check where it goes.")
    ap.add_argument("--all", action="store_true", help="every profile, not one per layout")
    ap.add_argument("--shots", type=Path, help="keep each walk's pictures and log in this directory")
    args = ap.parse_args()
    if args.shots:
        args.shots = args.shots.resolve()
        args.shots.mkdir(parents=True, exist_ok=True)
    jobs = [(n, p) for n in scenarios.BUILTIN_SCENARIOS for p in (sorted(bench.PROFILES) if args.all else LAYOUTS)]
    failed = 0
    with tempfile.TemporaryDirectory(prefix="perf-walk-", dir=args.shots) as tmp:
        base = Path(tmp)
        plain, stress = libraries(base)
        with ThreadPoolExecutor(min(len(jobs), os.cpu_count() or 4)) as ex:
            runs = [(n, p, ex.submit(walk, args.shots or base, stress if p.startswith("stress") else plain, n, p,
                                     bool(args.shots))) for n, p in jobs]
            for n, p, run in runs:
                total, bad = run.result()
                failed += bool(bad)
                print(f"{'FAIL' if bad else 'ok'}: {n}/{p}: {total} places" + "".join(f"\n    {b}" for b in bad), flush=True)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
