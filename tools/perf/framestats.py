#!/usr/bin/env python3
"""Frame-log stats per scenario segment.

CLI:
    framestats.py <r1player.log> <marks.txt> [label] [--json <out.json>]

Parses all R1_FRAMELOG=1 telemetry lines:
  - F: frame interval, before-render, render, pan, press state
  - E: engine CPU overlap (uigate) during before / render / pan
  - T: touch panel reports (press/lift boundaries, lift->frame latency, report rate)
  - C / H: Cover Flow draw ms, bare placeholder count, hero prep ms
  - Action latencies logged by koto (pagebg build, engine next/prev/seek heard, search query, LVGL peak mem)

Idle-gap vs hitch classification:
  - First frame after a finger press or lift is a gesture boundary (its interval holds idle/hold wait):
    lift->frame is reported separately (only when a frame arrives before the next press).
  - A gap of 100 ms or more that a still finger held through (a long press) had nothing to draw: excluded. The
    press to that frame (the hold sheet) is the action "hold".
  - Any other frame while a finger stays down (prev.pressed and fr.pressed), or with render >= 16 ms, or
    with interval < 100 ms is treated as active motion: stalls/freezes are never silently discarded.
  - Only frames with interval >= 100 ms, render < 16 ms, and not mid-drag are excluded as idle wake-ups
    (e.g. a 500 ms Now Playing clock tick or 150 ms search debounce while resting).
"""
import argparse
import bisect
import json
import re
import statistics as st
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple


MISS_MS = 24.0   # >1 refresh missed (panel refresh is 16.3 ms at 61.3 Hz)
HITCH_MS = 40.0  # >=2 refreshes missed (visible stutter)
IDLE_GAP_MS = 100.0
SLOW_RENDER_MS = 16.0
STILL_PX = 10    # a finger that moves less is still (LVGL's scroll limit)

_RE_PAGEBG = re.compile(r"^pagebg: built in ([0-9.]+) ms")
_RE_SKIP = re.compile(r"^engine: (next|prev) heard in ([0-9.]+) ms")
_RE_SEEK = re.compile(r"^engine: seek heard in ([0-9.]+) ms")
_RE_SEARCH = re.compile(r'^search: ".*": .*, ([0-9.]+) ms$')
_RE_APPEARANCE = re.compile(r"^appearance: (dark|light) in (\d+) ms$")
_RE_NIGHT = re.compile(r"^night: (on|off) in (\d+) ms$")
_RE_HERO = re.compile(r"^heromorph: \S+ \d+ frames in [0-9.]+ ms \(draw ([0-9.]+) ms/frame, snap ([0-9.]+) ms\)$")
_RE_LVGL_MEM = re.compile(r"^lvgl mem: used (\d+) free (\d+) max used (\d+) of (\d+)")


@dataclass
class Frame:
    t: float
    iv: float
    before: float
    render: float
    pan: float
    pressed: bool
    reports: int
    e_before: float = 0.0
    e_render: float = 0.0
    e_pan: float = 0.0


@dataclass
class CoverFlowSample:
    t: float
    draw_ms: float
    small: int
    bare: int
    mid_px: int
    seen_bare: int


@dataclass
class HeroSample:
    t: float
    ms: float


def pct(xs: List[float], p: float) -> float:
    if not xs:
        return 0.0
    s = sorted(xs)
    idx = min(len(s) - 1, int(p / 100.0 * len(s)))
    return float(s[idx])


def med(xs: List[float]) -> float:
    return float(st.median(xs)) if xs else 0.0


