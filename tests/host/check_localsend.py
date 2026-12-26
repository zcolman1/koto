#!/usr/bin/env python3
"""Host check: LocalSend end to end with the real host r1send (R1_LSEND_IP=127.0.0.1, a free port, no multicast).
A Python sender posts prepare-upload from a thread while the verify script opens the LocalSend page and answers the
accept sheet (sheettap); then it uploads. Cases: accept (two files, one in Album/, into the default LocalSend
folder: on the card, no part left, a rescan started), skip (a file already on the card, "If a file exists" set to
Skip on the sheet: only the new file gets a token and the old one is untouched), decline (403), cancel mid-upload (parts gone), the sender gone
before an answer (the sheet closes, a late Accept finds nothing), the sender gone just as Accept went out (a stub
helper: the session ends as the sender's cancel), the helper lost mid-transfer (a stub: the result counts the files
received, not those settled), the page's lines (a stub: "1 file", no name before the first PROGRESS), koto
quitting mid-upload (r1send deletes the part before it exits), and leaving the page mid-transfer and coming back
(the same session, one helper, which stops once the page is hidden after the end), the screen off with the page
open and idle (the helper stops, standby follows, the wake starts it again), the screen off with an offer
unanswered (a stub: the helper stops, the offer goes) and the screen off mid-transfer (kept until the end, then
stopped; the result shows at the wake). No pixel assertions.

Run from the repo root after `make host` (build/host/koto and build/host/r1send). Each case runs in a rig of
its own (state directory, card, port), side by side; `check_localsend.py case_accept ...` runs only those named.
"""
from concurrent.futures import ThreadPoolExecutor
import http.client
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/koto"
HELPER = REPO / "build/host/r1send"
API = "/api/localsend/v2"
INFO = {"alias": "Pixel 8", "version": "2.1", "deviceModel": "Pixel", "deviceType": "mobile", "fingerprint": "x",
        "port": 53317, "protocol": "https", "download": False}
OPEN = ["go more", "wait 300", "tap 240 236", "wait 400", "lswait waiting 5000", "lswait offer 5000"]
BACK = ["drag 20 400 400 400 200", "wait 600"]  # the edge swipe: back to More (LocalSend's row opens it)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def parts(root):
    """The .part files anywhere under root (they are dotfiles)."""
    return [os.path.join(d, f) for d, _, fs in os.walk(root) for f in fs if f.endswith(".part")]


