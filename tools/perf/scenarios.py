#!/usr/bin/env python3
"""Profile-aware realistic user-journey scenario builder for tools/perf/bench.py.

Adapts layout-dependent coordinates cleanly from the active profile's settings:
  - ui.np_open=mini vs swipe (Home row heights, mini-player pull-up/sideways skip vs swipe-left NP, swipe-forward)
  - cpanel.full=0 vs 1 and cpanel.slider=line vs bar (Control Panel tile Y & volume slider)

Custom or recorded .txt files (e.g. from tools/perf/record.py) still work verbatim.

A walk of fixed coordinates can leave its path unnoticed (one tap opens another page, and every later section
measures that page), so it says where it should be, in comments that r1touch skips:
  #@ page <depth> <label>   the history's depth and a label that shows (tests/host/check_perf_walk.py, on the PC)
  #@ sheet <label>          the same for an open sheet
  #@ log <regex>            a line koto must have logged by the end (bench.py too, after every run on the R1)
"""
import re
from typing import Dict, List


def _layout_from_settings(settings: Dict[str, str]) -> dict:
    np_swipe = settings.get("ui.np_open", "mini") == "swipe"
    cp_full = settings.get("cpanel.full", "0") == "1"
    cp_bar = settings.get("cpanel.slider", "line") == "bar"
    cp_vol = cp_full and settings.get("cpanel.volume", "1") != "0"

    # cpanel.c: below_sliders() = (vol_shown ? 76 + (bar ? 12 : 0) : 0) + (bar ? 8 : 0)
    below = (76 + (12 if cp_bar else 0) if cp_vol else 0) + (8 if cp_bar else 0)
    # TOG_Y0 = 136, TOG = 80 -> row 0 centre is 136 + below + 40
    cp_tile_y = 136 + below + 40
    # Volume slider centre when shown (SLIDER_CY=88 + VOL_SHIFT=76 + (bar ? 12 : 0))
    cp_vol_y = 88 + 76 + (12 if cp_bar else 0)

    # scr_home.c home_place():
    #   mini:  y0 = 50 + 58 = 108, row_h = 100 -> Library=158, Settings=658
    #   swipe: y0 = 50 + 72 = 122, row_h = 111 -> Library=177, Settings=732
    home_library_y = 177 if np_swipe else 158
    home_settings_y = 732 if np_swipe else 658

    return {
        "np_swipe": np_swipe,
        "cp_full": cp_full,
        "cp_vol": cp_vol,
        "cp_tile_y": cp_tile_y,
        "cp_vol_y": cp_vol_y,
        "home_library_y": home_library_y,
        "home_settings_y": home_settings_y,
    }


def log_expectations(text: str) -> List[str]:
    """The regexes of a scenario's `#@ log` lines."""
    return [line[len("#@ log "):].strip() for line in text.splitlines() if line.startswith("#@ log ")]


def missing_log_lines(text: str, log: str) -> List[str]:
    """The `#@ log` regexes that no line of log matches: the walk did not get there."""
    return [rx for rx in log_expectations(text) if not re.search(rx, log, re.M)]


def _np_open_cmds(lay: dict) -> List[str]:
    if lay["np_swipe"]:
        # Swipe left across page content to slide Now Playing in from the right edge.
        return ["sdrag 410 400 80 400 280", "sleep 1100"]
    # Pull up from the docked mini player (y >= 716).
    return ["sdrag 200 760 200 240 280", "sleep 1100"]


def _np_close_cmds(lay: dict) -> List[str]:
    if lay["np_swipe"]:
        # In swipe mode, horizontal swipes on the cover skip tracks; swipe right below the cover (y=520) closes NP.
        return ["sdrag 60 520 380 520 280", "sleep 900"]
    return ["sflick 240 220 240 660 200", "sleep 900"]


