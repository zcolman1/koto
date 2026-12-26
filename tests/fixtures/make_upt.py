#!/usr/bin/env python3
"""A small .upt with the stock layout, for the update check's tests (test_uptcheck.c, check_settings.py).

    make_upt.py <out.upt> [--device R1] [--extra-part uboot] [--gzip] [--compat ID] [--no-config] [--long-name]

A made-up kernel (600 KB, two chunks) and a squashfs rootfs (LZO, as the stock one) holding
usr/resource/config.json with the given device and filler past 512 KiB (two chunks or more), cut into md5-chained
chunks by tools/packer/upt.py and put in an ISO by mkisofs. --extra-part lists a third part in ota_update.in;
--gzip makes the rootfs with gzip instead of LZO; --long-name gives config.json's directory entry a name of 2000
bytes, past what squashfs allows. <out.upt>.map lists where each file of ota_v0/ lies in the image
("<offset> <size> <name>" lines; the tests damage them). Needs mksquashfs and mkisofs.
"""

import argparse
import hashlib
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "packer"))
import upt  # noqa: E402


def stream(seed, n):
    """n pseudo-random bytes (incompressible: squashfs stores them)."""
    out = bytearray()
    block = seed.encode()
    while len(out) < n:
        block = hashlib.sha256(block).digest()
        out += block
    return bytes(out[:n])


def make(out, device="R1", extra_part=None, comp="lzo", compat=None, long_name=False):
    upt.require_tools(["mksquashfs", "mkisofs"])
    with tempfile.TemporaryDirectory(prefix="mkupt-") as tmp:
        tmp = Path(tmp)
        iso = tmp / "iso"
        ota = iso / "ota_v0"
        ota.mkdir(parents=True)
        (iso / "ota_config.in").write_text("current_version=0\n")
        (ota / "ota_v0.ok").write_text("\n")

        if compat is not None:
            (ota / "ota_compatibility.in").write_text(f"compatibility={compat}\n")

        root = tmp / "root"
        res = root / "usr" / "resource"
        res.mkdir(parents=True)
        config = [{"type": "slef", "version": 1},
                  {"type": "product", "company": "HiBy", "device": device, "version": "1.6", "ota_name": f"HiBy {device}"}]
        if device is not None:
            (res / "config.json").write_text(json.dumps(config, indent=4) + "\n")
        for i in range(40):  # a directory of more than one metadata block's names
            (res / f"icon_{i:03d}_with_a_long_name_to_fill_the_listing.png").write_bytes(stream(f"icon{i}", 300))
        (root / "usr" / "bin").mkdir()
        (root / "usr" / "bin" / "filler").write_bytes(stream("filler", 700_000))
        (root / "usr" / "lib.txt").write_text("compressible text, again and again. " * 4000)
        sqsh = tmp / "rootfs.squashfs"
        upt.run(["mksquashfs", str(root), str(sqsh), "-comp", comp, "-b", "131072", "-noappend", "-no-xattrs",
                 "-all-root", "-quiet", *(["-noI"] if long_name else [])])
        if long_name:  # -noI: the directory table is stored as it is; an entry's name follows its length - 1
            data = sqsh.read_bytes()
            entry = (len("config.json") - 1).to_bytes(2, "little") + b"config.json"
            assert data.count(entry) == 1
            sqsh.write_bytes(data.replace(entry, (1999).to_bytes(2, "little") + b"config.json"))
        kernel = tmp / "xImage"
        kernel.write_bytes(stream("kernel", 600_000))

        entries = []
        for typ, name, path in (("kernel", "xImage", kernel), ("rootfs", "rootfs.squashfs", sqsh)):
            size = path.stat().st_size
            whole = upt.write_chunks(ota, name, path)
            entries.append({"img_type": typ, "img_name": name, "img_size": size, "img_md5": whole})
        if extra_part:
            blob = tmp / extra_part
            blob.write_bytes(stream(extra_part, 1000))
            whole = upt.write_chunks(ota, extra_part, blob)
            entries.append({"img_type": extra_part, "img_name": extra_part, "img_size": 1000, "img_md5": whole})
        upt.write_ota_update(ota, entries)
        assert upt.verify_ota_dir(ota) == []
        upt.build_iso(iso, out)
        image = Path(out).read_bytes()
        lines = []
        for f in sorted(ota.iterdir()):
            data = f.read_bytes()
            at = image.find(data) if len(data) >= 16 else -1
            if at >= 0:
                lines.append(f"{at} {len(data)} {f.name}\n")
        Path(f"{out}.map").write_text("".join(lines))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", type=Path)
    ap.add_argument("--device", default="R1")
    ap.add_argument("--extra-part")
    ap.add_argument("--gzip", action="store_true")
    ap.add_argument("--compat")
    ap.add_argument("--no-config", action="store_true")
    ap.add_argument("--long-name", action="store_true")
    a = ap.parse_args(argv)
    try:
        make(a.out, None if a.no_config else a.device, a.extra_part, "gzip" if a.gzip else "lzo", a.compat,
             a.long_name)
    except upt.PackError as e:
        print(f"make_upt: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
