import hashlib

import pytest

import pack
import patch_bluealsa
import upt
from upt import PackError


def test_stock_bluealsa_patches_to_the_tested_one(stock_upt, tmp_path):
    data = patch_bluealsa.stock_binary(stock_upt, tmp_path)
    out = patch_bluealsa.patch(data)
    assert hashlib.md5(out).hexdigest() == patch_bluealsa.PATCHED_MD5
    assert [i for i, (a, b) in enumerate(zip(data, out)) if a != b] == [p[0] for p in patch_bluealsa.PATCHES]
    # The features word, little-endian: 0xE0 before, 0x4E0 after.
    assert int.from_bytes(data[0x2F5F0:0x2F5F4], "little") == 0xE0
    assert int.from_bytes(out[0x2F5F0:0x2F5F4], "little") == 0x4E0


def test_refuses_a_bluealsa_that_is_not_stock():
    with pytest.raises(PackError, match="not the stock bluealsa"):
        patch_bluealsa.patch(b"\0" * 209612)


def test_image_carries_the_patched_bluealsa(stock_upt, tmp_path):
    bin_ = tmp_path / "bluealsa"
    bin_.write_bytes(patch_bluealsa.patch(patch_bluealsa.stock_binary(stock_upt, tmp_path / "ex")))
    out = tmp_path / "r1.upt"
    pack.pack(stock_upt, out, [], None, tmp_path / "work", [f"{bin_}:{patch_bluealsa.BINARY}"])
    ota = upt.unpack_upt(out, tmp_path / "new")
    sqsh = tmp_path / "new.sqsh"
    upt.join_chunks(ota, "rootfs.squashfs", sqsh)
    upt.run(["unsquashfs", "-q", "-n", "-d", str(tmp_path / "root"), str(sqsh), patch_bluealsa.BINARY])
    assert (tmp_path / "root" / patch_bluealsa.BINARY).read_bytes() == bin_.read_bytes()