def build_session(settings: Dict[str, str]) -> str:
    """Comprehensive 14-segment realistic listening & browsing session (~115 s)."""
    lay = _layout_from_settings(settings)
    cp_y = lay["cp_tile_y"]
    lines: List[str] = [
        "# Comprehensive realistic koto user session (14 segments, profile-adapted).",
        "",
        "mark library-browse",
        # Home -> Library, scroll down to view Recently Added covers, scroll back up, open Albums.
        f"tap 240 {lay['home_library_y']}",
        "sleep 750",
        "sdrag 240 620 240 220 550",
        "sleep 600",
        "sdrag 240 240 240 640 520",
        "sleep 550",
        "#@ page 2 Albums",
        "tap 240 230",
        "sleep 900",
        "#@ page 3 Albums",
        "",
        "mark albums-browse",
        # Deliberate browsing down the album grid + deep flicks forcing cold cover loads & cache eviction.
        "sdrag 240 620 240 220 560",
        "sleep 650",
        "sdrag 240 620 240 220 540",
        "sleep 600",
        "sflick 240 620 240 240 180",
        "sleep 1150",
        "sflick 240 620 240 240 180",
        "sleep 800",
        "sdrag 240 620 240 260 500",
        "sleep 400",
        "",
        "mark az-scrub",
        # Scrub A-Z strip (x=462) from top to Z and back to mid-alphabet (ends stationary).
        "sdrag 462 180 462 640 1400",
        "sleep 450",
        "sdrag 462 640 462 360 900",
        "sleep 700",
        "#@ page 3 Albums",
        "",
        "mark album-journey",
        # Right from stationary mid-alphabet Grid: open cold album (blur backdrop + hero morph),
        # scroll tracks, interactive swipe-back, (swipe-forward + swipe-back in mini mode),
        # deliberate drag down 1 row (stationary), open 2nd cold album + Back.
        "tap 125 260",
        "sleep 1150",
        "#@ page 4 Play",
        "sdrag 240 600 240 260 500",
        "sleep 550",
        "sdrag 40 400 320 400 280",
        "sleep 800",
        "#@ page 3 Albums",
    ]
    if not lay["np_swipe"]:
        # Swipe forward back into the album we just left, then swipe back again.
        lines += [
            "sdrag 390 400 80 400 280",
            "sleep 850",
            "sdrag 40 400 320 400 280",
            "sleep 800",
        ]
    lines += [
        "sdrag 240 600 240 300 450",
        "sleep 600",
        "tap 345 260",
        "sleep 1150",
        "#@ page 4 Play",
        "sdrag 240 600 240 300 450",
        "sleep 550",
        "tap 56 86",
        "sleep 750",
        "#@ page 3 Albums",
        "",
        "mark albums-sort-list",
        # Open Albums Sort pop-up (444, 86), switch to Recently added (300, 292), browse,
        # switch back to Title (300, 148), then toggle Grid -> List (372, 86) and scroll/flick 64 px rows.
        "tap 444 86",
        "sleep 550",
        "#@ sheet Recently added",
        "tap 300 292",
        "sleep 850",
        "sdrag 240 600 240 240 500",
        "sleep 550",
        "tap 444 86",
        "sleep 550",
        "tap 300 148",
        "sleep 850",
        "#@ page 3 Albums",
        "tap 372 86",
        "sleep 650",
        "sdrag 240 620 240 220 520",
        "sleep 550",
        "sflick 240 620 240 220 170",
        "sleep 1500",
        "#@ page 3 Albums",
        "",
        "mark gap",
        # One tap switches List -> Cover Flow cleanly (no extra cycling).
        "tap 372 86",
        "sleep 950",
        "",
        "mark coverflow",
        # Vertical Cover Flow: deliberate drag past hero covers, fast vertical flicks,
        # settle completely, then tap centered cover to open album directly from Cover Flow and return.
        "sdrag 240 560 240 220 800",
        "sleep 700",
        "sflick 240 580 240 220 170",
        "sleep 1400",
        "sflick 240 580 240 220 170",
        "sleep 1400",
        "sflick 240 220 240 580 170",
        "sleep 1650",
        "tap 240 360",
        "sleep 1100",
        "#@ page 4 Play",
        "tap 56 86",
        "sleep 750",
        "#@ page 3 Albums",
        "",
        "mark gap",
        # Cover Flow -> Grid, then swipe back to Library
        "tap 372 86",
        "sleep 550",
        "sdrag 40 400 320 400 280",
        "sleep 750",
        "#@ page 2 Albums",
        "",
        "mark artists-browse",
        # Open Artists (500 artists in stress), scroll, flick, A-Z scrub (stationary), open Artist page, scroll, swipe back.
        "tap 240 318",
        "sleep 850",
        "#@ page 3 Artists",
        "sdrag 240 620 240 220 540",
        "sleep 550",
        "sflick 240 620 240 220 170",
        "sleep 1350",
        "sdrag 462 200 462 540 850",
        "sleep 700",
        "tap 200 320",
        "sleep 1000",
        "#@ page 4 All tracks ›",
        "sdrag 240 600 240 260 500",
        "sleep 550",
        "sdrag 40 400 320 400 280",
        "sleep 750",
        "sdrag 40 400 320 400 280",
        "sleep 750",
        "#@ page 2 Albums",
        "",
        "mark tracks-browse",
        # Open Tracks (30,000 tracks in stress), reading drags, fast flicks, A-Z jump,
        # and long-press a track row (stationary) to open & dismiss its context action sheet.
        "tap 240 406",
        "sleep 850",
        "#@ page 3 Tracks",
        "sdrag 240 620 240 220 550",
        "sleep 600",
        "sflick 240 620 240 240 160",
        "sleep 1350",
        "sflick 240 620 240 240 160",
        "sleep 700",
        "sdrag 462 200 462 560 900",
        "sleep 750",
        "hold 200 340 650",
        "sleep 650",
        "#@ sheet Play next",
        "tap 240 120",
        "sleep 650",
        "#@ page 3 Tracks",
        "sdrag 40 400 320 400 280",
        "sleep 750",
        "#@ page 2 Albums",
        "",
        "mark np-entry",
        # Dedicated mini-player vs swipe-left Now Playing comparison + hardware volume popup.
    ]
    if lay["np_swipe"]:
        lines += [
            # Swipe-left open & swipe-right close (2 cycles) + hardware track & volume keys.
            *_np_open_cmds(lay),
            *_np_close_cmds(lay),
            *_np_open_cmds(lay),
            *_np_close_cmds(lay),
            "key 163",
            "sleep 900",
            "key 165",
            "sleep 900",
            "key 115",
            "sleep 220",
            "key 115",
            "sleep 220",
            "key 114",
            "sleep 220",
            "key 114",
            "sleep 800",
        ]
    else:
        lines += [
            # Mini-player sideways skip gestures (next & prev) + pull-up open/close (2 cycles) + volume popup.
            "sflick 360 758 80 758 180",
            "sleep 1100",
            "sflick 80 758 360 758 180",
            "sleep 1100",
            *_np_open_cmds(lay),
            *_np_close_cmds(lay),
            *_np_open_cmds(lay),
            *_np_close_cmds(lay),
            "key 115",
            "sleep 220",
            "key 115",
            "sleep 220",
            "key 114",
            "sleep 220",
            "key 114",
            "sleep 800",
        ]
    lines += [
        "",
        "mark nowplaying",
        # Full Now Playing session: open, 3 cross-cover swipes, volume popup over live blurred NP,
        # seek scrub, Queue pull-up & scroll, Track Info sheet, dismiss.
        *_np_open_cmds(lay),
        "#@ page 2 PLAYING FROM",
        "sflick 390 260 90 260 200",
        "sleep 1750",
        "sflick 390 260 90 260 200",
        "sleep 1750",
        "sflick 90 260 390 260 200",
        "sleep 1550",
        "key 115",
        "sleep 220",
        "key 114",
        "sleep 500",
        "sdrag 120 564 310 564 550",
        "sleep 650",
        "sdrag 240 750 240 240 280",
        "sleep 800",
        "#@ page 2 Up next",
        "sdrag 240 560 240 300 450",
        "sleep 500",
        # Down on its header, as the list scrolls up to the tracks played.
        "sflick 200 60 200 500 200",
        "sleep 750",
        "#@ page 2 PLAYING FROM",
        # Open Track Info from format badge (top right, x=424, y=32), then dismiss by tapping scrim.
        "tap 424 32",
        "sleep 750",
        "#@ sheet Format",
        "tap 240 120",
        "sleep 600",
        *_np_close_cmds(lay),
        "#@ page 2 Albums",
        "",
        "mark cpanel-toggles",
        # Pull down Control Panel, drag brightness (+ volume slider if full-screen),
        # toggle Dark <-> Light (tile 0, x=78), Night mode on/off (tile 1, x=186), EQ on/off (tile 2, x=294), dismiss.
        "sdrag 240 20 240 440 280",
        "sleep 800",
        "#@ page 2 Dark mode",
        "sdrag 260 88 130 88 450",
        "sleep 300",
        "sdrag 130 88 310 88 450",
        "sleep 400",
    ]
    if lay["cp_vol"]:
        lines += [
            f"sdrag 160 {lay['cp_vol_y']} 280 {lay['cp_vol_y']} 420",
            "sleep 300",
            f"sdrag 280 {lay['cp_vol_y']} 80 {lay['cp_vol_y']} 420",
            "sleep 400",
        ]
    lines += [
        # Dark <-> Light appearance toggle (tiles_order puts dark at slot 0, x=78)
        f"tap 78 {cp_y}",
        "sleep 1100",
        f"tap 78 {cp_y}",
        "sleep 1100",
        # Night mode toggle on <-> off (slot 1, x=186)
        f"tap 186 {cp_y}",
        "sleep 950",
        f"tap 186 {cp_y}",
        "sleep 950",
        # EQ toggle on <-> off (slot 2, x=294)
        f"tap 294 {cp_y}",
        "sleep 700",
        f"tap 294 {cp_y}",
        "sleep 700",
        "#@ page 2 Dark mode",
        "sflick 240 420 240 100 180",
        "sleep 850",
        "#@ page 2 Albums",
        "#@ log ^appearance: light in ",
        "#@ log ^appearance: dark in ",
        "#@ log ^night: on in ",
        "#@ log ^night: off in ",
        "#@ log ^dsp: .* eq=custom ",
        "",
        "mark history-stats",
        # Library History clock (300, 154) -> Listening stats (200, 578), scroll, swipe back.
        "tap 300 154",
        "sleep 600",
        "#@ sheet Listening stats",
        "tap 200 578",
        "sleep 950",
        "#@ page 3 Listening stats",
        "sdrag 240 600 240 240 500",
        "sleep 550",
        "sdrag 40 400 320 400 280",
        "sleep 750",
        "#@ page 2 Albums",
        "",
        "mark search",
        # Open Search from Library header, type "ambe", tap Done, scroll results, return to Home.
        "tap 414 86",
        "sleep 700",
        "tap 48 592",
        "sleep 240",
        "tap 384 670",
        "sleep 240",
        "tap 288 670",
        "sleep 240",
        "tap 120 514",
        "sleep 1600",
        "tap 408 748",
        "sleep 600",
        "#@ page 3 ambe",
        '#@ log ^search: "ambe": ',
        "sdrag 240 580 240 300 450",
        "sleep 500",
        "tap 56 86",
        "sleep 650",
        "tap 56 86",
        "sleep 750",
        "#@ page 1 Settings",
        "",
        "mark settings-browse",
        # Open Settings from Home, scroll hub, open Display (animated preview + pickers), scroll, swipe back to Home.
        f"tap 240 {lay['home_settings_y']}",
        "sleep 800",
        "sdrag 240 620 240 260 500",
        "sleep 500",
        "sdrag 240 260 240 620 500",
        "sleep 550",
        "#@ page 2 Settings",
        "tap 240 556",
        "sleep 900",
        "#@ page 3 Display",
        "sdrag 240 620 240 240 520",
        "sleep 550",
        "sdrag 40 400 320 400 280",
        "sleep 700",
        "sdrag 40 400 320 400 280",
        "sleep 800",
        "#@ page 1 Settings",
        "mark end",
    ]
    return "\n".join(lines) + "\n"


