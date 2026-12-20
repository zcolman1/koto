"""Unit tests for the reworked tools/perf benchmark suite."""
import json
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools/perf"))

import bench  # noqa: E402
import compare  # noqa: E402
import corpus  # noqa: E402
import framestats  # noqa: E402
import record  # noqa: E402
import scenarios  # noqa: E402


def test_framestats_keeps_mid_motion_stalls_and_parses_all_telemetry(tmp_path):
    log = tmp_path / "r1.log"
    marks = tmp_path / "marks.txt"

    # t0 = 1000.0
    # Segment 1 ("scroll"): 1000..2500
    #   - touch press at 1050.0 -> first frame at 1060.0 is press boundary (excluded from active iv)
    #   - normal 16.3 ms active drag frame at 1076.3
    #   - 120 ms slow-render stall at 1196.3 (render=30 ms -> NOT dropped as idle! Counts as missed + hitch!)
    #   - genuine 350 ms idle wake-up at 1546.3 (released, render=6 ms -> excluded)
    #   - 260 ms freeze WHILE finger stayed pressed (prev pressed -> pressed -> NOT idle! Counts as missed + hitch!)
    #   - finger lift at 1900.0 followed by frame at 1928.0 before any next press -> lift->frame = 28.0 ms
    #   - stationary-hold lift at 2050.0 with NO redraw before next press at 2300.0 -> must NOT pollute lift->frame!
    # Segment 2 ("coverflow"): 2500..3500
    #   - includes C and H lines before F lines, plus action latency log lines
    log.write_text("\n".join([
        "framelog: t0 1000.0",
        "pagebg: built in 34.0 ms (13.0 ms on press, 21.0 ms at show)",
        "heromorph: open 18 frames in 290.0 ms (draw 5.4 ms/frame, snap 10.1 ms)",
        "appearance: light in 185 ms",
        "appearance: dark in 172 ms",
        "night: on in 140 ms",
        "night: off in 132 ms",
        "engine: next heard in 82 ms (fast)",
        'search: "am": 2 artists, 3 albums, 24 tracks, 20 ms',
        "lvgl mem: used 1200000 free 2800000 max used 1250000 of 4000000 (31 %, frag 1 %) at the scan's end",
        "T 1050.0 240 600 P",
        "T 1060.9 240 580 P",
        "T 1071.8 240 560 P",
        "F 60.0 500.0 490.0 5.0 5.0 P 10 10 2",
        "E 0.0 0.0 1.2",
        "F 76.3 16.3 2.1 5.2 9.0 P 20 10 1",
        "E 0.4 0.6 0.0",
        # 120 ms slow-render stall (render=30 >= 16 -> kept as missed + hitch!)
        "F 196.3 120.0 80.0 30.0 10.0 R 30 10 0",
        "E 1.0 0.5 0.0",
        # Genuine idle wake-up (350 ms gap, released, small render -> excluded)
        "F 546.3 350.0 335.0 6.0 9.0 R - - 0",
        "E 0.0 0.0 0.0",
        # Mid-drag freeze >200 ms (prev frame pressed, cur frame pressed -> kept!)
        "F 600.0 16.3 2.0 4.0 10.3 P 35 5 1",
        "E 0.0 0.0 0.0",
        "F 860.0 260.0 220.0 30.0 10.0 P 40 5 1",
        "E 0.0 0.0 0.0",
        # Finger lift at 1900.0 -> frame at 1928.0 (lift->frame = 28 ms)
        "T 1900.0 240 400 R",
        "F 928.0 68.0 55.0 5.0 8.0 R - - 1",
        "E 0.0 0.0 0.0",
        # Press+lift with NO frame until next press (must not count as bogus 300 ms lift->frame)
        "T 2000.0 240 400 P",
        "T 2050.0 240 400 R",
        "T 2300.0 240 400 P",
        "F 1320.0 392.0 380.0 4.0 8.0 P - - 1",
        "T 2340.0 240 400 R",
        # Cover Flow segment (2500..3500)
        "H 4.5",
        "C 1.000 8.2 3 0 340 0",
        "F 1600.0 16.3 1.5 9.0 5.8 R - - 0",
        "E 0.0 0.0 0.0",
        "C 1.500 11.4 3 1 160 1",
        "F 1632.6 32.6 2.0 12.0 18.6 R - - 0",
        "E 0.0 0.0 0.0",
    ]) + "\n")

    marks.write_text("\n".join([
        "mark 1000.0 0.0 scroll",
        "mark 2500.0 1500.0 coverflow",
        "mark 3500.0 2500.0 end",
    ]) + "\n")

    res = framestats.analyze(str(log), str(marks))
    assert res["order"] == ["scroll", "coverflow"]

    sc = res["segments"]["scroll"]
    # 4 active frames: 16.3, 120.0, 16.3, 260.0 (press boundaries 60.0/1320.0, idle 546.3, lift 928.0 excluded)
    assert sc["frames"] == 4
    assert sc["missed"] == 2
    assert sc["hitches"] == 2
    assert sc["iv_max"] == 260.0
    assert sc["lift_count"] == 1
    assert sc["lift_med"] == 28.0
    assert sc["eng_overlap_pct"] == 50.0  # 2 of 4 active frames had e_before+e_render >= 0.5

    cf = res["segments"]["coverflow"]
    assert cf["frames"] == 2
    assert cf["missed"] == 1
    assert cf["hitches"] == 0
    assert cf["cf_frames"] == 2
    assert cf["cf_bare_pct"] == 50.0
    assert cf["cf_hero_count"] == 1
    assert cf["cf_hero_max"] == 4.5

    assert res["actions"]["pagebg_med_ms"] == 34.0
    assert res["actions"]["hero_draw_med_ms"] == 5.4
    assert res["actions"]["hero_snap_max_ms"] == 10.1
    assert res["actions"]["app_to_light_ms"] == 185.0
    assert res["actions"]["app_to_dark_ms"] == 172.0
    assert res["actions"]["night_on_ms"] == 140.0
    assert res["actions"]["night_off_ms"] == 132.0
    assert res["actions"]["skip_heard_med_ms"] == 82.0
    assert res["actions"]["search_med_ms"] == 20.0
    assert res["actions"]["lvgl_max_pct"] == 31.2

    # Touch rate check: two 10.9 ms gaps -> ~91.7 Hz
    assert abs(res["touch"]["report_med_ms"] - 10.9) < 0.05
    assert abs(res["touch"]["report_hz"] - 91.7) < 0.5


