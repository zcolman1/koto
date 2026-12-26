#!/usr/bin/env python3
"""Rebuild an R1 firmware image from the stock .upt, optionally with overlays.

    python tools/packer/pack.py --stock ../r1-2.0.upt --out build/r1-adb.upt \
        --overlay tools/packer/overlays/adb

The rootfs is extracted, overlaid and repacked inside one fakeroot session so
owners, device nodes and symlinks survive. The kernel is carried across
byte-for-byte.
"""

import argparse
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import upt  # noqa: E402
from upt import PackError  # noqa: E402

# Matches the stock superblock (unsquashfs -s): LZO, 128 KiB blocks, no xattrs.
MKSQUASHFS_OPTS = ["-comp", "lzo", "-b", "131072", "-noappend", "-no-xattrs", "-quiet"]
ROOTFS = "rootfs.squashfs"
TOOLS = ["7z", "unsquashfs", "mksquashfs", "mkisofs", "fakeroot"]
# --keep-directory-symlink: the stock rootfs has directory symlinks (data ->
# usr/data, var/run, lib32...); without it tar replaces them with real
# directories. --no-overwrite-dir: existing directories keep their stock mode.
TAR_EXTRACT_OPTS = ["--no-overwrite-dir", "--keep-directory-symlink", "-xpf", "-"]
WORK_MARKER = ".r1pack-work"

LISTING_LINE = re.compile(r"^(\S+) (\S+)\s+(.+?) (\d{4}-\d\d-\d\d \d\d:\d\d) (.*)$")


def rootfs_listing(squashfs):
    """unsquashfs -lls without dates (and without sizes for directories), sorted."""
    out = upt.run(["unsquashfs", "-lls", "-n", str(squashfs)]).stdout
    lines = []
    for line in out.splitlines():
        m = LISTING_LINE.match(line)
        if not m:
            continue
        mode, owner, size, _date, path = m.groups()
        if mode.startswith("d"):
            lines.append(f"{mode} {owner} {path}")
        else:
            lines.append(f"{mode} {owner} {size.strip()} {path}")
    return sorted(lines)


def read_device_name(root):
    config = Path(root) / "usr/resource/config.json"
    try:
        items = json.loads(config.read_text())
    except (OSError, ValueError) as e:
        raise PackError(f"cannot read {config}: {e}")
    for item in items if isinstance(items, list) else []:
        if isinstance(item, dict) and "device" in item:
            return item["device"]
    raise PackError(f"{config}: no device entry")


def _relative_pair(spec, option):
    """The spec "SRC:DEST" as (SRC, DEST), DEST relative to the rootfs root."""
    src, sep, dest = spec.rpartition(":")
    if not sep or not src or not dest or dest.startswith("/") or ".." in Path(dest).parts:
        raise PackError(f"bad {option} {spec!r}: want SRC:DEST with DEST relative")
    return src, dest


def _keep_stock_pairs(specs):
    """Each --keep-stock "SRC:DEST" as (SRC, DEST), both relative to the rootfs root."""
    pairs = []
    for spec in specs:
        src, dest = _relative_pair(spec, "--keep-stock")
        if src.startswith("/") or ".." in Path(src).parts:
            raise PackError(f"bad --keep-stock {spec!r}: want SRC:DEST with SRC relative")
        pairs.append((src, dest))
    return pairs


def _drop_paths(specs):
    """Each --drop path, relative to the rootfs root."""
    for spec in specs:
        if not spec or spec.startswith("/") or ".." in Path(spec).parts or Path(spec) == Path("."):
            raise PackError(f"bad --drop {spec!r}: want a path relative to the rootfs")
    return [Path(spec).as_posix() for spec in specs]