def build_quick(settings: Dict[str, str]) -> str:
    """Fast realistic check (~45 s): Albums, cold album, Cover Flow, NP entry, NP swipe, CP + dark/light & night toggles."""
    lay = _layout_from_settings(settings)
    cp_y = lay["cp_tile_y"]
    lines: List[str] = [
        "# Fast realistic koto check (~45 s, profile-adapted).",
        "",
        "mark gap",
        f"tap 240 {lay['home_library_y']}",
        "sleep 650",
        "tap 240 230",
        "sleep 850",
        "#@ page 3 Albums",
        "",
        "mark albums-browse",
        "sdrag 240 620 240 220 560",
        "sleep 600",
        "sflick 240 620 240 240 180",
        "sleep 1050",
        "sflick 240 620 240 240 180",
        "sleep 850",
        "",
        "mark album-journey",
        "tap 125 260",
        "sleep 1050",
        "#@ page 4 Play",
        "sdrag 240 600 240 280 480",
        "sleep 500",
        "sdrag 40 400 320 400 280",
        "sleep 700",
        "#@ page 3 Albums",
        "",
        "mark gap",
        "tap 372 86",
        "sleep 400",
        "tap 372 86",
        "sleep 850",
        "",
        "mark coverflow",
        "sdrag 240 560 240 220 780",
        "sleep 650",
        "sflick 240 580 240 220 170",
        "sleep 1300",
        "sflick 240 220 240 580 170",
        "sleep 1300",
        "",
        "mark gap",
        "tap 372 86",
        "sleep 500",
        "",
        "mark np-entry",
        *_np_open_cmds(lay),
        *_np_close_cmds(lay),
        "",
        "mark nowplaying",
        *_np_open_cmds(lay),
        "sflick 390 260 90 260 200",
        "sleep 1700",
        "sflick 90 260 390 260 200",
        "sleep 1500",
        *_np_close_cmds(lay),
        "",
        "mark cpanel-toggles",
        "sdrag 240 20 240 440 280",
        "sleep 750",
        "#@ page 3 Dark mode",
        "sdrag 260 88 150 88 400",
        "sleep 350",
        f"tap 78 {cp_y}",
        "sleep 1050",
        f"tap 78 {cp_y}",
        "sleep 1050",
        f"tap 186 {cp_y}",
        "sleep 900",
        f"tap 186 {cp_y}",
        "sleep 900",
        "sflick 240 420 240 100 180",
        "sleep 800",
        "#@ page 3 Albums",
        "#@ log ^appearance: light in ",
        "#@ log ^appearance: dark in ",
        "#@ log ^night: on in ",
        "#@ log ^night: off in ",
        "",
        "mark gap",
        "tap 56 86",
        "sleep 600",
        "tap 56 86",
        "sleep 700",
        "#@ page 1 Settings",
        "mark end",
    ]
    return "\n".join(lines) + "\n"


BUILTIN_SCENARIOS = {
    "session": build_session,
    "quick": build_quick,
}