def test_framestats_tells_a_long_press_from_a_freeze(tmp_path):
    def run(touches, frames):
        (tmp_path / "log").write_text("\n".join(["framelog: t0 0.0", *touches, *frames]) + "\n")
        (tmp_path / "marks").write_text("mark 0.0 0.0 x\nmark 5000.0 5000.0 end\n")
        return framestats.analyze(str(tmp_path / "log"), str(tmp_path / "marks"))

    frames = ["F 1010.0 700.0 690.0 1.0 9.0 P - - 1", "F 1420.0 410.0 395.0 10.0 5.0 P - - 0"]
    # Held still for 650 ms: the sheet's frame, 420 ms after the press, waited for the press and not for koto.
    still = run(["T 1000.0 200 340 P", "T 1650.0 203 341 R"], frames)
    assert still["overall"]["frames"] == 0 and still["actions"]["hold_frame_ms"] == 420.0
    # The same gap with the finger elsewhere after it is a freeze in a drag.
    moved = run(["T 1000.0 200 340 P", "T 1425.0 200 420 P", "T 1650.0 200 500 R"], frames)
    assert moved["overall"]["hitches"] == 1 and moved["overall"]["iv_max"] == 410.0
    # And so is one that a slow render made.
    slow = run(["T 1000.0 200 340 P", "T 1650.0 200 340 R"], [frames[0], "F 1420.0 410.0 10.0 390.0 5.0 P - - 0"])
    assert slow["overall"]["hitches"] == 1


