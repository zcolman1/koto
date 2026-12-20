#!/usr/bin/env bash
# Check that the helper going into an image was built with the API keys: without them TIDAL stays "offline" and
# Last.fm gets no plays, and nothing else says so. The key files are gitignored, so a new worktree has none, and one
# copied with its old date does not make make rebuild the helper: the binary itself is searched.
#   tools/check_keys.sh <helper> <key file>...
# A key file has the id on line 1 and the secret on line 2. Neither is printed, or passed as an argument.
set -euo pipefail

python3 - "$@" <<'PYTHON'
import sys
from pathlib import Path
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305

binary = Path(sys.argv[1]).read_bytes()


def check(path):
    if not path.is_file():
        return "missing file (copy it from the main checkout, or make image ALLOW_NO_KEYS=1)"
    pair = path.read_bytes().replace(b" ", b"").replace(b"\r", b"").split(b"\n")[:2]
    if len(pair) != 2 or not all(pair):
        return "expected two nonempty lines"
    if any(value in binary for value in pair):
        return "plaintext credentials in helper"

    # Match the build.rs record, including the authentication tag.
    marker = f"R1{path.stem.upper()}-v1:".encode()
    for record in binary.split(marker)[1:]:
        if len(record) >= 44:
            cipher = ChaCha20Poly1305(record[:32])
            encrypted = cipher.encrypt(record[32:44], b"\n".join(pair), None)
            if record[44:].startswith(encrypted):
                return None
    return "missing or stale encrypted credentials"


bad = False
for name in sys.argv[2:]:
    error = check(Path(name))
    if error:
        print(f"image: {name}: {error}", file=sys.stderr)
        bad = True
sys.exit(int(bad))
PYTHON
