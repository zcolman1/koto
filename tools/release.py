#!/usr/bin/env python3
"""A release's files for koto's own updates (Settings > System > Updates; spotify/src/net/update.rs).

  tools/release.py keygen
      Makes the private key the releases are signed with, once, and prints the public one, which goes into
      spotify/src/net/update.rs (KEY). Refuses to replace a key: a koto already installed takes only updates signed with
      the key it was built with, so without that key it can never be updated over Wi-Fi again. Keep a copy.
  tools/release.py sign --image build/koto.upt --version 0.10.0 --out build/release
      Writes <out>/r1.upt (the image) and <out>/update.txt (its version, size and SHA-256, signed). `make release` does
      this with the version of the tag HEAD is at.
  tools/release.py verify <dir>
      Checks <dir>/update.txt with the key in update.rs, and <dir>/r1.upt with it.

The key is $KOTO_UPDATE_KEY, else ~/.config/koto/update-key.pem: an Ed25519 key, never in the repository.
Needs the openssl command (3.0 or later).
"""
import argparse
import base64
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parents[1]
UPDATE_RS = REPO / "spotify/src/net/update.rs"
IMAGE_MAX = 64 << 20  # update.rs's
SPKI = bytes.fromhex("302a300506032b6570032100")  # what comes before an Ed25519 public key's 32 bytes in DER


def die(why):
    sys.exit(f"release: {why}")


def key_path():
    return Path(os.environ.get("KOTO_UPDATE_KEY") or Path.home() / ".config/koto/update-key.pem")


def openssl(*args):
    r = subprocess.run(["openssl", *map(str, args)], capture_output=True)
    if r.returncode:
        die(f"openssl {args[0]}: {r.stderr.decode(errors='replace').strip()}")
    return r.stdout


def public_of(key):
    return base64.b64encode(openssl("pkey", "-in", key, "-pubout", "-outform", "DER")[len(SPKI):]).decode()


def built_in():
    """The public key koto is built with."""
    return re.search(r'pub const KEY: &str = "([^"]*)";', UPDATE_RS.read_text())[1]


def sha256(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def signature_ok(signed, sig, public):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "text").write_bytes(signed)
        (tmp / "sig").write_bytes(sig)
        (tmp / "pub").write_bytes(SPKI + base64.b64decode(public))
        r = subprocess.run(["openssl", "pkeyutl", "-verify", "-rawin", "-pubin", "-keyform", "DER", "-inkey",
                            str(tmp / "pub"), "-in", str(tmp / "text"), "-sigfile", str(tmp / "sig")],
                           capture_output=True)
        return r.returncode == 0


def manifest(image, version, key):
    """update.txt's text for that image."""
    size = image.stat().st_size
    if not re.fullmatch(r"\d{1,5}\.\d{1,5}\.\d{1,5}", version):
        die(f"the version is {version}: koto takes only x.y.z")
    if not 0 < size <= IMAGE_MAX:
        die(f"{image} is {size} bytes")
    text = f"koto-update 1\nversion {version}\nsize {size}\nsha256 {sha256(image)}\n".encode()
    with tempfile.NamedTemporaryFile() as f:
        f.write(text)
        f.flush()
        sig = openssl("pkeyutl", "-sign", "-rawin", "-inkey", key, "-in", f.name)
    return text + b"signature " + base64.b64encode(sig) + b"\n"


def keygen():
    key = key_path()
    if key.exists():
        die(f"{key} is there already; its public key is {public_of(key)}")
    key.parent.mkdir(parents=True, exist_ok=True)
    pem = openssl("genpkey", "-algorithm", "ed25519")
    with open(os.open(key, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as f:
        f.write(pem)
    print(f"private key: {key} (keep a copy somewhere safe)\npublic key:  {public_of(key)}")


def sign(image, version, out):
    key = key_path()
    if not key.is_file():
        die(f"no key at {key} (tools/release.py keygen, or KOTO_UPDATE_KEY)")
    if public_of(key) != built_in():
        die(f"{key} is not the key koto is built with ({UPDATE_RS.relative_to(REPO)}): no koto would take this update")
    out.mkdir(parents=True, exist_ok=True)
    text = manifest(image, version, key)
    shutil.copyfile(image, out / "r1.upt")
    (out / "update.txt").write_bytes(text)
    verify(out)


def verify(out):
    text = (out / "update.txt").read_bytes()
    signed, sig = text.split(b"signature ")
    if not signature_ok(signed, base64.b64decode(sig), built_in()):
        die(f"{out}/update.txt: the signature is not koto's")
    said = dict(line.split(" ", 1) for line in signed.decode().splitlines())
    image = out / "r1.upt"
    if (str(image.stat().st_size), sha256(image)) != (said["size"], said["sha256"]):
        die(f"{image} is not the image update.txt is for")
    print(f"release: {out}/r1.upt and update.txt: koto {said['version']}, signed")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="do", required=True)
    sub.add_parser("keygen")
    s = sub.add_parser("sign")
    s.add_argument("--image", type=Path, required=True)
    s.add_argument("--version", required=True)
    s.add_argument("--out", type=Path, required=True)
    sub.add_parser("verify").add_argument("dir", type=Path)
    a = p.parse_args()
    if a.do == "keygen":
        keygen()
    elif a.do == "sign":
        sign(a.image, a.version, a.out)
    else:
        verify(a.dir)


if __name__ == "__main__":
    main()
