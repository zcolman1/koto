#!/usr/bin/env python3
"""Compare two standardized koto perf benchmark directories.

Usage:
    tools/perf/compare.py <baseline_dir> <candidate_dir> [--mode flac]
                          [--fail-miss-delta PCT] [--fail-render-delta MS]

Audits meta.json from both runs and warns loudly if environments do not match
(profile, scenario, corpus hash, touch report rate, driver md5, pacing, etc.).
"""
import argparse
import json
import sys
from pathlib import Path
from typing import List, Tuple


ENV_CHECKS = [
    ("profile", "profile"),
    ("scenario", "scenario"),
    ("scenario_sha256", "scenario content"),
    ("library_mode", "library mode"),
    ("corpus_hash", "corpus hash"),
    ("touch_report_us", "touch report rate (us)"),
    ("touch_driver_md5", "touch driver md5"),
    ("no_pace", "R1_NO_PACE"),
]


def load_run(d: Path) -> Tuple[dict, dict]:
    meta_p = d / "meta.json"
    sum_p = d / "summary.json"
    if not meta_p.exists() or not sum_p.exists():
        raise SystemExit(f"compare: {d} must contain meta.json and summary.json (run tools/perf/bench.py)")
    return json.loads(meta_p.read_text()), json.loads(sum_p.read_text())


def audit_meta(base: dict, cand: dict) -> List[str]:
    warnings = []
    for key, label in ENV_CHECKS:
        bv, cv = base.get(key), cand.get(key)
        if bv != cv:
            warnings.append(f"MISMATCH {label}: baseline={bv!r} vs candidate={cv!r}")
    if base.get("settings_sha256") != cand.get("settings_sha256"):
        warnings.append("MISMATCH settings.ini differs between baseline and candidate")
    return warnings


def _fmt_delta(delta: float, unit: str = "", prec: int = 1) -> str:
    sign = "+" if delta > 0 else ""
    return f"{sign}{delta:.{prec}f}{unit}"