def test_a_walk_that_left_its_path_is_reported(tmp_path):
    for prof in bench.PROFILES:
        _, txt = bench.build_scenario_text("session", prof)
        missing = scenarios.missing_log_lines(txt, "appearance: light in 70 ms\nnight: on in 5 ms\n")
        assert '^search: "ambe":' in missing and "^appearance: light in" not in missing
    run = {"order": [], "segments": {}, "overall": {}, "actions": {}, "touch": {}}
    agg = framestats.aggregate_runs([dict(run, astray=["^x"]), dict(run, astray=[])])
    assert agg["astray"] == ["^x"]


def test_the_equalizer_tile_has_a_setting_to_switch():
    files = bench.state_files("default", "/music", ["a.flac"])
    assert "eq.active=1\n" in files["settings.ini"] and "eq.on=0\n" in files["settings.ini"]
    name, kind, peq = files["eq/1.eq"].splitlines()
    assert (name, kind) == ("name=Benchmark", "kind=parametric")
    assert peq.startswith("peq=1:ls:80:") and peq.count(";") == 9
    assert "path=/music/a.flac\n" in files["state"]


class FakeR1:
    """bench's adb: what was sent, and a log and marks to pull. fail: a push of this file fails."""

    def __init__(self, log, fail=None):
        self.log, self.fail, self.sent = log, fail, []

    def adb(self, *args, check=True, timeout=180):
        args = [str(a) for a in args]
        self.sent.append(" ".join(args))
        out = ""
        if args[0] == "push" and args[-1] == self.fail:
            raise RuntimeError("no space")
        if args[0] == "pull":
            Path(args[2]).write_text("mark 1000.0 0.0 x\nmark 9000.0 8000.0 end\n" if "marks" in args[1] else self.log)
        elif "echo RUNNING" in args[-1]:
            out = "RUNNING"
        elif "echo YES" in args[-1]:
            out = "YES"
        elif "framelog: t0|" in args[-1]:
            out = "framelog: t0 1000.0"
        return subprocess.CompletedProcess(args, 0, out, "")


@pytest.mark.parametrize("end", ["well", "astray", "push fails"])
def test_bench_puts_the_r1_back_however_it_ends(tmp_path, monkeypatch, end):
    log = ["framelog: t0 1000.0", "F 16.3 16.3 1.0 2.0 9.0 R - - 0", "appearance: light in 70 ms",
           "appearance: dark in 70 ms", "night: on in 60 ms", "night: off in 60 ms", "dsp: rg=off eq=custom peq=1",
           'search: "ambe": 0 artists, 1 albums, 8 tracks, 20 ms']
    r1 = FakeR1("\n".join(log[:-1] if end == "astray" else log) + "\n",
                fail=bench.REMOTE_SCENARIO if end == "push fails" else None)
    monkeypatch.setattr(bench, "_adb", r1.adb)
    monkeypatch.setattr(bench.time, "sleep", lambda s: None)
    monkeypatch.setattr(bench.signal, "signal", lambda *a: None)
    monkeypatch.setattr(corpus, "ensure_device_corpus",
                        lambda *a, **k: {"hash": "h", "albums": 1, "tracks": 1, "queue_paths": ["a.flac"]})
    for name in ("koto", "touch"):
        (tmp_path / name).write_text("x")
    out = tmp_path / "out"
    monkeypatch.setattr(sys, "argv", ["bench.py", str(out), "--rounds", "1", "--modes", "flac", "--binary",
                                      str(tmp_path / "koto"), "--r1touch", str(tmp_path / "touch")])
    if end == "well":
        bench.main()
    else:
        with pytest.raises(SystemExit if end == "astray" else RuntimeError):
            bench.main()
    wiped = [i for i, s in enumerate(r1.sent) if "rm -rf" in s and bench.REMOTE_BIN in s and bench.REMOTE_TOUCH in s]
    started = [i for i, s in enumerate(r1.sent) if "nohup /usr/bin/koto.sh" in s]
    assert len(wiped) == len(started) == 1 and wiped[0] < started[0] == len(r1.sent) - 1
    if end == "push fails":
        return
    assert f"{bench.REMOTE_STATE}/eq/1.eq" in " ".join(r1.sent)
    astray = json.loads((out / "summary.json").read_text())["modes"]["flac"]["astray"]
    assert astray == (['^search: "ambe":'] if end == "astray" else [])
    assert not list(out.glob("_*"))


