import os
from pathlib import Path
import subprocess

import pytest

import pack
import upt

OVERLAYS = Path(__file__).parents[1] / "overlays"


def listings(stock, out, tmp):
    """Unpack both images; return (old_listing, new_listing, ota_old, ota_new)."""
    ota_old = upt.unpack_upt(stock, tmp / "old")
    ota_new = upt.unpack_upt(out, tmp / "new")
    assert upt.verify_ota_dir(ota_new) == []
    for d in (ota_old, ota_new):
        upt.join_chunks(d, "rootfs.squashfs", d / "root.sqsh")
    return (pack.rootfs_listing(ota_old / "root.sqsh"), pack.rootfs_listing(ota_new / "root.sqsh"),
            ota_old, ota_new)


def test_unchanged_roundtrip_is_lossless(stock_upt, tmp_path):
    out = tmp_path / "r1.upt"
    pack.pack(stock_upt, out, [], None, tmp_path / "work")
    old_listing, new_listing, ota_old, ota_new = listings(stock_upt, out, tmp_path)
    assert new_listing == old_listing
    # the compatibility marker is stock's own, or there is none: the packer never adds one
    markers = [d / "ota_compatibility.in" for d in (ota_old, ota_new)]
    assert markers[0].exists() == markers[1].exists()
    if markers[0].exists():
        assert markers[0].read_bytes() == markers[1].read_bytes()
    # kernel untouched
    assert sorted(p.name for p in ota_new.glob("xImage.*")) == sorted(p.name for p in ota_old.glob("xImage.*"))


def test_preserves_stock_compatibility(stock_upt, tmp_path):
    ota = upt.unpack_upt(stock_upt, tmp_path / "iso")
    marker = b"compatibility=stock_value\n"
    (ota / "ota_compatibility.in").write_bytes(marker)
    stock = tmp_path / "stock.upt"
    upt.build_iso(ota.parent, stock)
    out = tmp_path / "r1.upt"
    pack.pack(stock, out, [], None, tmp_path / "work")
    rebuilt = upt.unpack_upt(out, tmp_path / "rebuilt")
    assert (rebuilt / "ota_compatibility.in").read_bytes() == marker


def test_adb_overlay_adds_only_s90adb(stock_upt, tmp_path):
    out = tmp_path / "r1.upt"
    pack.pack(stock_upt, out, [OVERLAYS / "adb"], None, tmp_path / "work")
    old_listing, new_listing, _, _ = listings(stock_upt, out, tmp_path)
    added = set(new_listing) - set(old_listing)
    assert len(added) == 1
    line = next(iter(added))
    assert "etc/init.d/S90adb" in line and line.startswith("-rwxr-xr-x root/root")
    assert set(old_listing) - set(new_listing) == set()


def test_koto_starts_adb_at_boot_only_when_switched_on(tmp_path):
    flag, calls, t90 = tmp_path / "enableadb", tmp_path / "calls", tmp_path / "T90adb"
    t90.write_text(f'#!/bin/sh\necho "$1" >> "{calls}"\n')
    t90.chmod(0o755)
    text = (OVERLAYS / "r1player/etc/init.d/S90adb").read_text()
    assert "/usr/data/enableadb" in text and "/etc/init.d/T90adb" in text
    script = tmp_path / "S90adb"
    script.write_text(text.replace("/usr/data/enableadb", str(flag)).replace("/etc/init.d/T90adb", str(t90)))
    upt.run(["sh", str(script), "start"])
    assert not calls.exists()
    flag.touch()
    upt.run(["sh", str(script), "stop"])
    assert not calls.exists()
    upt.run(["sh", str(script), "start"])
    assert calls.read_text() == "start\n"


STOCK_BT = "usr/libexec/koto/stock-bt-init"  # the Makefile's STOCK_BT_INIT


