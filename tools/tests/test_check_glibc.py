import os
import subprocess
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "tools" / "check_glibc.sh"
STOCK_PLAYER = REPO / ".." / "analysis" / "rootfs" / "usr" / "bin" / "hiby_player"


def run(elf, env_extra=None):
    env = dict(os.environ, **(env_extra or {}))
    return subprocess.run([str(SCRIPT), str(elf), "2.22"], capture_output=True, text=True, env=env)


def test_fails_on_missing_file(tmp_path):
    assert run(tmp_path / "nope").returncode != 0


def test_fails_on_non_elf(tmp_path):
    f = tmp_path / "text"
    f.write_text("not an elf\n")
    assert run(f).returncode != 0


def test_fails_when_readelf_missing():
    assert run("/usr/bin/ls", {"READELF": "/nonexistent-readelf"}).returncode != 0


def test_fails_on_newer_glibc():
    r = run("/usr/bin/ls")
    assert r.returncode == 1 and "GLIBC_2.3" in r.stderr


def test_passes_stock_player():
    if not STOCK_PLAYER.is_file():
        pytest.skip("extracted stock rootfs not present")
    r = run(STOCK_PLAYER)
    assert r.returncode == 0 and r.stdout.startswith("ok:")