class Rig:
    """One case's state directory, card and port, and the koto run with a sender beside it."""

    def __init__(self, base):
        self.base = base
        self.card = base / "card"
        self.card.mkdir()
        self.state = base / "state"
        self.state.mkdir()
        (self.state / "settings.ini").write_text("setup.done=1\n")
        self.port = free_port()
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1",
                        R1_LIBRARY_ROOT=str(self.card), R1_LIBRARY_DB=str(base / "db/library.db"),
                        R1_STATE_DIR=str(self.state), R1_LSEND_BIN=str(HELPER), R1_LSEND_IP="127.0.0.1",
                        R1_LSEND_PORT=str(self.port), R1_LSEND_NO_MULTICAST="1", R1SEND_IDLE_MS="1500")
        # Not this computer's own charger: on a laptop that is plugged in, koto never goes to standby.
        self.env["R1_POWER_SUPPLY"] = str(REPO / "tests/fixtures/power_supply/discharging")

    def conn(self, timeout=30):
        return http.client.HTTPConnection("127.0.0.1", self.port, timeout=timeout)

    def prepare_body(self, files):
        return json.dumps({"info": INFO, "files": {
            fid: {"id": fid, "fileName": name, "size": len(data), "fileType": "application/octet-stream"}
            for fid, (name, data) in files.items()}}).encode()

    def wait_listening(self, limit=15):
        """Until the helper takes connections (the page starts it once the script opens it)."""
        end = time.monotonic() + limit
        while time.monotonic() < end:
            try:
                with socket.create_connection(("127.0.0.1", self.port), timeout=1):
                    return
            except OSError:
                time.sleep(0.05)
        raise AssertionError("r1send never listened")

    def prepare(self, files):
        """POST prepare-upload; blocks until the sheet is answered. (status, reply json or None)."""
        self.wait_listening()
        c = self.conn()
        c.request("POST", f"{API}/prepare-upload", body=self.prepare_body(files),
                  headers={"Content-Type": "application/json"})
        r = c.getresponse()
        body = r.read()
        c.close()
        return r.status, json.loads(body) if r.status == 200 and body else None

    def upload(self, reply, fid, data, chunk=0, pause=0.0, during=None):
        """POST upload of one file; with chunk, data goes chunk bytes at a time, pause seconds apart (during(sent) is
        called after each). The status, or the error that broke the upload."""
        q = urllib.parse.urlencode({"sessionId": reply["sessionId"], "fileId": fid, "token": reply["files"][fid]})
        c = self.conn()
        try:
            c.putrequest("POST", f"{API}/upload?{q}")
            c.putheader("Content-Length", str(len(data)))
            c.putheader("Content-Type", "application/octet-stream")
            c.endheaders()
            step = chunk or len(data)
            for at in range(0, len(data), step):
                c.send(data[at:at + step])
                if during:
                    during(at + step)
                if pause:
                    time.sleep(pause)
            r = c.getresponse()
            r.read()
            return r.status
        except (OSError, http.client.HTTPException) as e:
            return type(e).__name__
        finally:
            c.close()

    def run(self, script, sender):
        """Runs koto on the script while sender(rig) runs in a thread; (log, sender's result)."""
        path = self.state / "verify.txt"
        path.write_text("\n".join(["wait 400", *script, "quit"]) + "\n")
        result, error = {}, []

        def side():
            try:
                result["v"] = sender(self)
            except Exception as e:  # reported with the log below
                error.append(e)

        t = threading.Thread(target=side, daemon=True)
        t.start()
        r = subprocess.run([str(BIN)], env=dict(self.env, R1_VERIFY=str(path)), text=True, capture_output=True,
                           timeout=90)
        t.join(30)
        log = r.stdout + r.stderr
        assert r.returncode == 0, log
        assert not t.is_alive(), "the sender is still running\n" + log
        assert not error, f"sender: {error[0]!r}\n{log}"
        return log, result.get("v")

    def run_streamed(self, script, sender):
        """Like run, but koto's output is read line by line as it comes; sender(rig, seen) gets seen(text, secs),
        which waits for a line containing text (AssertionError if it never shows up)."""
        path = self.state / "verify.txt"
        path.write_text("\n".join(["wait 400", *script, "quit"]) + "\n")
        lines, cond = [], threading.Condition()
        result, error = {}, []

        def seen(text, secs=10):
            end = time.monotonic() + secs
            with cond:
                while not any(text in ln for ln in lines):
                    left = end - time.monotonic()
                    if left <= 0:
                        raise AssertionError(f"never saw {text!r} in koto's output")
                    cond.wait(left)

        p = subprocess.Popen([str(BIN)], env=dict(self.env, R1_VERIFY=str(path)), text=True, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT)

        def read():
            for ln in p.stdout:
                with cond:
                    lines.append(ln)
                    cond.notify_all()

        def side():
            try:
                result["v"] = sender(self, seen)
            except Exception as e:  # reported with the log below
                error.append(e)

        rt = threading.Thread(target=read, daemon=True)
        t = threading.Thread(target=side, daemon=True)
        rt.start()
        t.start()
        try:
            rc = p.wait(timeout=90)
        except subprocess.TimeoutExpired:
            p.kill()
            rc = p.wait()
        rt.join(10)
        t.join(30)
        log = "".join(lines)
        assert rc == 0, log
        assert not t.is_alive(), "the sender is still running\n" + log
        assert not error, f"sender: {error[0]!r}\n{log}"
        return log, result.get("v")


def lsstates(log):
    """Each lsstate line as a dict (phase, helper, files, bytes, result)."""
    return [dict(phase=m[0], helper=int(m[1]), files=m[2], bytes=m[3], result=m[4]) for m in
            re.findall(r"^lsstate: phase=(\S+) helper=(\d) files=(\S+) bytes=(\S+) result=(.*)$", log, re.M)]


def case_accept(rig):
    flac = os.urandom(300 * 1024)
    files = {"f1": ("x.txt", b"Filter 1: ON PK Fc 100 Hz Gain 1 dB Q 1\n"), "f2": ("Album/01.flac", flac)}

    def sender(rig):
        status, reply = rig.prepare(files)
        assert status == 200, status
        return [rig.upload(reply, fid, data) for fid, (_, data) in files.items()]

    log, statuses = rig.run([*OPEN, "sheettap Accept", "lswait finished 10000", "lsstate"], sender)
    assert "sheettap: ok" in log and "lswait: finished ok" in log, log
    assert statuses == [200, 200], statuses
    dest = rig.card / "LocalSend"
    assert (dest / "x.txt").read_bytes() == files["f1"][1]
    assert (dest / "Album" / "01.flac").read_bytes() == flac
    assert not parts(rig.card), parts(rig.card)
    assert "localsend: library scan started" in log, log
    st = lsstates(log)[-1]
    assert st["result"] == "Received 2 files", st


