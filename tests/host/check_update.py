#!/usr/bin/env python3
"""Host check: koto's own updates (update.c, r1net's update-check and update-get) against a local server laid out as
GitHub's releases, with update.txt signed by tools/release.py under a key of the check's own (R1NET_UPDATE_KEY).

Run from the repo root after `make host`. Needs mksquashfs and mkisofs (tests/fixtures/make_upt.py: an
image uptcheck passes). R1_BOOTMODE is a script that notes its argument,
and power_exec only logs on the host, so an install runs to its end: the next run of koto (R1_FAKE_VERSION) is the
start after recovery. `check_update.py check_saved ...` runs only the cases named.
"""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import threading
import time

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
import release  # noqa: E402

BIN = REPO / "build/host/koto"
NET = REPO / "build/host/r1net"
WIFI = "wifi-fake net Home -50 psk saved"
STATE = re.compile(r"^updatestate: phase=(\w+) version=(\S*) have=(\d+) size=(\d+) auto=(\d)$", re.M)
IMAGE = bytes(range(256)) * 4096  # 1 MiB; no firmware


class Server:
    """GitHub's two addresses for a release's files, through a redirect as GitHub's are."""

    def __init__(self, key):
        self.key = key
        self.version = "0.10.0"
        self.image = IMAGE
        self.text = None     # update.txt, None: 404
        self.slow = 0.0      # the seconds between the image's 32 KB pieces
        self.requests = []   # (path, range)
        srv = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def send(self, status, body=b"", **headers):
                self.send_response(status)
                for k, v in headers.items():
                    self.send_header(k.replace("_", "-"), v)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                for at in range(0, len(body), 32768):
                    self.wfile.write(body[at:at + 32768])
                    if srv.slow and len(body) > 32768:
                        time.sleep(srv.slow)

            def do_GET(self):
                rng = self.headers.get("Range")
                srv.requests.append((self.path, rng))
                try:
                    if self.path.startswith("/files/"):
                        body = srv.text if self.path.endswith("update.txt") else srv.image
                        at = int(rng[6:-1]) if rng else 0
                        if at:
                            self.send(206, body[at:], Content_Range=f"bytes {at}-{len(body) - 1}/{len(body)}")
                        else:
                            self.send(200, body)
                    elif self.path == "/latest/download/update.txt" and srv.text:
                        self.send(302, Location="/files/update.txt")
                    elif self.path == f"/download/v{srv.version}/r1.upt":
                        self.send(302, Location="/files/r1.upt")
                    else:
                        self.send(404)
                except OSError:
                    pass  # r1net was stopped

        self.http = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.http.serve_forever, daemon=True).start()
        self.url = f"http://127.0.0.1:{self.http.server_port}"

    def release(self, tmp, version="0.10.0", image=IMAGE):
        """That release is the latest."""
        f = tmp / "image"
        f.write_bytes(image)
        self.version, self.image = version, image
        self.text = release.manifest(f, version, self.key)


