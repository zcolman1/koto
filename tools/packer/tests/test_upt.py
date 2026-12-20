import hashlib
import os
import shutil

import pytest

import upt


def test_write_chunks_builds_chain(tmp_path):
    img = tmp_path / "img"
    data = os.urandom(524288 * 2 + 1000)
    img.write_bytes(data)
    whole = upt.write_chunks(tmp_path, "rootfs.squashfs", img)
    assert whole == hashlib.md5(data).hexdigest()
    chunks = sorted(tmp_path.glob("rootfs.squashfs.*"))
    assert [c.name.split(".")[2] for c in chunks] == ["0000", "0001", "0002"]
    assert chunks[0].name.endswith(whole)
    assert chunks[1].name.endswith(hashlib.md5(chunks[0].read_bytes()).hexdigest())
    lst = (tmp_path / f"ota_md5_rootfs.squashfs.{whole}").read_text().split()
    assert lst == [hashlib.md5(c.read_bytes()).hexdigest() for c in chunks]
    assert not img.exists()


def test_verify_accepts_stock(stock_upt, tmp_path):
    assert upt.verify_ota_dir(upt.unpack_upt(stock_upt, tmp_path)) == []


def test_verify_rejects_tampered_chunk(stock_upt, tmp_path):
    ota = upt.unpack_upt(stock_upt, tmp_path)
    victim = sorted(ota.glob("rootfs.squashfs.0003.*"))[0]
    b = bytearray(victim.read_bytes())
    b[0] ^= 1
    victim.write_bytes(bytes(b))
    errors = upt.verify_ota_dir(ota)
    assert any("rootfs.squashfs" in e for e in errors)


def test_ota_update_roundtrip(stock_upt, tmp_path):
    ota = upt.unpack_upt(stock_upt, tmp_path)
    entries = upt.read_ota_update(ota)
    assert [e["img_name"] for e in entries] == ["xImage", "rootfs.squashfs"]
    assert entries[1]["img_size"] == 40103936
    before = (ota / "ota_update.in").read_text()
    upt.write_ota_update(ota, entries)
    assert (ota / "ota_update.in").read_text().split() == before.split()


def test_require_tools_names_missing_tool(monkeypatch):
    monkeypatch.setattr(shutil, "which", lambda n: None if n == "mksquashfs" else "/bin/x")
    with pytest.raises(upt.PackError, match="missing tool: mksquashfs .*squashfs-tools"):
        upt.require_tools(["7z", "mksquashfs"])
