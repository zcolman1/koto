import os
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
BATLOG = REPO / "tools" / "batlog.sh"
BATREPORT = REPO / "tools" / "batreport.py"

T0 = 1_700_000_000


def line(t, cap, uv, status="Discharging", usb=0, ac=0):
    return f"{t} {cap} {uv} {status} {usb} {ac}"


def hour_log():
    # 61 lines, one minute apart, 90 % / 4100000 uV down to 84 % / 3990000 uV
    out = []
    for i in range(61):
        cap = 90 - round(6 * i / 60)
        uv = 4100000 - round(110000 * i / 60)
        out.append(line(T0 + 60 * i, cap, uv))
    return out


def report(tmp_path, lines, *args):
    log = tmp_path / "bat.log"
    log.write_text("\n".join(lines) + "\n")
    return subprocess.run(
        [sys.executable, str(BATREPORT), str(log), *args],
        capture_output=True, text=True,
    )


def test_drain_over_an_hour(tmp_path):
    r = report(tmp_path, hour_log())
    assert r.returncode == 0, r.stderr
    assert "drain 6 pp, 110 mV over 1.00 h, 6.0 pp/h" in r.stdout
    assert "gap" not in r.stdout


def test_gap_of_seven_hours(tmp_path):
    lines = [line(T0 + 60 * i, 80, 3900000) for i in range(3)]
    lines += [line(T0 + 120 + 7 * 3600 + 60 * i, 78, 3850000) for i in range(3)]
    r = report(tmp_path, lines)
    assert r.returncode == 0, r.stderr
    gaps = [l for l in r.stdout.splitlines() if l.startswith("gap ")]
    assert len(gaps) == 1
    assert "(7.0 h)" in gaps[0]
    assert " -> " in gaps[0]


def test_from_to_cut_the_range(tmp_path):
    r = report(tmp_path, hour_log(), "--from", str(T0 + 600), "--to", str(T0 + 1800))
    assert r.returncode == 0, r.stderr
    assert "over 0.33 h" in r.stdout  # 20 minutes
    assert "drain 2 pp" in r.stdout


def test_malformed_line_is_skipped_with_a_warning(tmp_path):
    lines = hour_log()
    lines.insert(10, "garbage here")
    r = report(tmp_path, lines)
    assert r.returncode == 0, r.stderr
    assert "warning" in r.stderr
    assert "drain 6 pp, 110 mV over 1.00 h" in r.stdout


def test_batlog_writes_lines(tmp_path):
    ps = tmp_path / "ps"
    for name, files in {
        "battery": {"capacity": "87", "voltage_now": "4012000", "status": "Discharging"},
        "usb": {"online": "0"},
        "ac": {"online": "1"},
    }.items():
        (ps / name).mkdir(parents=True)
        for f, v in files.items():
            (ps / name / f).write_text(v + "\n")
    out = tmp_path / "out.log"
    env = dict(os.environ, BATLOG_PS=str(ps), BATLOG_PERIOD="0.2")
    p = subprocess.Popen(["sh", str(BATLOG), str(out)], env=env,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.0)
    p.kill()
    p.wait()
    rows = [l.split() for l in out.read_text().splitlines()]
    assert len(rows) >= 3
    for row in rows:
        assert len(row) == 6
        assert row[1:] == ["87", "4012000", "Discharging", "0", "1"]