class Rig:
    def __init__(self, base):
        self.base = base
        self.key = base / "key.pem"
        self.key.write_bytes(release.openssl("genpkey", "-algorithm", "ed25519"))
        self.srv = Server(self.key)
        self.card = base / "card"
        self.koto = self.card / ".koto"
        self.koto.mkdir(parents=True)
        self.state = base / "state"
        self.state.mkdir()
        boot = base / "bootmode"
        boot.write_text(f'#!/bin/sh\necho "$1" >> {base}/booted\n')
        boot.chmod(0o755)
        dev = base / "mmcblk0p1"
        dev.touch()
        self.env = {k: v for k, v in os.environ.items() if not k.startswith(("R1_", "R1NET_"))}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                        R1_WIFI_FAKE="1", R1_LIBRARY_ROOT=str(self.card), R1_LIBRARY_DB=str(self.koto / "library.db"),
                        R1_STATE_DIR=str(self.state), R1_NET_BIN=str(NET), R1_POD_WIFI_LINGER_MS="300",
                        R1_BOOTMODE=str(boot), R1_UMOUNT_BIN="/bin/true", R1_FAKE_VERSION="0.9.0", R1NET_UPDATE_URL=self.srv.url,
                        R1NET_UPDATE_KEY=release.public_of(self.key))
        self.settings("update.auto=0\n")

    def settings(self, text):
        (self.state / "settings.ini").write_text("setup.done=1\n" + text)

    def pref(self, key):
        m = re.search(rf"^{re.escape(key)}=(.*)$", (self.state / "settings.ini").read_text(), re.M)
        return m[1] if m else None

    def booted(self):
        f = self.base / "booted"
        return f.read_text().split() if f.exists() else []

    def files(self):
        """What the updates have on the card."""
        return sorted([p.name for p in self.koto.iterdir() if "upt" in p.name] +
                      [p.name for p in self.card.iterdir() if p.name.lower() == "r1.upt"])

    def run(self, *script, wifi=WIFI, **env):
        path = self.base / "verify.txt"
        path.write_text("\n".join(["battery 80 0", "wait 300", *([wifi] if wifi else []), *script, "quit"]) + "\n")
        r = subprocess.run([str(BIN)], env=dict(self.env, R1_VERIFY=str(path), **env), text=True,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
        assert r.returncode == 0, f"exit {r.returncode}\n{r.stdout}"
        assert "verify: cannot read" not in r.stdout, r.stdout
        assert not re.search(r"^updatewait: .* timeout$|^tapon: none", r.stdout, re.M), r.stdout
        return r.stdout


def states(out):
    return STATE.findall(out)


def toasts(out):
    return re.findall(r"^(?:update|podcasts): toast: (.*)$", out, re.M)


CHECK = ["go settings", "wait 300", "tapon System", "wait 400", "tapon Updates"]
FETCH = ["updatewait found 15000", "wait 500", "tapon Download"]


def check_download_and_install(rig):
    """By hand, Wi-Fi off: found, its sheet opens by itself; downloaded, the install's sheet does; installed: r1.upt is
    the image, the person's own r1.upt waits. The next start, now that version, deletes it and puts theirs back."""
    from_packer(rig)
    (rig.card / "R1.UPT").write_bytes(b"the person's own")
    out = rig.run(*CHECK, *FETCH, "updatewait ready 20000", "updatestate", "wait 500", "tapon Install", "wait 3000")
    assert states(out)[-1][:2] == ("ready", "0.10.0"), out
    assert rig.booted() == ["Recovery"], (rig.booted(), out)
    assert (rig.card / "r1.upt").read_bytes() == rig.srv.image
    assert rig.files() == ["r1.upt", "r1.upt.kept"], rig.files()
    assert rig.pref("update.installing").startswith("0.10.0 "), out
    assert toasts(out) == [], toasts(out)

    out = rig.run("updatestate", R1_FAKE_VERSION="0.10.0")
    assert toasts(out) == ["koto updated to 0.10.0"], toasts(out)
    assert states(out)[-1][:2] == ("none", ""), out
    assert rig.files() == ["r1.upt"] and (rig.card / "r1.upt").read_bytes() == b"the person's own", rig.files()
    assert rig.pref("update.installing") == ""
    return "found, downloaded, installed; the card as it was after it"


def check_not_installed(rig):
    """Recovery did not install it, or was never reached (bootmode.sh fails): the image is an update to install again,
    the person's r1.upt is back."""
    from_packer(rig)
    (rig.card / "r1.upt").write_bytes(b"the person's own")
    rig.run(*CHECK, *FETCH, "updatewait ready 20000", "wait 500", "tapon Install", "wait 3000")
    out = rig.run("updatestate")  # still 0.9.0
    assert toasts(out) == ["The update wasn't installed"], toasts(out)
    assert states(out)[-1][:2] == ("ready", "0.10.0"), out
    assert rig.files() == ["r1.upt", "update-0.10.0.upt"], rig.files()
    assert (rig.card / "r1.upt").read_bytes() == b"the person's own"
    out = rig.run(*CHECK, "wait 500", "tapon Install", "wait 3000", R1_BOOTMODE="/bin/false")
    assert "bootmode.sh exited 1" in out, out
    out = rig.run("updatestate")
    assert states(out)[-1][:2] == ("ready", "0.10.0"), out
    assert (rig.card / "r1.upt").read_bytes() == b"the person's own"
    return "the image and the person's r1.upt both back, twice"


def check_changed_on_the_card(rig):
    """The downloaded image is another by the time it is installed, one uptcheck alone passes: refused, and gone."""
    from_packer(rig)
    rig.run(*CHECK, *FETCH, "updatewait ready 20000")
    image = rig.koto / "update-0.10.0.upt"
    data = bytearray(image.read_bytes())
    data[100] ^= 1  # before the ISO's first descriptor: no part of either image
    image.write_bytes(data)
    out = rig.run(*CHECK, "wait 500", "tapon Install", "wait 3000", "dump", "updatestate")
    assert "refused: its sha256 is " in out and "Nothing was installed." in out, out
    assert states(out)[-1][0] == "found", out
    assert rig.booted() == [] and rig.files() == [], (rig.booted(), rig.files())
    return "refused, nothing installed"


def check_refused_image(rig):
    """Signed and whole, but no R1 firmware: a sheet says so, nothing is moved, recovery is not set."""
    rig.srv.release(rig.base)
    (rig.card / "r1.upt").write_bytes(b"the person's own")
    out = rig.run(*CHECK, *FETCH, "updatewait ready 20000", "wait 500", "tapon Install", "wait 1500", "dump", "updatestate")
    assert "Can't update" in out and "Nothing was installed." in out, out
    assert states(out)[-1][0] == "found", out
    assert rig.booted() == [] and rig.files() == ["r1.upt"], rig.files()
    assert (rig.card / "r1.upt").read_bytes() == b"the person's own"
    return "the sheet, nothing installed"


def check_stop_and_go_on(rig):
    """A download stopped keeps what came, across a restart too, and goes on from there."""
    rig.srv.release(rig.base)
    rig.srv.slow = 0.05
    out = rig.run(*CHECK, *FETCH, "wait 700", "updatestate", "tapon Updates", "wait 400",
                  "tapon Stop the download", "updatewait found 5000", "updatestate")
    part = rig.koto / "update-0.10.0.upt.part"
    got = part.stat().st_size
    assert 0 < got < len(IMAGE), got
    assert int(states(out)[-1][2]) == got, (states(out), got)
    assert toasts(out) == [], toasts(out)
    rig.srv.slow = 0
    out = rig.run("updatestate", *CHECK, "wait 400", "tapon Download", "updatewait ready 15000")
    assert int(states(out)[0][2]) == got, out
    assert ("/files/r1.upt", f"bytes={got}-") in rig.srv.requests, rig.srv.requests
    assert (rig.koto / "update-0.10.0.upt").read_bytes() == IMAGE
    return f"stopped at {got} of {len(IMAGE)} bytes, resumed after a restart"


def check_answers(rig):
    """The toasts of a check by hand that finds nothing, and of what is not koto's."""
    srv = rig.srv
    out = rig.run(*CHECK, "updatewait none 15000", "updatestate")
    assert toasts(out) == ["No update found"], toasts(out)
    srv.release(rig.base, "0.9.0")
    out = rig.run(*CHECK, "updatewait none 15000", R1_FAKE_VERSION="0.9.0-34-gad0862c1")
    assert toasts(out) == ["koto is up to date"], toasts(out)
    srv.release(rig.base)
    srv.text = srv.text.replace(b"0.10.0", b"0.11.0")
    out = rig.run(*CHECK, "updatewait none 15000")
    assert toasts(out) == ["The update can't be trusted: its signature is wrong"], toasts(out)
    # Another image under the signed name: never on the card.
    srv.release(rig.base)
    srv.image = IMAGE[:-1] + b"x"
    out = rig.run(*CHECK, *FETCH, "updatewait downloading 5000", "updatewait found 15000", "updatestate")
    assert toasts(out) == ["The update was damaged on the way. Download it again."], toasts(out)
    assert rig.files() == [], rig.files()
    return "none, up to date, a wrong signature, another image"


def check_no_network(rig):
    """No network in range: said, and the check can be asked for again."""
    out = rig.run(*CHECK, "updatewait checking 1000", "updatewait none 40000", wifi=None)
    assert toasts(out) == ["No Wi-Fi"] and rig.srv.requests == [], out
    return "No Wi-Fi"


def check_by_itself(rig):
    """Wi-Fi connects: one look, kept, no toast, shown in Settings; not again within the day, nor with the switch off,
    nor by turning Wi-Fi on. A newer release later: the old image goes."""
    srv = rig.srv
    srv.release(rig.base)
    rig.settings("")
    out = rig.run("wait 1500", "updatestate")
    assert srv.requests == [] and states(out)[-1][0] == "none", srv.requests
    out = rig.run("wifi on", "updatewait found 15000", "go settings", "wait 300", "reveal Update available")
    assert toasts(out) == [] and re.search(r"^reveal: \d", out, re.M), out
    n = len(srv.requests)
    out = rig.run("updatestate", "wifi on", "wait 2000", "updatestate")
    assert len(srv.requests) == n and states(out)[0][:2] == ("found", "0.10.0"), out
    rig.run("wifi on", "wait 2500", "go settings", "wait 300", "tapon System", "wait 400", "tapon Updates",
            "wait 400", "tapon Download", "updatewait ready 15000")
    assert rig.files() == ["update-0.10.0.upt"], rig.files()
    n = len(srv.requests)
    srv.release(rig.base, "0.10.1")
    rig.settings("wifi.on=1\nupdate.auto=0\n")
    rig.run("wait 2000")
    assert len(srv.requests) == n, srv.requests[n:]
    rig.settings("wifi.on=1\nupdate.checked=1\n")
    out = rig.run("updatewait found 15000", "updatestate")
    assert states(out)[-1][:2] == ("found", "0.10.1") and rig.files() == [], (out, rig.files())
    return "once a day at a connect, quietly; the switch; the old image gone"


def from_packer(rig):
    """The latest release is an image uptcheck passes."""
    image = rig.base / "good.upt"
    subprocess.run([sys.executable, str(REPO / "tests/fixtures/make_upt.py"), str(image)], check=True, capture_output=True)
    rig.srv.release(rig.base, image=image.read_bytes())


def main():
    names = sys.argv[1:]
    cases = [f for n, f in globals().items() if n.startswith("check_") and (not names or n in names)]
    for case in cases:
        with tempfile.TemporaryDirectory(prefix="koto-update-") as tmp:
            print(f"ok: {case.__name__}: {case(Rig(Path(tmp)))}", flush=True)


if __name__ == "__main__":
    main()
