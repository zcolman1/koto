"""HiBy .upt firmware images: unpack, verify and rebuild the OTA md5 chain.

A .upt is an ISO9660 image holding ota_config.in and ota_v0/. Each image in
ota_v0/ (xImage, rootfs.squashfs) is split into 512 KiB chunks named
<name>.<NNNN>.<md5>: chunk 0000 carries the md5 of the whole image, chunk N
the md5 of chunk N-1. ota_md5_<name>.<whole md5> lists every chunk's md5 in
order, and ota_update.in records each whole image's size and md5.
"""

import hashlib
import re
import shutil
import subprocess
from pathlib import Path

CHUNK_SIZE = 524288

TOOL_PACKAGES = {
    "7z": "p7zip",
    "unsquashfs": "squashfs-tools",
    "mksquashfs": "squashfs-tools",
    "mkisofs": "cdrtools",
    "fakeroot": "fakeroot",
}

OTA_KEYS = ("img_type", "img_name", "img_size", "img_md5")


class PackError(Exception):
    pass


def require_tools(names):
    for name in names:
        if shutil.which(name) is None:
            raise PackError(f"missing tool: {name} (install {TOOL_PACKAGES.get(name, name)})")


def run(cmd, **kwargs):
    try:
        return subprocess.run(cmd, check=True, capture_output=True, text=True, **kwargs)
    except FileNotFoundError:
        raise PackError(f"missing tool: {cmd[0]} (install {TOOL_PACKAGES.get(cmd[0], cmd[0])})")
    except subprocess.CalledProcessError as e:
        raise PackError(f"{cmd[0]} failed (exit {e.returncode}): {e.stderr.strip() or e.stdout.strip()}")


def md5_file(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def unpack_upt(upt, dest):
    dest = Path(dest)
    dest.mkdir(parents=True, exist_ok=True)
    run(["7z", "x", str(upt), f"-o{dest}", "-y"])
    ota = dest / "ota_v0"
    if not ota.is_dir():
        raise PackError(f"{upt}: no ota_v0/ inside, not a HiBy firmware image")
    return ota


def _chunks(ota_dir, name):
    """Chunk files of `name` sorted by index, as (index, md5_suffix, path)."""
    pattern = re.compile(re.escape(name) + r"\.(\d{4})\.([0-9a-f]{32})$")
    found = []
    for p in Path(ota_dir).iterdir():
        m = pattern.match(p.name)
        if m:
            found.append((int(m.group(1)), m.group(2), p))
    return sorted(found)


def join_chunks(ota_dir, name, out):
    with open(out, "wb") as dst:
        for _, _, path in _chunks(ota_dir, name):
            with open(path, "rb") as src:
                shutil.copyfileobj(src, dst)


def write_chunks(ota_dir, name, image):
    ota_dir = Path(ota_dir)
    for _, _, old in _chunks(ota_dir, name):
        old.unlink()
    for old in ota_dir.glob(f"ota_md5_{name}.*"):
        old.unlink()

    whole = md5_file(image)
    sums = []
    previous = whole
    with open(image, "rb") as src:
        index = 0
        while True:
            data = src.read(CHUNK_SIZE)
            if not data:
                break
            (ota_dir / f"{name}.{index:04d}.{previous}").write_bytes(data)
            previous = hashlib.md5(data).hexdigest()
            sums.append(previous)
            index += 1
    (ota_dir / f"ota_md5_{name}.{whole}").write_text("".join(s + "\n" for s in sums))
    Path(image).unlink()
    return whole


def read_ota_update(ota_dir):
    entries = []
    current = None
    for line in (Path(ota_dir) / "ota_update.in").read_text().splitlines():
        key, sep, value = line.strip().partition("=")
        if not sep or key not in OTA_KEYS:
            continue
        if key == "img_type":
            current = {}
            entries.append(current)
        if current is None:
            raise PackError("ota_update.in: image field before img_type")
        current[key] = int(value) if key == "img_size" else value
    return entries


def write_ota_update(ota_dir, entries):
    lines = ["ota_version=0", ""]
    for e in entries:
        lines += [f"{k}={e[k]}" for k in OTA_KEYS]
        lines.append("")
    (Path(ota_dir) / "ota_update.in").write_text("\n".join(lines) + "\n")


def verify_ota_dir(ota_dir):
    ota_dir = Path(ota_dir)
    errors = []
    try:
        entries = read_ota_update(ota_dir)
    except (OSError, PackError, ValueError) as e:
        return [f"ota_update.in: {e}"]
    if not entries:
        return ["ota_update.in: no images listed"]

    for e in entries:
        name = e.get("img_name", "?")
        chunks = _chunks(ota_dir, name)
        if not chunks:
            errors.append(f"{name}: no chunks")
            continue
        indexes = [i for i, _, _ in chunks]
        if indexes != list(range(len(chunks))):
            errors.append(f"{name}: chunk numbering has gaps or duplicates")

        lists = list(ota_dir.glob(f"ota_md5_{name}.*"))
        if len(lists) != 1:
            errors.append(f"{name}: expected one ota_md5_{name}.* file, found {len(lists)}")
            continue
        whole_from_list_name = lists[0].name[len(f"ota_md5_{name}."):]
        listed = lists[0].read_text().split()

        h = hashlib.md5()
        size = 0
        expected_suffix = whole_from_list_name
        actual = []
        for index, suffix, path in chunks:
            data = path.read_bytes()
            h.update(data)
            size += len(data)
            if suffix != expected_suffix:
                errors.append(f"{name}: chunk {index:04d} is named {suffix}, chain expects {expected_suffix}")
            expected_suffix = hashlib.md5(data).hexdigest()
            actual.append(expected_suffix)

        if listed != actual:
            errors.append(f"{name}: md5 list does not match the chunks")
        whole = h.hexdigest()
        if whole != whole_from_list_name:
            errors.append(f"{name}: joined md5 {whole} != list file name {whole_from_list_name}")
        if whole != e.get("img_md5"):
            errors.append(f"{name}: joined md5 {whole} != img_md5 {e.get('img_md5')}")
        if size != e.get("img_size"):
            errors.append(f"{name}: joined size {size} != img_size {e.get('img_size')}")
    return errors


def build_iso(src, out):
    run(["mkisofs", "-o", str(out), "-J", "-r", str(src)])


def stock_file(stock, work, member):
    """The bytes of member (a path inside the rootfs, no leading /) from the stock .upt."""
    require_tools(["7z", "unsquashfs"])
    work = Path(work)
    ota = unpack_upt(Path(stock), work / "iso")
    sqsh = work / "rootfs.sqsh"
    join_chunks(ota, "rootfs.squashfs", sqsh)
    run(["unsquashfs", "-q", "-n", "-d", str(work / "root"), str(sqsh), member])
    return (work / "root" / member).read_bytes()