def parse_framelog(log_path: str) -> dict:
    t0: Optional[float] = None
    frames: List[Frame] = []
    presses: List[float] = []
    lifts: List[float] = []
    touch_ivs: List[float] = []
    touches: List[Tuple[float, int, int]] = []
    cf_samples: List[CoverFlowSample] = []
    hero_samples: List[HeroSample] = []

    pending_cf: List[Tuple[float, int, int, int, int]] = []
    pending_hero: List[float] = []

    pagebg_ms: List[float] = []
    skip_ms: List[float] = []
    seek_ms: List[float] = []
    search_ms: List[float] = []
    app_light_ms: List[float] = []
    app_dark_ms: List[float] = []
    night_on_ms: List[float] = []
    night_off_ms: List[float] = []
    hero_draw_ms: List[float] = []
    hero_snap_ms: List[float] = []
    lvgl_max_used = 0
    lvgl_total = 0

    pressed = False
    last_press_t: Optional[float] = None

    with open(log_path, errors="replace") as f:
        for raw in f:
            line = raw.strip()
            if not line:
                continue
            parts = line.split()
            tag = parts[0]
            if line.startswith("framelog: t0") and len(parts) >= 3:
                try:
                    t0 = float(parts[2])
                except ValueError:
                    pass
            elif tag == "F" and len(parts) == 10 and t0 is not None:
                try:
                    t = t0 + float(parts[1])
                    fr = Frame(
                        t=t,
                        iv=float(parts[2]),
                        before=float(parts[3]),
                        render=float(parts[4]),
                        pan=float(parts[5]),
                        pressed=(parts[6] == "P"),
                        reports=int(parts[9]),
                    )
                except ValueError:
                    continue
                frames.append(fr)
                if pending_cf:
                    for draw_ms, small, bare, mid_px, seen_bare in pending_cf:
                        cf_samples.append(CoverFlowSample(t, draw_ms, small, bare, mid_px, seen_bare))
                    pending_cf.clear()
                if pending_hero:
                    for hms in pending_hero:
                        hero_samples.append(HeroSample(t, hms))
                    pending_hero.clear()
            elif tag == "E" and len(parts) == 4 and frames:
                try:
                    frames[-1].e_before = float(parts[1])
                    frames[-1].e_render = float(parts[2])
                    frames[-1].e_pan = float(parts[3])
                except ValueError:
                    pass
            elif tag == "T" and len(parts) == 5:
                try:
                    tt = float(parts[1])
                    touches.append((tt, int(parts[2]), int(parts[3])))
                except ValueError:
                    continue
                p = parts[4] == "P"
                if not pressed and p:
                    presses.append(tt)
                elif pressed and not p:
                    lifts.append(tt)
                if p and pressed and last_press_t is not None:
                    dt = tt - last_press_t
                    if 1.0 <= dt <= 50.0:
                        touch_ivs.append(dt)
                pressed = p
                last_press_t = tt if p else None
            elif tag == "C" and len(parts) == 7:
                try:
                    pending_cf.append((float(parts[2]), int(parts[3]), int(parts[4]), int(parts[5]), int(parts[6])))
                except ValueError:
                    pass
            elif tag == "H" and len(parts) == 2:
                try:
                    pending_hero.append(float(parts[1]))
                except ValueError:
                    pass
            else:
                m = _RE_PAGEBG.match(line)
                if m:
                    pagebg_ms.append(float(m.group(1)))
                    continue
                m = _RE_SKIP.match(line)
                if m:
                    skip_ms.append(float(m.group(2)))
                    continue
                m = _RE_SEEK.match(line)
                if m:
                    seek_ms.append(float(m.group(1)))
                    continue
                m = _RE_SEARCH.match(line)
                if m:
                    search_ms.append(float(m.group(1)))
                    continue
                m = _RE_APPEARANCE.match(line)
                if m:
                    (app_light_ms if m.group(1) == "light" else app_dark_ms).append(float(m.group(2)))
                    continue
                m = _RE_NIGHT.match(line)
                if m:
                    (night_on_ms if m.group(1) == "on" else night_off_ms).append(float(m.group(2)))
                    continue
                m = _RE_HERO.match(line)
                if m:
                    hero_draw_ms.append(float(m.group(1)))
                    hero_snap_ms.append(float(m.group(2)))
                    continue
                m = _RE_LVGL_MEM.match(line)
                if m:
                    lvgl_max_used = max(lvgl_max_used, int(m.group(3)))
                    lvgl_total = int(m.group(4))

    return {
        "frames": frames,
        "presses": presses,
        "lifts": lifts,
        "touch_ivs": touch_ivs,
        "touches": touches,
        "cf": cf_samples,
        "hero": hero_samples,
        "actions": {
            "pagebg_med_ms": round(med(pagebg_ms), 1),
            "pagebg_max_ms": round(max(pagebg_ms), 1) if pagebg_ms else 0.0,
            "skip_heard_med_ms": round(med(skip_ms), 1),
            "skip_heard_max_ms": round(max(skip_ms), 1) if skip_ms else 0.0,
            "seek_heard_ms": round(med(seek_ms), 1),
            "search_med_ms": round(med(search_ms), 1),
            "search_max_ms": round(max(search_ms), 1) if search_ms else 0.0,
            "app_to_light_ms": round(med(app_light_ms), 1),
            "app_to_dark_ms": round(med(app_dark_ms), 1),
            "night_on_ms": round(med(night_on_ms), 1),
            "night_off_ms": round(med(night_off_ms), 1),
            "hero_draw_med_ms": round(med(hero_draw_ms), 1),
            "hero_snap_max_ms": round(max(hero_snap_ms), 1) if hero_snap_ms else 0.0,
            "lvgl_max_used_kb": round(lvgl_max_used / 1024.0, 1) if lvgl_max_used else 0.0,
            "lvgl_max_pct": round(100.0 * lvgl_max_used / lvgl_total, 1) if lvgl_total else 0.0,
        },
    }