def test_compare_warns_on_env_mismatch_and_detects_regression(tmp_path):
    base = tmp_path / "base"
    cand = tmp_path / "cand"
    base.mkdir()
    cand.mkdir()

    base_meta = {
        "git_head": "abc1234",
        "binary_md5": "1111111122222222",
        "profile": "default",
        "settings_sha256": "aaa",
        "scenario": "session",
        "scenario_sha256": "sss",
        "library_mode": "corpus",
        "corpus_hash": "hhh",
        "touch_report_us": 10900,
        "touch_driver_md5": "e0b4cd2b",
        "no_pace": False,
    }
    cand_meta = dict(base_meta, git_head="def5678", profile="light")  # intentional profile mismatch

    seg_base = {
        "frames": 100, "missed": 2, "missed_pct": 2.0, "hitches": 0, "hitch_pct": 0.0,
        "fps": 60.5, "iv_med": 16.3, "iv_p95": 17.0, "iv_max": 32.0,
        "render_med": 5.0, "render_p95": 8.0, "render_max": 12.0,
        "before_med": 1.5, "before_p95": 3.0, "before_max": 5.0,
        "pan_med": 8.0, "lift_count": 4, "lift_med": 22.0, "lift_p95": 28.0, "lift_max": 30.0,
        "eng_avg": 0.1, "eng_overlap_pct": 2.0,
        "cf_frames": 0, "cf_draw_med": 0.0, "cf_draw_p95": 0.0, "cf_draw_max": 0.0,
        "cf_bare_pct": 0.0, "cf_hero_count": 0, "cf_hero_max": 0.0,
    }
    seg_cand = dict(seg_base, missed=8, missed_pct=8.0, hitches=2, render_p95=12.5)

    (base / "meta.json").write_text(json.dumps(base_meta))
    (cand / "meta.json").write_text(json.dumps(cand_meta))
    (base / "summary.json").write_text(json.dumps({
        "modes": {"flac": {"rounds": 2, "order": ["albums-browse"], "segments": {"albums-browse": seg_base}, "overall": seg_base}}
    }))
    (cand / "summary.json").write_text(json.dumps({
        "modes": {"flac": {"rounds": 2, "order": ["albums-browse"], "segments": {"albums-browse": seg_cand}, "overall": seg_cand}}
    }))

    report, regressed = compare.compare_dirs(base, cand, ["flac"], fail_miss_delta=3.0)
    assert "WARNING: MISMATCH profile" in report
    assert "[REGR]" in report
    assert regressed is True


def test_profiles_and_state_rendering():
    for prof in ("default", "swipe", "light", "heavy", "stress", "stress-swipe", "plain"):
        txt = bench.render_settings(prof)
        assert "setup.done=1\n" in txt
        assert "display.timeout=0\n" in txt
        assert "wifi.on=0\n" in txt
        assert "bt.on=0\n" in txt
        assert "audio.require_output=0\n" in txt

    assert "ui.np_open=mini\n" in bench.render_settings("default")
    assert "ui.np_open=swipe\n" in bench.render_settings("swipe")
    assert "ui.np_open=swipe\n" in bench.render_settings("stress-swipe")
    assert "display.appearance=light\n" in bench.render_settings("light")
    assert "cpanel.full=1\n" in bench.render_settings("heavy")
    stress_txt = bench.render_settings("stress")
    assert "cpanel.full=1\n" in stress_txt
    assert "cpanel.bg=blur\n" in stress_txt
    assert "cpanel.slider=bar\n" in stress_txt
    assert "cpanel.widgets=recent,most,listening,upnext\n" in stress_txt
    assert "albums.azstrip_autohide=0\n" in stress_txt
    assert "night.on=1\n" in stress_txt
    assert "nav.hero_morph=1\n" in stress_txt
    assert "ui.np=plain\n" in bench.render_settings("plain")

    st = bench.render_state("/data/mnt/sd_0/.koto-perf/music", corpus.queue_rel_paths(), volume=0)
    assert st.startswith("r1player-state 1\n")
    assert "volume=0\n" in st
    assert "repeat=1\n" in st
    assert f"count={len(corpus.QUEUE_ALBUM_INDICES)}\n" in st
    assert st.endswith("end\n")


