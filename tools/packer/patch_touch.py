#!/usr/bin/env python3
"""The stock touch driver with four bytes changed (docs/device-notes.md, "Touch rate").

    python tools/packer/patch_touch.py --stock ../r1-2.0.upt --out build/touch-driver/cst8xx_touch.ko

Takes /module_driver/cst8xx_touch.ko out of the stock image and changes:
  - the report rate: the interrupt handler passes on every panel frame, not every
    other one (`slti $3, $2, 2` -> 1): 92 reports a second instead of 46;
  - the wake: the chip's reset no longer spins 200 ms after it, and the chip-ID
    retry sleeps 50 ms, not 200 (the poll is what waits for the chip now).
Each byte is checked before it is changed, and the file's md5 before and after,
so any other stock driver is refused rather than patched blind.
"""

import argparse
import hashlib
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import upt  # noqa: E402
from upt import PackError  # noqa: E402

MODULE = "module_driver/cst8xx_touch.ko"
STOCK_MD5 = "5925e643c98c6f7b2150aa5afadce196"
PATCHED_MD5 = "ed602840b7d1ed24b992cb2330eab5b9"
# (file offset, stock byte, new byte, what it is)
PATCHES = [
    (0x97C, 0x02, 0x01, "irq handler: report when ++down >= 1 (was 2)"),
    (0xBF4, 0xC8, 0x00, "hyn_resume_work: reset post-wait 0 ms (was 200)"),
    (0xC38, 0xC8, 0x32, "hyn_resume_work: chip-ID retry msleep 50 (was 200)"),
    (0xC88, 0xC8, 0x32, "hyn_resume_work: chip-ID retry msleep 50 (was 200)"),
]


def patch(data):
    """The patched driver from the stock one's bytes."""
    if hashlib.md5(data).hexdigest() != STOCK_MD5:
        raise PackError(f"{MODULE}: not the stock driver (md5 {hashlib.md5(data).hexdigest()})")
    out = bytearray(data)
    for off, old, new, what in PATCHES:
        if out[off] != old:
            raise PackError(f"{MODULE}: byte 0x{off:x} is 0x{out[off]:02x}, want 0x{old:02x} ({what})")
        out[off] = new
    got = hashlib.md5(out).hexdigest()
    if got != PATCHED_MD5:
        raise PackError(f"{MODULE}: patched md5 {got}, want {PATCHED_MD5}")
    return bytes(out)


def stock_module(stock, work):
    """The stock driver's bytes, from the stock .upt's rootfs."""
    return upt.stock_file(stock, work, MODULE)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--stock", required=True, type=Path, help="stock r1.upt")
    ap.add_argument("--out", required=True, type=Path, help="patched cst8xx_touch.ko to write")
    args = ap.parse_args(argv)
    try:
        with tempfile.TemporaryDirectory(prefix="r1touch-") as work:
            data = patch(stock_module(args.stock, Path(work)))
    except PackError as e:
        print(f"patch_touch: {e}", file=sys.stderr)
        return 2
    args.out.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.out.with_name(args.out.name + ".tmp")
    tmp.write_bytes(data)
    tmp.replace(args.out)
    print(f"patch_touch: {args.out} ({PATCHED_MD5})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