def parse_marks(marks_path: str) -> List[Tuple[float, str]]:
    marks: List[Tuple[float, str]] = []
    with open(marks_path, errors="replace") as f:
        for line in f:
            parts = line.split()
            if len(parts) >= 4 and parts[0] == "mark":
                try:
                    marks.append((float(parts[1]), parts[3]))
                except ValueError:
                    pass
    return marks


def _is_idle_wakeup(frames: List[Frame], i: int) -> bool:
    fr = frames[i]
    if fr.iv < IDLE_GAP_MS:
        return False
    mid_drag = fr.pressed and (i > 0 and frames[i - 1].pressed)
    if mid_drag or fr.render >= SLOW_RENDER_MS:
        return False
    return True


def _held_still(fr: Frame, presses: List[float], lifts: List[float], touches: List[Tuple[float, int, int]]) -> bool:
    """One finger was down and still from before the frame's gap until after the frame. The touches on either side
    of the gap are compared too: a drag that a freeze cut short goes on from another place after it."""
    start = fr.t - fr.iv
    p = bisect.bisect_right(presses, fr.t) - 1
    if fr.iv < IDLE_GAP_MS or fr.render >= SLOW_RENDER_MS or p < 0 or presses[p] > start:
        return False
    lf = bisect.bisect_right(lifts, presses[p])
    if lf < len(lifts) and lifts[lf] <= fr.t:
        return False
    i0 = max(0, bisect.bisect_right(touches, (start, 1 << 30, 0)) - 1)
    i1 = bisect.bisect_right(touches, (fr.t, 1 << 30, 0))
    near = touches[i0:i1 + 1]
    return all(max(t[k] for t in near) - min(t[k] for t in near) < STILL_PX for k in (1, 2))


