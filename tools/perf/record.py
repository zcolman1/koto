#!/usr/bin/env python3
"""Convert recorded touch reports (R1_FRAMELOG=1 `T` lines) into a replayable r1touch script.

Usage:
    # From an existing framelog file:
    tools/perf/record.py --from-log koto.log --out tools/perf/scenarios/my-session.txt

    # Or record live from the connected R1 (launches isolated koto with R1_FRAMELOG=1
    # on the benchmark corpus, lets you interact naturally, press Enter to stop & save):
    tools/perf/record.py --live --out tools/perf/scenarios/my-session.txt

The output uses r1touch's `p MS X Y`, `up MS`, and `sleep MS` commands so real finger
velocity profiles, wobble, and pauses replay verbatim through `tools/perf/bench.py --scenario <file>`.
"""
import argparse
import sys
from pathlib import Path
from typing import List, Tuple


def parse_t_lines(lines) -> List[Tuple[float, int, int, bool]]:
    """Returns list of (t_ms, x, y, pressed) from R1_FRAMELOG `T` lines."""
    out: List[Tuple[float, int, int, bool]] = []
    for line in lines:
        parts = line.split()
        if len(parts) == 5 and parts[0] == "T":
            try:
                out.append((float(parts[1]), int(parts[2]), int(parts[3]), parts[4] == "P"))
            except ValueError:
                continue
    return out


def touches_to_script(events: List[Tuple[float, int, int, bool]], min_sleep_ms: int = 50, max_sleep_ms: int = 5000) -> str:
    """Converts parsed T events into r1touch p/up/sleep commands."""
    out: List[str] = [
        "# Recorded real touch session (converted from R1_FRAMELOG=1 T lines).",
        "# Replay with: tools/perf/bench.py <outdir> --scenario <this-file>",
        "mark session",
    ]
    in_stroke = False
    stroke_t0 = 0.0
    last_lift_t = None

    for t_ms, x, y, pressed in events:
        if pressed:
            if not in_stroke:
                if last_lift_t is not None:
                    gap = int(round(t_ms - last_lift_t))
                    if gap >= min_sleep_ms:
                        out.append(f"sleep {min(gap, max_sleep_ms)}")
                in_stroke = True
                stroke_t0 = t_ms
                out.append(f"p 0.0 {x} {y}")
            else:
                dt = max(0.1, t_ms - stroke_t0)
                out.append(f"p {dt:.1f} {x} {y}")
        else:
            if in_stroke:
                dt = max(0.1, t_ms - stroke_t0)
                out.append(f"up {dt:.1f}")
                in_stroke = False
                last_lift_t = t_ms

    if in_stroke:
        out.append("up 60.0")
    out.append("sleep 800")
    out.append("mark end")
    return "\n".join(out) + "\n"


def record_live(out_path: Path, profile: str, binary: Path, library: str, corpus_cache: Path):
    here = Path(__file__).resolve().parent
    sys.path.insert(0, str(here))
    import bench  # noqa: E402
    import corpus  # noqa: E402

    bench._adb("wait-for-device")
    if library == "corpus":
        bench._stop_players()
        m = corpus.ensure_device_corpus(corpus_cache, binary, force=False)
        lib_root, lib_db, qpaths = corpus.REMOTE_MUSIC, corpus.REMOTE_DB, m["queue_paths"]
    else:
        lib_root, lib_db, qpaths = "/data/mnt/sd_0", None, bench._discover_card_queue()

    settings_txt = bench.render_settings(profile)
    state_txt = bench.render_state(lib_root, qpaths, volume=0) if qpaths else None

    bench._stop_players()
    bench._adb("push", binary, bench.REMOTE_BIN)
    bench._adb_shell(f"chmod +x {bench.REMOTE_BIN}")

    env = {"R1_FRAMELOG": "1", "R1_STATE_DIR": bench.REMOTE_STATE, "R1_NO_REEXEC": "1"}
    if library == "corpus":
        env["R1_LIBRARY_ROOT"] = lib_root
        env["R1_LIBRARY_DB"] = lib_db

    work = out_path.parent
    work.mkdir(parents=True, exist_ok=True)
    try:
        print("record: launching isolated koto on R1 ...", flush=True)
        bench._start_instance(env, settings_txt, state_txt, work)
        input("record: R1 is ready on Home. Perform your actions on the R1, then press Enter here to stop and save...")
        import time
        time.sleep(1.0)
        bench._stop_players()
        tmp_log = work / "_record_tmp.log"
        bench._adb("pull", bench.REMOTE_LOG, tmp_log)
        events = parse_t_lines(tmp_log.read_text(errors="replace").splitlines())
        tmp_log.unlink(missing_ok=True)
        if not events:
            raise SystemExit("record: no touch (T) lines captured in log")
        script = touches_to_script(events)
        out_path.write_text(script)
        strokes = sum(1 for l in script.splitlines() if l.startswith("up "))
        print(f"record: wrote {strokes} strokes ({len(events)} touch reports) to {out_path}")
    finally:
        bench._adb_shell(f"rm -rf {bench.REMOTE_STATE} {bench.REMOTE_LOG}", check=False)
        for tmp in ("_settings.ini", "_state"):
            (work / tmp).unlink(missing_ok=True)
        bench._restore_koto()


def main():
    repo = Path(__file__).resolve().parents[2]
    ap = argparse.ArgumentParser(description="Record or convert real R1 touches into an r1touch scenario.")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--from-log", type=Path, help="convert T lines from an existing R1_FRAMELOG=1 log file")
    src.add_argument("--live", action="store_true", help="launch isolated koto on the R1 and record live touches")
    ap.add_argument("--out", type=Path, required=True, help="output scenario file path")
    ap.add_argument("--profile", default="default", help="settings profile for --live (default: default)")
    ap.add_argument("--library", choices=["corpus", "card"], default="corpus", help="library for --live")
    ap.add_argument("--binary", type=Path, default=repo / "build/target/r1player")
    ap.add_argument("--corpus-cache", type=Path, default=repo / "build/perf-corpus")
    args = ap.parse_args()

    if args.from_log:
        events = parse_t_lines(args.from_log.read_text(errors="replace").splitlines())
        if not events:
            raise SystemExit(f"record: no T lines found in {args.from_log}")
        args.out.parent.mkdir(parents=True, exist_ok=True)
        script = touches_to_script(events)
        args.out.write_text(script)
        strokes = sum(1 for l in script.splitlines() if l.startswith("up "))
        print(f"record: wrote {strokes} strokes ({len(events)} touch reports) to {args.out}")
    else:
        record_live(args.out, args.profile, args.binary, args.library, args.corpus_cache)


if __name__ == "__main__":
    main()