def case_skip(rig):
    old, new = b"old\n", b"new\n"
    dest = rig.card / "LocalSend"
    dest.mkdir()
    (dest / "a.txt").write_bytes(old)
    files = {"f1": ("a.txt", b"other\n"), "f2": ("b.txt", new)}

    def sender(rig):
        status, reply = rig.prepare(files)
        assert status == 200, status
        assert sorted(reply["files"]) == ["f2"], reply
        return rig.upload(reply, "f2", new)

    log, status = rig.run([*OPEN, "sheettap If a file exists", "sheettap Skip", "sheettap Accept",
                           "lswait finished 10000", "lsstate"], sender)
    assert log.count("sheettap: ok") == 3, log
    assert status == 200, status
    assert (dest / "a.txt").read_bytes() == old
    assert (dest / "b.txt").read_bytes() == new
    assert lsstates(log)[-1]["result"] == "Received 1 file, 1 skipped", lsstates(log)


def case_decline(rig):
    def sender(rig):
        return rig.prepare({"f1": ("x.txt", b"hello\n")})[0]

    log, status = rig.run([*OPEN, "sheettap Decline", "lswait waiting 5000", "lsstate"], sender)
    assert "sheettap: ok" in log and "lswait: waiting ok" in log, log
    assert status == 403, status
    assert lsstates(log)[-1]["phase"] == "waiting", lsstates(log)
    assert not (rig.card / "LocalSend").exists() or not any((rig.card / "LocalSend").iterdir())


def case_cancel(rig):
    big = os.urandom(512 * 1024)
    seen = []

    def sender(rig):
        status, reply = rig.prepare({"f1": ("big.bin", big)})
        assert status == 200, status

        def during(sent):  # the part is on the card while the upload runs
            if not seen and sent >= 64 * 1024:
                seen.extend(parts(rig.card))
        return rig.upload(reply, "f1", big, chunk=8192, pause=0.05, during=during)

    log, status = rig.run([*OPEN, "sheettap Accept", "lswait receiving 5000", "wait 1200", "lsact cancel",
                           "lswait finished 5000", "lsstate"], sender)
    assert "lswait: finished ok" in log, log
    assert seen, "no part while the upload ran"
    assert status != 200, status
    assert not parts(rig.card), parts(rig.card)
    assert not (rig.card / "LocalSend" / "big.bin").exists()
    assert lsstates(log)[-1]["result"] == "Cancelled", lsstates(log)