def _fakeroot_script(sqsh, root, overlays, new_sqsh, keep_stock=(), drop=()):
    q = lambda p: "'" + str(p).replace("'", "'\\''") + "'"  # noqa: E731
    lines = ["set -e", f"unsquashfs -n -no-xattrs -d {q(root)} {q(sqsh)} >/dev/null"]
    # Stock files kept under a second name before the overlays replace them (stock's S80_bt_init, for the
    # stock player that koto.sh starts): mode and owner as stock's. A missing one fails the pack.
    for src, dest in keep_stock:
        s, d = Path(root) / src, Path(root) / dest
        lines.append(f"[ -f {q(s)} ] || {{ echo 'no {src} in the stock rootfs (--keep-stock)' >&2; exit 3; }}")
        lines.append(f"mkdir -p {q(d.parent)} && cp -p {q(s)} {q(d)}")
    # Stock files left out to fit the partition: files and links only, and each must be there.
    for path in drop:
        p = Path(root) / path
        lines.append(f"[ -f {q(p)} ] || [ -L {q(p)} ] || {{ echo 'no file {path} in the stock rootfs (--drop)' >&2; exit 3; }}")
    for path in drop:
        lines.append(f"rm {q(Path(root) / path)}")
    for overlay in overlays:
        # Overlay files belong to root on the device, whoever owns them here,
        # and directories that already exist keep their stock mode and owner.
        # Through a file, not a pipe: sh gives a pipe's last status only, so a file the first tar could not read
        # would be missing from the image without a word.
        tarball = Path(root).parent / "overlay.tar"
        lines.append(f"tar -C {q(overlay)} --owner=0 --group=0 -cf {q(tarball)} .")
        lines.append(f"tar -C {q(root)} {' '.join(TAR_EXTRACT_OPTS)} <{q(tarball)}")
    lines.append(f"mksquashfs {q(root)} {q(new_sqsh)} {' '.join(MKSQUASHFS_OPTS)} >/dev/null")
    return "\n".join(lines) + "\n"


def _rmtree(path):
    def make_writable_and_retry(func, p, _exc):
        parent = os.path.dirname(p)
        os.chmod(parent, os.stat(parent).st_mode | stat.S_IWUSR | stat.S_IXUSR)
        if os.path.isdir(p) and not os.path.islink(p):
            os.chmod(p, os.stat(p).st_mode | stat.S_IWUSR | stat.S_IXUSR)
        func(p)

    if Path(path).exists():
        shutil.rmtree(path, onexc=make_writable_and_retry)


def _prepare_work(work):
    """Empty `work` for a new run, but only if it is ours or already empty."""
    if work.exists():
        if any(work.iterdir()) and not (work / WORK_MARKER).exists():
            raise PackError(f"{work} is not a packer work directory (not empty, no {WORK_MARKER}); "
                            "refusing to delete it")
        _rmtree(work)
    work.mkdir(parents=True)
    (work / WORK_MARKER).touch()


def _listing_path(line):
    """The path of a rootfs_listing line, without a symlink's target."""
    path = line[line.index("squashfs-root"):]
    return path.split(" -> ", 1)[0]


def _check_stock_entries_kept(old_sqsh, new_sqsh, overlays, drop=()):
    """Every stock entry must survive unchanged, unless it is dropped or an overlay ships a
    file at that exact path (overlay directories never excuse a change)."""
    replaced = {"squashfs-root/" + path for path in drop}
    for overlay in overlays:
        for f in Path(overlay).rglob("*"):
            if not f.is_dir() or f.is_symlink():
                replaced.add("squashfs-root/" + f.relative_to(overlay).as_posix())
    new = set(rootfs_listing(new_sqsh))
    lost = [line for line in rootfs_listing(old_sqsh) if line not in new and _listing_path(line) not in replaced]
    if lost:
        raise PackError(f"stock entries changed by overlays ({len(lost)}): " + "; ".join(lost[:5]))


def _stage_binaries(specs, stage):
    """Copy each "SRC:DEST" (DEST relative to the rootfs root) into `stage`, mode 0755."""
    for spec in specs:
        src, dest = _relative_pair(spec, "--stage-binary")
        if not Path(src).is_file():
            raise PackError(f"--stage-binary source is not a file: {src}")
        target = stage / dest
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, target)
        target.chmod(0o755)