def compare_dirs(
    base_dir: Path,
    cand_dir: Path,
    modes: List[str],
    fail_miss_delta: float = None,
    fail_render_delta: float = None,
) -> Tuple[str, bool]:
    base_meta, base_sum = load_run(base_dir)
    cand_meta, cand_sum = load_run(cand_dir)

    lines: List[str] = []
    lines.append(f"Baseline : {base_dir}  (git={base_meta.get('git_head', '?')}, md5={base_meta.get('binary_md5', '?')[:8]})")
    lines.append(f"Candidate: {cand_dir}  (git={cand_meta.get('git_head', '?')}, md5={cand_meta.get('binary_md5', '?')[:8]})")
    lines.append(f"Profile  : {base_meta.get('profile')} | Scenario: {base_meta.get('scenario')} | Touch: {base_meta.get('touch_report_us')} us")

    warnings = audit_meta(base_meta, cand_meta)
    for w in warnings:
        lines.append(f"WARNING: {w}")

    base_modes = base_sum.get("modes", {})
    cand_modes = cand_sum.get("modes", {})
    selected = modes or [m for m in base_modes if m in cand_modes]
    if not selected:
        raise SystemExit(f"compare: no common modes (baseline={list(base_modes)}, candidate={list(cand_modes)})")

    regressed = False
    for mode in selected:
        if mode not in base_modes or mode not in cand_modes:
            lines.append(f"\n== mode: {mode} (missing in one run)")
            continue
        bm = base_modes[mode]
        cm = cand_modes[mode]
        for who, m in (("baseline", bm), ("candidate", cm)):
            if m.get("astray"):
                lines.append(f"WARNING: the {who}'s {mode} walk left its path: never logged {', '.join(m['astray'])}")
        lines.append(f"\n== mode: {mode} (baseline {bm.get('rounds', 1)}r vs candidate {cm.get('rounds', 1)}r)")
        lines.append(
            f"{'segment':14}  {'miss% (base->cand Δ)':22}  {'hitch':11}  "
            f"{'rnd p95 (ms)':19}  {'bef p95 (ms)':19}  {'lift p95 (ms)':19}"
        )
        lines.append("-" * 114)
        order = bm.get("order", [])
        rows = [(name, bm["segments"].get(name), cm["segments"].get(name)) for name in order]
        rows.append(("ALL", bm.get("overall"), cm.get("overall")))
        for name, bs, cs in rows:
            if not bs or not cs:
                continue
            d_miss = cs["missed_pct"] - bs["missed_pct"]
            d_hitch = cs["hitches"] - bs["hitches"]
            d_rnd = cs["render_p95"] - bs["render_p95"]
            d_bef = cs["before_p95"] - bs["before_p95"]
            d_lift = cs["lift_p95"] - bs["lift_p95"]
            flag = ""
            if fail_miss_delta is not None and d_miss > fail_miss_delta:
                regressed = True
                flag = "  [REGR]"
            if fail_render_delta is not None and d_rnd > fail_render_delta:
                regressed = True
                flag = "  [REGR]"
            lines.append(
                f"{name:14}  "
                f"{bs['missed_pct']:4.1f}->{cs['missed_pct']:4.1f}% ({_fmt_delta(d_miss, '%'):>6})  "
                f"{bs['hitches']:3.0f}->{cs['hitches']:3.0f} ({_fmt_delta(d_hitch, '', 0):>3})  "
                f"{bs['render_p95']:4.1f}->{cs['render_p95']:4.1f} ({_fmt_delta(d_rnd):>5})  "
                f"{bs['before_p95']:4.1f}->{cs['before_p95']:4.1f} ({_fmt_delta(d_bef):>5})  "
                f"{bs['lift_p95']:4.1f}->{cs['lift_p95']:4.1f} ({_fmt_delta(d_lift):>5})"
                f"{flag}"
            )
            if name == "coverflow" and (bs.get("cf_frames", 0) or cs.get("cf_frames", 0)):
                d_cf = cs["cf_draw_p95"] - bs["cf_draw_p95"]
                d_bare = cs["cf_bare_pct"] - bs["cf_bare_pct"]
                lines.append(
                    f"{'  (cf detail)':14}  "
                    f"draw p95 {bs['cf_draw_p95']:4.1f}->{cs['cf_draw_p95']:4.1f}ms ({_fmt_delta(d_cf)})  "
                    f"bare {bs['cf_bare_pct']:4.1f}->{cs['cf_bare_pct']:4.1f}% ({_fmt_delta(d_bare, '%')})"
                )

        bmem, cmem = bm.get("mem", {}), cm.get("mem", {})
        if bmem.get("vm_hwm_kb") and cmem.get("vm_hwm_kb"):
            d_hwm = (cmem["vm_hwm_kb"] - bmem["vm_hwm_kb"]) / 1024.0
            d_av = (cmem["mem_avail_kb"] - bmem["mem_avail_kb"]) / 1024.0
            lines.append(
                f"  memory: VmHWM {bmem['vm_hwm_kb']/1024:.1f}->{cmem['vm_hwm_kb']/1024:.1f} MiB ({_fmt_delta(d_hwm, ' MiB')})  "
                f"MemAvail {bmem['mem_avail_kb']/1024:.1f}->{cmem['mem_avail_kb']/1024:.1f} MiB ({_fmt_delta(d_av, ' MiB')})"
            )
        bact, cact = bm.get("actions", {}), cm.get("actions", {})
        act_bits = []
        for k, lbl in (
            ("pagebg_med_ms", "pagebg"),
            ("app_to_light_ms", "->light"),
            ("app_to_dark_ms", "->dark"),
            ("night_on_ms", "night-on"),
            ("night_off_ms", "night-off"),
            ("skip_heard_med_ms", "skip"),
            ("search_med_ms", "search"),
            ("hold_frame_ms", "hold"),
        ):
            if bact.get(k) and cact.get(k):
                act_bits.append(f"{lbl} {bact[k]:.0f}->{cact[k]:.0f}ms ({_fmt_delta(cact[k] - bact[k], '', 0)})")
        if act_bits:
            lines.append("  actions: " + "  ".join(act_bits))

    return "\n".join(lines), regressed


def main():
    ap = argparse.ArgumentParser(description="Compare two tools/perf/bench.py output directories.")
    ap.add_argument("baseline", type=Path)
    ap.add_argument("candidate", type=Path)
    ap.add_argument("--mode", action="append", default=[], help="mode(s) to compare (default: all common)")
    ap.add_argument("--fail-miss-delta", type=float, default=None, help="exit 1 if any segment miss%% worsens by more than this")
    ap.add_argument("--fail-render-delta", type=float, default=None, help="exit 1 if any segment render p95 worsens by more than this ms")
    args = ap.parse_args()

    report, regressed = compare_dirs(
        args.baseline,
        args.candidate,
        args.mode,
        fail_miss_delta=args.fail_miss_delta,
        fail_render_delta=args.fail_render_delta,
    )
    print(report)
    if regressed:
        sys.exit(1)


if __name__ == "__main__":
    main()