def case_gone(rig):
    def sender(rig, seen):
        rig.wait_listening()
        body = rig.prepare_body({"f1": ("x.txt", b"hello\n")})
        s = socket.create_connection(("127.0.0.1", rig.port), timeout=10)
        s.sendall(f"POST {API}/prepare-upload HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                  f"Content-Length: {len(body)}\r\n\r\n".encode() + body)
        seen("lswait: offer ok")  # the UI has seen the offer sheet (it prints "offers 1 files" a moment earlier)
        s.close()  # the sender gives up before an answer

    log, _ = rig.run_streamed([*OPEN, "lswait waiting 5000", "sheettap Accept", "lsstate"], sender)
    assert "lswait: offer ok" in log and "lswait: waiting ok" in log, log
    assert "sheettap: none" in log, log
    assert lsstates(log)[-1]["phase"] == "waiting", lsstates(log)
    assert "localsend: Pixel 8 gave up the offer" in log, log


def case_quit_mid_upload(rig):
    big = os.urandom(512 * 1024)
    seen = []

    def sender(rig):
        status, reply = rig.prepare({"f1": ("big.bin", big)})
        assert status == 200, status

        def during(sent):
            if not seen and sent >= 64 * 1024:
                seen.extend(parts(rig.card))
        return rig.upload(reply, "f1", big, chunk=8192, pause=0.05, during=during)

    log, status = rig.run([*OPEN, "sheettap Accept", "lswait receiving 5000", "wait 1200"], sender)  # then quit
    assert seen, "no part while the upload ran"
    assert status != 200, status
    assert not parts(rig.card), parts(rig.card)  # koto waits for the helper to exit


# A helper that offers two files (once: a restarted one only waits) and answers the Accept as R1_STUB says: "gone"
# is GONE, the order koto sees when the sender goes just as the Accept is sent (r1send says GONE, then reads the
# OK); "lost" is a PROGRESS of one file settled but none received, then the helper's exit; "quiet" offers one file
# and says nothing more.
STUB = r"""#!/usr/bin/env python3
import os, struct, sys, time
mark = sys.argv[0] + ".offered"
def send(ty, fid, payload):
    body = struct.pack("<BI", ty, fid) + payload
    os.write(3, struct.pack("<I", len(body)) + body)
buf = b""
while True:
    while len(buf) >= 4 and len(buf) >= 4 + struct.unpack_from("<I", buf)[0]:
        n = struct.unpack_from("<I", buf)[0]
        ty, fid = struct.unpack_from("<BI", buf, 4)
        buf = buf[4 + n:]
        if ty == 0x01:  # HELLO: OK, then an offer
            send(0x40, fid, b"1")
            if not os.path.exists(mark):
                open(mark, "w").close()
                time.sleep(0.5)
                if os.environ["R1_STUB"] == "quiet":
                    send(0x81, 7, b"Pixel 8\x1fPixel\x1f1\x1f6\x1ea.txt\x1f6")
                else:
                    send(0x81, 7, b"Pixel 8\x1fPixel\x1f2\x1f12\x1ea.txt\x1f6\x1eb.txt\x1f6")
        elif ty == 0x40 and fid == 7 and os.environ["R1_STUB"] == "quiet":
            pass
        elif ty == 0x40 and fid == 7 and os.environ["R1_STUB"] == "gone":
            send(0x82, 0, b"7")
        elif ty == 0x40 and fid == 7:
            send(0x83, 0, b"1\x1f2\x1f6\x1f12\x1fa.txt\x1f0")
            time.sleep(0.3)
            sys.exit(0)
    chunk = os.read(3, 4096)
    if not chunk:
        break
    buf += chunk
"""


def stub_helper(rig, mode):
    stub = rig.base / "stub-helper"
    stub.write_text(STUB)
    stub.chmod(0o755)
    rig.env.update(R1_LSEND_BIN=str(stub), R1_STUB=mode)


def case_gone_as_accepted(rig):
    stub_helper(rig, "gone")
    log, _ = rig.run([*OPEN, "sheettap Accept", "lswait finished 3000", "lsstate"], lambda rig: None)
    assert "sheettap: ok" in log and "lswait: finished ok" in log, log
    assert "localsend: Pixel 8 gave up as the offer was accepted" in log, log
    st = lsstates(log)[-1]
    assert st["phase"] == "finished" and st["result"] == "Pixel 8 cancelled", st


def case_lost_counts_received(rig):
    stub_helper(rig, "lost")
    log, _ = rig.run([*OPEN, "sheettap Accept", "lswait finished 3000", "lsstate"], lambda rig: None)
    assert "localsend: helper lost: channel closed" in log, log
    st = lsstates(log)[-1]  # the file settled had failed: none received
    assert st["phase"] == "finished" and st["result"] == "0 of 2 received", st


def case_page_lines(rig):
    stub_helper(rig, "quiet")
    log, _ = rig.run([*OPEN, "dump", "sheettap Accept", "lswait receiving 2000", "dump"], lambda rig: None)
    assert re.search(r"^dump: \d+ 1 file \u00b7 6 B$", log, re.M), log  # one file, not "1 files"
    assert re.search(r"^dump: \d+ File 1 of 1$", log, re.M), log  # no name yet: no " \u00b7 " after it


def case_leave_and_return(rig):
    small, slow = b"one\n", os.urandom(400 * 1024)

    def sender(rig):
        status, reply = rig.prepare({"f1": ("a.txt", small), "f2": ("b.bin", slow)})
        assert status == 200, status
        return [rig.upload(reply, "f1", small),
                rig.upload(reply, "f2", slow, chunk=4096, pause=0.05)]  # about 5 s

    log, statuses = rig.run([*OPEN, "sheettap Accept", "lswait receiving 5000", "wait 1000", *BACK, "dump", "go home", "wait 300", "dump", "go more", "wait 300",
                             "lsstate", "tap 240 236", "wait 400", "lsstate", *BACK, "lswait finished 10000",
                             "lsstate"], sender)
    assert statuses == [200, 200], statuses
    hidden, back, end = lsstates(log)[-3:]
    assert hidden["phase"] == "receiving" and hidden["helper"] == 1, hidden
    assert back["phase"] == "receiving" and back["helper"] == 1 and back["files"] == hidden["files"] == "1/2", (
        hidden, back)
    assert end["phase"] == "finished" and end["helper"] == 0 and end["result"] == "Received 2 files", end
    assert log.count("localsend: helper started") == 1, log  # no second helper, no restart
    assert len(re.findall(r"^dump: \d+ Receiving 2 of 2$", log, re.M)) >= 2, log  # More's LocalSend row and Home's More row while it ran
    assert (rig.card / "LocalSend" / "b.bin").read_bytes() == slow


TAP = ["key power down", "wait 100", "key power up", "wait 400"]  # a power tap: the screen off, or on again


def case_screen_off_idle(rig):
    # Standby 15 s (its least) after the screen goes off, a fake 5 s suspend; the wake turns the screen on again.
    (rig.state / "settings.ini").write_text("setup.done=1\nlock.on=0\npower.standby_after=15\n")
    rig.env.update(R1_FAKE_SUSPEND="5000")
    log, _ = rig.run(["go localsend", "lswait waiting 5000", "lsstate", *TAP, "lsstate", "wait 16000",
                      "lswait waiting 5000", "lsstate"], lambda rig: None)
    shown, dark, woke = lsstates(log)[-3:]
    assert shown["phase"] == "waiting" and shown["helper"] == 1, shown
    assert dark["helper"] == 0, dark  # the screen off with nothing in progress: the helper stops
    assert "localsend: stopping the helper: not needed" in log, log
    assert re.search(r"^power: awake after 5 s$", log, re.M), log  # standby was not kept off by the page
    assert woke["phase"] == "waiting" and woke["helper"] == 1, woke  # visible again: receiving again
    assert log.count("localsend: helper started") == 2, log


def case_screen_off_offer(rig):
    stub_helper(rig, "quiet")
    (rig.state / "settings.ini").write_text("setup.done=1\nlock.on=0\n")
    log, _ = rig.run([*OPEN, "lsstate", *TAP, "lsstate"], lambda rig: None)
    lit, dark = lsstates(log)[-2:]
    assert lit["phase"] == "offer" and lit["helper"] == 1, lit
    assert dark["helper"] == 0 and dark["phase"] != "offer", dark  # an unanswered offer does not hold it
    assert "localsend: stopping the helper: not needed" in log, log


def case_screen_off_receiving(rig):
    small, slow = b"one\n", os.urandom(400 * 1024)
    (rig.state / "settings.ini").write_text("setup.done=1\nlock.on=0\n")

    def sender(rig):
        status, reply = rig.prepare({"f1": ("a.txt", small), "f2": ("b.bin", slow)})
        assert status == 200, status
        return [rig.upload(reply, "f1", small),
                rig.upload(reply, "f2", slow, chunk=4096, pause=0.05)]  # about 5 s

    log, statuses = rig.run([*OPEN, "sheettap Accept", "lswait receiving 5000", *TAP, "lsstate",
                             "lswait finished 10000", "wait 300", "lsstate", *TAP, "lswait finished 5000", "lsstate"],
                            sender)
    assert statuses == [200, 200], statuses
    dark, ended, woke = lsstates(log)[-3:]
    assert dark["phase"] == "receiving" and dark["helper"] == 1, dark  # a transfer keeps it in the dark
    assert ended["phase"] == "finished" and ended["helper"] == 0, ended  # it ended in the dark: stopped then
    assert woke["phase"] == "finished" and woke["helper"] == 1 and woke["result"] == "Received 2 files", woke
    assert (rig.card / "LocalSend" / "b.bin").read_bytes() == slow


def with_rig(case):
    def run_case():
        with tempfile.TemporaryDirectory(prefix="r1lsend-") as tmp:
            case(Rig(Path(tmp)))
    run_case.__name__ = case.__name__
    return run_case


def main():
    cases = [with_rig(c) for c in (case_accept, case_skip, case_decline, case_cancel, case_gone, case_gone_as_accepted,
                                  case_lost_counts_received, case_page_lines, case_quit_mid_upload,
                                  case_leave_and_return, case_screen_off_idle, case_screen_off_offer,
                                  case_screen_off_receiving)]
    if sys.argv[1:]:
        cases = [c for c in cases if c.__name__ in sys.argv[1:]]
    failed = 0
    with ThreadPoolExecutor(max_workers=10) as pool:
        futures = [(case.__name__, pool.submit(case)) for case in cases]
        for name, f in futures:
            try:
                f.result()
                print(f"ok: {name}")
            except Exception as e:
                failed += 1
                print(f"FAIL: {name}: {type(e).__name__}: {e}")
    if failed:
        print(f"check_localsend: {failed} failed")
        sys.exit(1)


if __name__ == "__main__":
    main()