def test_r1player_overlay_lands(stock_upt, tmp_path):
    binary = tmp_path / "r1player"
    binary.write_bytes(b"\x7fELF fake")
    out = tmp_path / "r1.upt"
    pack.pack(stock_upt, out, [OVERLAYS / "r1player"], None, tmp_path / "work",
              stage_binaries=[f"{binary}:usr/bin/koto"], keep_stock=[f"etc/init.d/S80_bt_init:{STOCK_BT}"])
    old_listing, new_listing, ota_old, ota_new = listings(stock_upt, out, tmp_path)
    added = {pack._listing_path(l): l for l in set(new_listing) - set(old_listing)}
    removed = {pack._listing_path(l) for l in set(old_listing) - set(new_listing)}
    for name in ("usr/bin/koto", "usr/bin/koto.sh"):
        assert added[f"squashfs-root/{name}"].startswith("-rwxr-xr-x root/root"), name
    # koto starts its helpers by these paths: links to the one binary, which runs as the link's name
    for name in ("r1spot", "r1tidal", "r1send", "r1net"):
        link = added[f"squashfs-root/usr/bin/{name}"]
        assert link.startswith("lrwxrwxrwx root/root") and link.endswith(f"usr/bin/{name} -> r1helper"), link
    # Only the player and Bluetooth init scripts are replaced.
    init, bt = "squashfs-root/etc/init.d/S92_03_start_music_player", "squashfs-root/etc/init.d/S80_bt_init"
    assert removed == {init, bt}
    assert init in added and bt in added
    # ADB at boot only when it was switched on (Settings > System > ADB makes the file).
    assert added["squashfs-root/etc/init.d/S90adb"].startswith("-rwxr-xr-x root/root")
    # The stock boot script selects one of three images by theme.
    names = ["etc/logo.jpeg", "etc/logo1.jpeg", "etc/logo2.jpeg"]
    for ota in (ota_old, ota_new):
        upt.run(["unsquashfs", "-q", "-n", "-d", str(ota / "logos"), str(ota / "root.sqsh"), *names])
    for name in names:
        assert (ota_new / "logos" / name).read_bytes() == (ota_old / "logos" / name).read_bytes()
    for name in ("usr/bin/hiby_player", "usr/bin/hiby_player.sh"):
        assert f"squashfs-root/{name}" not in added and f"squashfs-root/{name}" not in removed
    # stock's S80_bt_init is kept for the stock player, as it was (mode, owner, size, bytes), under a name rcS
    # (/etc/init.d/S??*) never runs
    stock_bt = next(line for line in old_listing if pack._listing_path(line) == bt)
    kept = added[f"squashfs-root/{STOCK_BT}"]
    assert kept.split()[:3] == stock_bt.split()[:3], (kept, stock_bt)
    stock_bytes = upt.stock_file(stock_upt, tmp_path / "s", "etc/init.d/S80_bt_init")
    upt.run(["unsquashfs", "-q", "-n", "-d", str(tmp_path / "n"), str(ota_new / "root.sqsh"), STOCK_BT])
    assert (tmp_path / "n" / STOCK_BT).read_bytes() == stock_bytes
    assert b"/usr/bin/bt_init" in stock_bytes


def test_keep_stock_refuses_a_missing_file(stock_upt, tmp_path):
    with pytest.raises(upt.PackError, match="no etc/init.d/S99_none in the stock rootfs"):
        pack.pack(stock_upt, tmp_path / "x.upt", [], None, tmp_path / "work",
                  keep_stock=["etc/init.d/S99_none:usr/libexec/koto/none"])
    assert not (tmp_path / "x.upt").exists()


def test_drop_leaves_out_only_the_named_files(stock_upt, tmp_path):
    out = tmp_path / "r1.upt"
    drop = ["usr/bin/strace", "usr/lib/libdbus-1.so.3"]  # a file and a link
    pack.pack(stock_upt, out, [], None, tmp_path / "work", drop=drop)
    old_listing, new_listing, _, _ = listings(stock_upt, out, tmp_path)
    assert {pack._listing_path(l) for l in set(old_listing) - set(new_listing)} == {f"squashfs-root/{p}" for p in drop}
    assert set(new_listing) <= set(old_listing)


def test_the_command_line_passes_its_options_on(tmp_path, monkeypatch):
    seen = []
    monkeypatch.setattr(pack, "pack", lambda *args: seen.append(args) or 1)
    out = tmp_path / "x.upt"
    assert pack.main(["--stock", "s.upt", "--out", str(out), "--overlay", "ov", "--stage-binary", "a:b",
                      "--keep-stock", "c:d", "--drop", "e", "--drop", "f"]) == 0
    (stock, got_out, overlays, limit, _work, *rest), = seen
    assert (stock, got_out, overlays, limit) == (Path("s.upt"), out, [Path("ov")], 45_088_768)
    assert rest == [["a:b"], ["c:d"], ["e", "f"]]


@pytest.mark.parametrize("path", ["usr/bin/no-such-file", "usr/bin"])
def test_drop_refuses_what_is_not_a_stock_file(stock_upt, tmp_path, path):
    with pytest.raises(upt.PackError, match=f"no file {path} in the stock rootfs"):
        pack.pack(stock_upt, tmp_path / "x.upt", [], None, tmp_path / "work", drop=[path])
    assert not (tmp_path / "x.upt").exists()


@pytest.mark.parametrize("path", ["", ".", "/usr/bin/strace", "usr/../../x"])
def test_drop_refuses_paths_outside_the_rootfs(tmp_path, path):
    with pytest.raises(upt.PackError, match="bad --drop"):
        pack.pack(tmp_path / "missing.upt", tmp_path / "x.upt", [], None, tmp_path / "work", drop=[path])


@pytest.mark.parametrize("spec", ["/etc/init.d/S80_bt_init:usr/x", "etc/init.d/S80_bt_init:/usr/x",
                                  "../etc/S80:usr/x", "etc/S80:usr/../../x", "etc/S80"])