def test_scenarios_exist_and_are_well_formed():
    valid_cmds = {"mark", "tap", "hold", "drag", "flick", "sdrag", "sflick", "key", "sleep", "repeat", "end", "p", "up"}
    for prof in ("default", "swipe", "stress", "stress-swipe"):
        for name in ("session", "quick"):
            sname, txt = bench.build_scenario_text(name, prof)
            assert sname == name
            marks = []
            for raw in txt.splitlines():
                line = raw.split("#", 1)[0].strip()
                if not line:
                    continue
                cmd = line.split()[0]
                assert cmd in valid_cmds, f"unknown r1touch cmd {cmd!r} in {name}/{prof}"
                if cmd == "mark":
                    marks.append(line.split()[1])
            assert marks[-1] == "end"
            real_marks = [m for m in marks if m not in ("gap", "end")]
            if name == "session":
                assert len(real_marks) == 14
                assert "cpanel-toggles" in real_marks
                assert "np-entry" in real_marks
                assert "history-stats" in real_marks
                assert "settings-browse" in real_marks
            else:
                assert len(real_marks) >= 6

    # Verify profile adaptation: mini pulls up from y=760, swipe drags left from x=410;
    # drop-down CP taps tiles at y=176, full-screen bar CP taps tiles at y=272.
    _, mini_txt = bench.build_scenario_text("session", "default")
    _, swipe_txt = bench.build_scenario_text("session", "swipe")
    _, stress_txt = bench.build_scenario_text("session", "stress")
    assert "sdrag 200 760 200 240 280" in mini_txt
    assert "sdrag 410 400 80 400 280" in swipe_txt
    assert "tap 78 176" in mini_txt
    assert "tap 78 272" in stress_txt


def test_corpus_spec_covers_alphabet_and_unique_queue_albums():
    letters = {title[0].upper() for title, _, _, _ in corpus.ALBUM_SPECS}
    assert len(letters) == 26
    assert len(corpus.ALBUM_SPECS) >= 60
    assert len(set(corpus.QUEUE_ALBUM_INDICES)) == len(corpus.QUEUE_ALBUM_INDICES) == 6
    assert len(corpus.corpus_spec_hash()) == 16


def test_record_converts_t_lines_to_r1touch_script():
    lines = [
        "T 1000.0 240 600 P",
        "T 1010.9 240 550 P",
        "T 1021.8 240 500 P",
        "T 1032.7 240 500 R",
        "T 1532.7 120 260 P",
        "T 1600.0 120 260 R",
    ]
    events = record.parse_t_lines(lines)
    script = record.touches_to_script(events)
    assert "p 0.0 240 600" in script
    assert "p 10.9 240 550" in script
    assert "up 32.7" in script
    assert "sleep 500" in script
    assert "p 0.0 120 260" in script
    assert "up 67.3" in script