def _summarize_slice(
    frames: List[Frame],
    indices: List[int],
    after_press: Dict[int, float],
    after_lift: Dict[int, float],
    held: Dict[int, float],
    cf_slice: List[CoverFlowSample],
    hero_slice: List[HeroSample],
) -> dict:
    active = [
        frames[i]
        for i in indices
        if i not in after_lift and i not in after_press and i not in held and not _is_idle_wakeup(frames, i)
    ]
    ivs = [fr.iv for fr in active]
    renders = [fr.render for fr in active]
    befores = [fr.before for fr in active]
    pans = [fr.pan for fr in active]
    eng_active = [fr.e_before + fr.e_render for fr in active]
    lat = [after_lift[i] for i in indices if i in after_lift]

    n = len(ivs)
    missed = sum(1 for v in ivs if v > MISS_MS)
    hitches = sum(1 for v in ivs if v > HITCH_MS)
    total_ms = sum(ivs)
    fps = (1000.0 * n / total_ms) if total_ms > 0 else 0.0

    eng_avg = (sum(eng_active) / n) if n else 0.0
    eng_pct = (100.0 * sum(1 for e in eng_active if e >= 0.5) / n) if n else 0.0

    cf_draws = [c.draw_ms for c in cf_slice]
    cf_bare = sum(1 for c in cf_slice if c.seen_bare > 0)
    hero_ms = [h.ms for h in hero_slice]

    return {
        "frames": n,
        "missed": missed,
        "missed_pct": round(100.0 * missed / max(1, n), 2),
        "hitches": hitches,
        "hitch_pct": round(100.0 * hitches / max(1, n), 2),
        "fps": round(fps, 1),
        "iv_med": round(med(ivs), 2),
        "iv_p95": round(pct(ivs, 95), 2),
        "iv_max": round(max(ivs) if ivs else 0.0, 2),
        "render_med": round(med(renders), 2),
        "render_p95": round(pct(renders, 95), 2),
        "render_max": round(max(renders) if renders else 0.0, 2),
        "before_med": round(med(befores), 2),
        "before_p95": round(pct(befores, 95), 2),
        "before_max": round(max(befores) if befores else 0.0, 2),
        "pan_med": round(med(pans), 2),
        "lift_count": len(lat),
        "lift_med": round(med(lat), 2),
        "lift_p95": round(pct(lat, 95), 2),
        "lift_max": round(max(lat) if lat else 0.0, 2),
        "eng_avg": round(eng_avg, 2),
        "eng_overlap_pct": round(eng_pct, 1),
        "cf_frames": len(cf_slice),
        "cf_draw_med": round(med(cf_draws), 2),
        "cf_draw_p95": round(pct(cf_draws, 95), 2),
        "cf_draw_max": round(max(cf_draws) if cf_draws else 0.0, 2),
        "cf_bare_pct": round(100.0 * cf_bare / max(1, len(cf_slice)), 1) if cf_slice else 0.0,
        "cf_hero_count": len(hero_ms),
        "cf_hero_max": round(max(hero_ms) if hero_ms else 0.0, 2),
    }


