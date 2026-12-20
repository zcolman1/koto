import hashlib

import pytest

import pack
import patch_touch
import upt
from upt import PackError


def test_stock_driver_patches_to_the_tested_one(stock_upt, tmp_path):
    data = patch_touch.stock_module(stock_upt, tmp_path)
    out = patch_touch.patch(data)
    assert hashlib.md5(out).hexdigest() == patch_touch.PATCHED_MD5
    assert [i for i, (a, b) in enumerate(zip(data, out)) if a != b] == [p[0] for p in patch_touch.PATCHES]


def test_refuses_a_driver_that_is_not_stock():
    with pytest.raises(PackError, match="not the stock driver"):
        patch_touch.patch(b"\0" * 73072)


def test_image_carries_the_patched_driver(stock_upt, tmp_path):
    ko = tmp_path / "cst8xx_touch.ko"
    ko.write_bytes(patch_touch.patch(patch_touch.stock_module(stock_upt, tmp_path / "ex")))
    out = tmp_path / "r1.upt"
    pack.pack(stock_upt, out, [], None, tmp_path / "work", [f"{ko}:{patch_touch.MODULE}"])
    ota = upt.unpack_upt(out, tmp_path / "new")
    sqsh = tmp_path / "new.sqsh"
    upt.join_chunks(ota, "rootfs.squashfs", sqsh)
    upt.run(["unsquashfs", "-q", "-n", "-d", str(tmp_path / "root"), str(sqsh), patch_touch.MODULE])
    assert (tmp_path / "root" / patch_touch.MODULE).read_bytes() == ko.read_bytes()