def pack(stock, out, overlays, max_rootfs_bytes, work, stage_binaries=(), keep_stock=(), drop=()):
    stock, out, work = Path(stock), Path(out), Path(work)
    keep = _keep_stock_pairs(keep_stock)
    drop = _drop_paths(drop)
    upt.require_tools(TOOLS)
    for overlay in overlays:
        if not Path(overlay).is_dir():
            raise PackError(f"overlay is not a directory: {overlay}")

    _prepare_work(work)
    if stage_binaries:
        stage = work / "stage"
        stage.mkdir()
        _stage_binaries(stage_binaries, stage)
        overlays = [*overlays, stage]
    iso_dir = work / "iso"
    ota = upt.unpack_upt(stock, iso_dir)
    errors = upt.verify_ota_dir(ota)
    if errors:
        raise PackError("stock image fails verification: " + "; ".join(errors))

    sqsh = work / "stock.sqsh"
    upt.join_chunks(ota, ROOTFS, sqsh)
    root = work / "root"
    new_sqsh = work / "rootfs.new"
    script = work / "repack.sh"
    script.write_text(_fakeroot_script(sqsh, root, [Path(o).resolve() for o in overlays], new_sqsh, keep, drop))
    upt.run(["fakeroot", "--", "sh", str(script)])

    _check_stock_entries_kept(sqsh, new_sqsh, overlays, drop)

    device = read_device_name(root)
    if device != "R1":
        raise PackError(f"not an R1 firmware: device={device}")

    size = new_sqsh.stat().st_size
    if max_rootfs_bytes is not None and size > max_rootfs_bytes:
        raise PackError(f"rootfs {size} bytes exceeds limit {max_rootfs_bytes}")

    whole = upt.write_chunks(ota, ROOTFS, new_sqsh)
    entries = upt.read_ota_update(ota)
    for e in entries:
        if e["img_name"] == ROOTFS:
            e["img_size"], e["img_md5"] = size, whole
    # ota_compatibility.in is the stock image's own (2.0 has it), never added: it tells factory 2.0 recovery that
    # the image handles every R1 revision. One based on 1.6 doesn't (no X1600EN/HN power rail, no AIC8800 radio).
    upt.write_ota_update(ota, entries)
    errors = upt.verify_ota_dir(ota)
    if errors:
        raise PackError("rebuilt image fails verification: " + "; ".join(errors))

    tmp_out = out.with_name(out.name + ".tmp")
    out.parent.mkdir(parents=True, exist_ok=True)
    try:
        upt.build_iso(iso_dir, tmp_out)
        tmp_out.replace(out)
    finally:
        tmp_out.unlink(missing_ok=True)
    return size


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--stock", required=True, type=Path, help="stock r1.upt")
    ap.add_argument("--out", required=True, type=Path, help="image to write")
    ap.add_argument("--overlay", action="append", default=[], type=Path,
                    help="directory copied over the rootfs root (repeatable)")
    ap.add_argument("--stage-binary", action="append", default=[], metavar="SRC:DEST",
                    help="copy file SRC to DEST in the rootfs (relative path), mode 0755 (repeatable)")
    ap.add_argument("--keep-stock", action="append", default=[], metavar="SRC:DEST",
                    help="copy the stock rootfs's SRC to DEST (both relative) before the overlays (repeatable)")
    ap.add_argument("--drop", action="append", default=[], metavar="PATH",
                    help="leave the stock rootfs's file or link PATH (relative) out of the image (repeatable)")
    # mtd2 is 45 MiB; 2 MiB is kept back for NAND bad blocks (docs/device-notes.md).
    ap.add_argument("--max-rootfs-bytes", type=int, default=45_088_768)
    ap.add_argument("--keep-work", type=Path, default=None, help="work directory to keep for inspection")
    args = ap.parse_args(argv)

    work = args.keep_work or Path(tempfile.mkdtemp(prefix="r1pack-", dir=args.out.parent if args.out.parent.exists() else None))
    try:
        size = pack(args.stock, args.out, args.overlay, args.max_rootfs_bytes, work, args.stage_binary,
                    args.keep_stock, args.drop)
    except PackError as e:
        print(f"pack: {e}", file=sys.stderr)
        return 2
    finally:
        if args.keep_work is None:
            _rmtree(work)
    print(f"pack: wrote {args.out} (rootfs {size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