def analyze(log_path: str, marks_path: str) -> dict:
    parsed = parse_framelog(log_path)
    marks = parse_marks(marks_path)
    frames: List[Frame] = parsed["frames"]
    presses: List[float] = parsed["presses"]
    lifts: List[float] = parsed["lifts"]
    touch_ivs: List[float] = parsed["touch_ivs"]
    cf_samples: List[CoverFlowSample] = parsed["cf"]
    hero_samples: List[HeroSample] = parsed["hero"]

    times = [fr.t for fr in frames]
    cf_times = [c.t for c in cf_samples]
    hero_times = [h.t for h in hero_samples]

    # Map each press to the first frame following it (only if before the next lift/press),
    # so idle sleep before a touch start is never miscounted as a mid-motion hitch.
    after_press: Dict[int, float] = {}
    for pt in presses:
        i = bisect.bisect_right(times, pt)
        if i < len(frames):
            # Only exclude as a press boundary if the previous frame predated this press.
            if i == 0 or frames[i - 1].t < pt:
                dt = frames[i].t - pt
                if i not in after_press or dt < after_press[i]:
                    after_press[i] = dt

    # Map each lift to the first frame following it ONLY if that frame arrives before the next press
    # and within the same segment (a stationary-hold drag lift that triggers no redraw must not match
    # a later gesture or a different segment's frame).
    mark_times = [mt for mt, _ in marks]
    after_lift: Dict[int, float] = {}
    for lt in lifts:
        pi = bisect.bisect_right(presses, lt)
        next_press = presses[pi] if pi < len(presses) else float("inf")
        mi = bisect.bisect_right(mark_times, lt)
        next_mark = mark_times[mi] if mi < len(mark_times) else float("inf")
        bound = min(next_press, next_mark)
        i = bisect.bisect_right(times, lt)
        if i < len(frames) and frames[i].t < bound:
            dt = frames[i].t - lt
            if i not in after_lift or dt < after_lift[i]:
                after_lift[i] = dt

    # A long press: from the press to the frame that answers it.
    held = {i: fr.t - presses[bisect.bisect_right(presses, fr.t) - 1] for i, fr in enumerate(frames)
            if _held_still(fr, presses, lifts, parsed["touches"])}

    segments: Dict[str, dict] = {}
    order: List[str] = []
    all_idx: List[int] = []
    all_cf: List[CoverFlowSample] = []
    all_hero: List[HeroSample] = []

    for (start, name), (end, _) in zip(marks, marks[1:]):
        if name == "gap":
            continue
        i0 = bisect.bisect_left(times, start)
        i1 = bisect.bisect_left(times, end)
        idx = list(range(i0, i1))
        c0 = bisect.bisect_left(cf_times, start)
        c1 = bisect.bisect_left(cf_times, end)
        h0 = bisect.bisect_left(hero_times, start)
        h1 = bisect.bisect_left(hero_times, end)
        cfs = cf_samples[c0:c1]
        hs = hero_samples[h0:h1]

        all_idx.extend(idx)
        all_cf.extend(cfs)
        all_hero.extend(hs)
        if name not in segments:
            order.append(name)
        segments[name] = _summarize_slice(frames, idx, after_press, after_lift, held, cfs, hs)

    overall = _summarize_slice(frames, all_idx, after_press, after_lift, held, all_cf, all_hero)
    t_med = med(touch_ivs)
    return {
        "order": order,
        "segments": segments,
        "overall": overall,
        "actions": dict(parsed["actions"], hold_frame_ms=round(med(list(held.values())), 1)),
        "touch": {
            "samples": len(touch_ivs),
            "report_med_ms": round(t_med, 2),
            "report_hz": round(1000.0 / t_med, 1) if t_med > 0 else 0.0,
        },
    }


def format_row(label: str, name: str, s: dict) -> str:
    extra = ""
    if s["cf_frames"] > 0:
        extra = f"  cf {s['cf_draw_med']:4.1f}/{s['cf_draw_p95']:4.1f}ms bare {s['cf_bare_pct']:4.1f}%"
    elif s["eng_avg"] >= 0.05:
        extra = f"  eng {s['eng_avg']:4.2f}ms"
    return (
        f"{label:11} {name:14} "
        f"frm {int(round(s['frames'])):4}  "
        f"miss {int(round(s['missed'])):3} ({s['missed_pct']:4.1f}%)  "
        f"hitch {int(round(s['hitches'])):2}  "
        f"ivmax {s['iv_max']:5.1f}  "
        f"rnd {s['render_med']:4.1f}/{s['render_p95']:4.1f}  "
        f"bef {s['before_med']:4.1f}/{s['before_p95']:4.1f}  "
        f"lift {s['lift_med']:4.1f}/{s['lift_max']:5.1f}"
        f"{extra}"
    )