def test_keep_stock_refuses_paths_outside_the_rootfs(tmp_path, spec):
    with pytest.raises(upt.PackError, match="bad --keep-stock"):
        pack.pack(tmp_path / "missing.upt", tmp_path / "x.upt", [], None, tmp_path / "work", keep_stock=[spec])


def test_init_script_execs_koto():
    text = (OVERLAYS / "r1player/etc/init.d/S92_03_start_music_player").read_text()
    assert "PL01=/usr/bin/koto.sh" in text
    assert "hiby_player" not in text


@pytest.mark.parametrize("comm, waits", [("closing", 0), ("koto", 16)])
def test_init_stop_waits_for_koto_only(tmp_path, comm, waits):
    """pidof koto also finds koto's "closing" process, which draws on until init kills it."""
    log = tmp_path / "log"
    p = subprocess.Popen(["sh", "-c", f"printf {comm} >/proc/$$/comm; echo; read x"], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE)
    try:
        p.stdout.readline()
        for name, body in {"pidof": f"echo {p.pid}", "killall": "", "usleep": f'echo waited >>"{log}"'}.items():
            (tmp_path / name).write_text(f"#!/bin/sh\n{body}\n")
            (tmp_path / name).chmod(0o755)
        subprocess.run(["sh", OVERLAYS / "r1player/etc/init.d/S92_03_start_music_player", "stop"], check=True,
                       env={**os.environ, "PATH": f"{tmp_path}:{os.environ['PATH']}"})
    finally:
        p.communicate(b"\n")
    assert (log.read_text().count("waited") if log.exists() else 0) == waits


def test_refuses_non_r1_image(stock_upt, tmp_path, monkeypatch):
    monkeypatch.setattr(pack, "read_device_name", lambda root: "R3PROII")
    with pytest.raises(upt.PackError, match="not an R1 firmware"):
        pack.pack(stock_upt, tmp_path / "x.upt", [], None, tmp_path / "work")
    assert not (tmp_path / "x.upt").exists()


def test_refuses_rootfs_over_limit(stock_upt, tmp_path):
    with pytest.raises(upt.PackError, match="rootfs .* exceeds"):
        pack.pack(stock_upt, tmp_path / "x.upt", [], 1_000_000, tmp_path / "work")
    assert not (tmp_path / "x.upt").exists()


def test_keep_work_refuses_foreign_nonempty_dir(tmp_path):
    work = tmp_path / "kw"
    work.mkdir()
    precious = work / "precious"
    precious.write_text("mine")
    with pytest.raises(upt.PackError, match="not a packer work directory"):
        pack.pack(tmp_path / "missing.upt", tmp_path / "x.upt", [], None, work)
    assert precious.read_text() == "mine"


def test_overlay_through_directory_symlink_keeps_symlink(stock_upt, tmp_path):
    overlay = tmp_path / "ov"
    (overlay / "data").mkdir(parents=True)
    (overlay / "data" / "probe.txt").write_text("x")
    out = tmp_path / "r1.upt"
    pack.pack(stock_upt, out, [overlay], None, tmp_path / "work")
    _, new_listing, _, _ = listings(stock_upt, out, tmp_path)
    assert any(line.startswith("lrwxrwxrwx root/root") and line.endswith("squashfs-root/data -> usr/data")
               for line in new_listing)
    assert any(line.endswith("squashfs-root/usr/data/probe.txt") for line in new_listing)


def test_pack_refuses_image_that_loses_stock_entries(stock_upt, tmp_path, monkeypatch):
    monkeypatch.setattr(pack, "TAR_EXTRACT_OPTS", ["-xpf", "-"])  # without --keep-directory-symlink
    overlay = tmp_path / "ov"
    (overlay / "data").mkdir(parents=True)
    (overlay / "data" / "probe.txt").write_text("x")
    with pytest.raises(upt.PackError, match="stock entries changed"):
        pack.pack(stock_upt, tmp_path / "x.upt", [overlay], None, tmp_path / "work")
    assert not (tmp_path / "x.upt").exists()


def test_an_overlay_that_cannot_be_read_fails_the_pack(tmp_path):
    # Only the tar lines, without the stock image: sh would hide the first tar's failure in a pipe.
    overlay, root = tmp_path / "overlay", tmp_path / "root"
    overlay.mkdir()
    root.mkdir()
    (overlay / "good").write_text("x")
    script = pack._fakeroot_script("s", root, [overlay], "n")
    tars = "\n".join(line for line in script.splitlines() if line == "set -e" or line.startswith("tar "))
    assert subprocess.run(["sh", "-c", tars], capture_output=True).returncode == 0
    assert (root / "good").read_text() == "x"
    (overlay / "secret").write_text("x")
    (overlay / "secret").chmod(0)
    if os.access(overlay / "secret", os.R_OK):
        pytest.skip("running as root")
    assert subprocess.run(["sh", "-c", tars], capture_output=True).returncode != 0