def test_stress_db_and_user_db_population(tmp_path):
    import sqlite3

    # Build minimal schema-v12 library.db matching library.c, then populate with stress builder.
    db_path = tmp_path / "library.db"
    conn = sqlite3.connect(str(db_path))
    conn.executescript("""
        CREATE TABLE artists(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, name_key TEXT NOT NULL,
            tracks INTEGER NOT NULL DEFAULT 0, albums INTEGER NOT NULL DEFAULT 0);
        CREATE TABLE albums(id INTEGER PRIMARY KEY, identity TEXT NOT NULL UNIQUE, title TEXT NOT NULL,
            title_key TEXT NOT NULL, artist TEXT NOT NULL DEFAULT '', artist_key TEXT NOT NULL DEFAULT '',
            artist_id INTEGER, year INTEGER NOT NULL DEFAULT 0, tracks INTEGER NOT NULL DEFAULT 0,
            duration_ms INTEGER NOT NULL DEFAULT 0, format TEXT NOT NULL DEFAULT '', added INTEGER NOT NULL DEFAULT 0,
            cover_src TEXT NOT NULL DEFAULT '', cover_state INTEGER NOT NULL DEFAULT 0, color INTEGER NOT NULL DEFAULT 0);
        CREATE TABLE tracks(id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE, folder TEXT NOT NULL,
            mtime INTEGER NOT NULL, size INTEGER NOT NULL, title TEXT NOT NULL, artist TEXT NOT NULL,
            album_artist TEXT NOT NULL, album TEXT NOT NULL, genre TEXT NOT NULL, disc INTEGER NOT NULL,
            number INTEGER NOT NULL, year INTEGER NOT NULL, duration_ms INTEGER NOT NULL, rate INTEGER NOT NULL,
            bits INTEGER NOT NULL, channels INTEGER NOT NULL, codec TEXT NOT NULL, kbps INTEGER NOT NULL,
            is_book INTEGER NOT NULL, cover_offset INTEGER NOT NULL, cover_length INTEGER NOT NULL,
            cover_mime TEXT NOT NULL, title_key TEXT NOT NULL, album_id INTEGER NOT NULL, artist_id INTEGER NOT NULL,
            seen INTEGER NOT NULL, added INTEGER NOT NULL DEFAULT 0, genre_key TEXT NOT NULL DEFAULT '',
            rg_track_gain REAL, rg_track_peak REAL, rg_album_gain REAL, rg_album_peak REAL,
            series TEXT NOT NULL DEFAULT '', series_part TEXT NOT NULL DEFAULT '', series_key TEXT NOT NULL DEFAULT '',
            author_key TEXT NOT NULL DEFAULT '', series_num REAL);
        CREATE TABLE playlists(id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE, name TEXT NOT NULL,
            name_key TEXT NOT NULL, mtime INTEGER NOT NULL, size INTEGER NOT NULL, seen INTEGER NOT NULL, covers TEXT);
        CREATE TABLE meta(name TEXT PRIMARY KEY, value INTEGER NOT NULL);
        INSERT INTO meta VALUES('strip_articles', 1), ('summary_stale', 1), ('music_tracks', 0), ('music_artists', 0);
        CREATE TABLE genres(genre_key TEXT PRIMARY KEY, name TEXT NOT NULL, albums INTEGER NOT NULL);
        CREATE TABLE track_marks(place INTEGER PRIMARY KEY, title_key TEXT NOT NULL, path TEXT NOT NULL);
        PRAGMA user_version = 12;
    """)
    conn.close()

    covers = [(f"{i:016x}", 0x112233 + i) for i in range(corpus.STRESS_COVERS)]
    qinfo = [(p, 5_000_000, 1_700_000_000) for p in corpus._stress_queue_rel_paths()]
    albums_rows, tracks_rows = corpus._populate_stress_db(db_path, covers, qinfo)
    user_db = tmp_path / "user.db"
    corpus._populate_stress_user_db(user_db, albums_rows, tracks_rows)

    c = sqlite3.connect(str(db_path))
    assert c.execute("SELECT count(*) FROM tracks").fetchone()[0] == 30000
    assert c.execute("SELECT count(*) FROM albums").fetchone()[0] == 2500
    assert c.execute("SELECT count(*) FROM artists").fetchone()[0] == 500
    assert c.execute("SELECT count(*) FROM track_marks").fetchone()[0] == 30
    assert c.execute("SELECT value FROM meta WHERE name = 'music_tracks'").fetchone()[0] == 30000
    assert c.execute("SELECT value FROM meta WHERE name = 'summary_stale'").fetchone()[0] == 0
    assert c.execute("SELECT count(DISTINCT cover_src) FROM albums").fetchone()[0] == corpus.STRESS_COVERS
    c.close()

    u = sqlite3.connect(str(user_db))
    assert u.execute("PRAGMA user_version").fetchone()[0] == 2
    assert u.execute("SELECT count(*) FROM plays").fetchone()[0] == 2000
    assert u.execute("SELECT count(*) FROM play_log").fetchone()[0] == 2000
    assert u.execute("SELECT count(*) FROM listening WHERE kind = 0").fetchone()[0] == 30
    assert u.execute("SELECT count(*) FROM favourites").fetchone()[0] == 200
    assert u.execute("SELECT count(*) FROM favourite_albums").fetchone()[0] == 50
    u.close()