def format_actions(actions: dict) -> str:
    parts = []
    if actions.get("pagebg_med_ms"):
        parts.append(f"pagebg {actions['pagebg_med_ms']:.1f}ms (max {actions['pagebg_max_ms']:.1f})")
    if actions.get("hero_draw_med_ms"):
        parts.append(f"hero {actions['hero_draw_med_ms']:.1f}ms/f (snap {actions['hero_snap_max_ms']:.1f})")
    if actions.get("app_to_light_ms") or actions.get("app_to_dark_ms"):
        parts.append(f"theme ->light {actions.get('app_to_light_ms', 0):.0f}ms ->dark {actions.get('app_to_dark_ms', 0):.0f}ms")
    if actions.get("night_on_ms") or actions.get("night_off_ms"):
        parts.append(f"night on {actions.get('night_on_ms', 0):.0f}ms off {actions.get('night_off_ms', 0):.0f}ms")
    if actions.get("skip_heard_med_ms"):
        parts.append(f"skip {actions['skip_heard_med_ms']:.0f}ms (max {actions['skip_heard_max_ms']:.0f})")
    if actions.get("seek_heard_ms"):
        parts.append(f"seek {actions['seek_heard_ms']:.0f}ms")
    if actions.get("hold_frame_ms"):
        parts.append(f"hold {actions['hold_frame_ms']:.0f}ms")
    if actions.get("search_med_ms"):
        parts.append(f"search {actions['search_med_ms']:.0f}ms (max {actions['search_max_ms']:.0f})")
    if actions.get("lvgl_max_used_kb"):
        parts.append(f"lvgl peak {actions['lvgl_max_used_kb']:.0f} KiB ({actions['lvgl_max_pct']:.0f}%)")
    return "actions: " + ", ".join(parts) if parts else ""


def aggregate_runs(runs: List[dict]) -> dict:
    """Computes per-segment median and min/max across multiple rounds of the same mode."""
    if not runs:
        return {"order": [], "segments": {}, "overall": {}, "actions": {}}
    order = runs[0]["order"]

    def agg_metric_dicts(dicts: List[dict]) -> dict:
        keys = dicts[0].keys()
        out = {}
        for k in keys:
            vals = [d[k] for d in dicts]
            m = med([float(v) for v in vals])
            out[k] = round(m, 2)
            if len(vals) > 1:
                out[f"{k}_min"] = round(float(min(vals)), 2)
                out[f"{k}_max"] = round(float(max(vals)), 2)
        return out

    segs = {}
    for name in order:
        segs[name] = agg_metric_dicts([r["segments"][name] for r in runs if name in r["segments"]])
    overall = agg_metric_dicts([r["overall"] for r in runs])
    actions = agg_metric_dicts([r["actions"] for r in runs if "actions" in r]) if all("actions" in r for r in runs) else {}
    mem = agg_metric_dicts([r["mem"] for r in runs if r.get("mem")]) if all(r.get("mem") for r in runs) else {}
    touch_hz = [r["touch"]["report_hz"] for r in runs if r.get("touch", {}).get("report_hz", 0) > 0]
    return {
        "rounds": len(runs),
        "order": order,
        "segments": segs,
        "overall": overall,
        "actions": actions,
        "mem": mem,
        "astray": sorted({rx for r in runs for rx in r.get("astray", [])}),
        "touch_hz_med": round(med(touch_hz), 1) if touch_hz else 0.0,
    }


def main():
    ap = argparse.ArgumentParser(description="Compute frame-log statistics per scenario segment.")
    ap.add_argument("log", help="path to r1player log containing R1_FRAMELOG=1 output")
    ap.add_argument("marks", help="path to r1touch marks output")
    ap.add_argument("label", nargs="?", default="", help="optional row prefix label")
    ap.add_argument("--json", dest="json_out", help="write full structured JSON stats to this file")
    args = ap.parse_args()

    res = analyze(args.log, args.marks)
    for name in res["order"]:
        print(format_row(args.label, name, res["segments"][name]))
    print(format_row(args.label, "ALL", res["overall"]))
    act_line = format_actions(res["actions"])
    if act_line:
        print(f"  {act_line}")
    if args.json_out:
        with open(args.json_out, "w") as f:
            json.dump(res, f, indent=2)


if __name__ == "__main__":
    main()
