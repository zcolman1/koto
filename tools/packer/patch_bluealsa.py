#!/usr/bin/env python3
"""The stock bluealsa offering HF indicators (docs/device-notes.md, "Headphone battery").

    python tools/packer/patch_bluealsa.py --stock ../r1-2.0.upt --out build/bluealsa/bluealsa

Takes /usr/bin/bluealsa (4.1.1) out of the stock image and changes one byte: the
audio gateway's HFP features word (config.hfp.features_rfcomm_ag in .data, read by
ba_adapter_get_hfp_features_ag) goes from 0xE0 to 0x4E0, adding bit 10, HF
indicators. Headphones that report their battery only that way (the EarFun Air Pro 4)
then send AT+BIND and AT+BIEV=2,<n>, which bluealsa hands to r1player through
RFCOMM1.Open (btstack.c's bts_at_answer). The byte is checked before it is changed,
and the file's md5 before and after, so any other bluealsa is refused.
"""

import argparse
import hashlib
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import upt  # noqa: E402
from upt import PackError  # noqa: E402

BINARY = "usr/bin/bluealsa"
STOCK_MD5 = "3ffc651fe795ea2fa3e3a0684f3ec6d0"
PATCHED_MD5 = "ab5139447c1306f93f4bb583fdbc0a39"
# (file offset, stock byte, new byte, what it is)
PATCHES = [
    (0x2F5F1, 0x00, 0x04, "AG features 0xE0 -> 0x4E0: + HF indicators (bit 10)"),
]


def patch(data):
    """The patched bluealsa from the stock one's bytes."""
    if hashlib.md5(data).hexdigest() != STOCK_MD5:
        raise PackError(f"{BINARY}: not the stock bluealsa (md5 {hashlib.md5(data).hexdigest()})")
    out = bytearray(data)
    for off, old, new, what in PATCHES:
        if out[off] != old:
            raise PackError(f"{BINARY}: byte 0x{off:x} is 0x{out[off]:02x}, want 0x{old:02x} ({what})")
        out[off] = new
    got = hashlib.md5(out).hexdigest()
    if got != PATCHED_MD5:
        raise PackError(f"{BINARY}: patched md5 {got}, want {PATCHED_MD5}")
    return bytes(out)


def stock_binary(stock, work):
    """The stock bluealsa's bytes, from the stock .upt's rootfs."""
    return upt.stock_file(stock, work, BINARY)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--stock", required=True, type=Path, help="stock r1.upt")
    ap.add_argument("--out", required=True, type=Path, help="patched bluealsa to write")
    args = ap.parse_args(argv)
    try:
        with tempfile.TemporaryDirectory(prefix="r1bluealsa-") as work:
            data = patch(stock_binary(args.stock, Path(work)))
    except PackError as e:
        print(f"patch_bluealsa: {e}", file=sys.stderr)
        return 2
    args.out.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.out.with_name(args.out.name + ".tmp")
    tmp.write_bytes(data)
    tmp.replace(args.out)
    print(f"patch_bluealsa: {args.out} ({PATCHED_MD5})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
