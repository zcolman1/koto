"""Helper for the r1spot host checks: spawn the helper with its two channels (fd 3 app, fd 4 stream) and talk frames."""
import os
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.environ.get("R1SPOT_BIN", os.path.join(HERE, "..", "..", "build", "host", "r1spot"))

HELLO, ADVERTISE, SIGN_OUT, LIST, COVER, PREPARE, QUALITY, FAKE = 1, 2, 3, 4, 5, 6, 7, 0x7F
OPEN, READ, CLOSE = 0x10, 0x11, 0x12
OK, ERR, ACCOUNT = 0x40, 0x41, 0x81
FS, RS = b"\x1f", b"\x1e"


class Chan:
    """One channel: send a frame, read a frame, with a timeout."""

    def __init__(self, sock):
        self.sock = sock
        self.buf = b""
        self.events = []  # event frames (id 0) set aside while a request waited for its reply

    def send(self, ty, id_, payload=b""):
        if isinstance(payload, str):
            payload = payload.encode()
        self.sock.sendall(struct.pack("<IBI", 5 + len(payload), ty, id_) + payload)

    def recv(self, timeout=5.0):
        """(type, id, payload), or None at EOF; TimeoutError when nothing arrives."""
        end = time.monotonic() + timeout
        while True:
            if len(self.buf) >= 4:
                (n,) = struct.unpack_from("<I", self.buf)
                if len(self.buf) >= 4 + n:
                    ty, id_ = struct.unpack_from("<BI", self.buf, 4)
                    payload = self.buf[9:4 + n]
                    self.buf = self.buf[4 + n:]
                    return ty, id_, payload
            left = end - time.monotonic()
            if left <= 0:
                raise TimeoutError("no frame within %.1fs" % timeout)
            if not select.select([self.sock], [], [], left)[0]:
                continue
            data = self.sock.recv(65536)
            if not data:
                return None
            self.buf += data

    def request(self, ty, id_, payload=b"", timeout=5.0):
        """Send a request; return the reply with its id (None at EOF). Event frames (id 0) seen on the way go to self.events."""
        self.send(ty, id_, payload)
        end = time.monotonic() + timeout
        while True:
            r = self.recv(max(end - time.monotonic(), 0))
            if r is None or r[1] != 0:
                return r
            self.events.append(r)

    def next_event(self, timeout=5.0):
        """The next event frame (id 0): one set aside earlier, else the next to arrive."""
        if self.events:
            return self.events.pop(0)
        r = self.recv(timeout)
        if r is not None and r[1] != 0:
            raise AssertionError("expected an event, got %r" % (r,))
        return r


class Helper:
    def __init__(self, *args, data=None, env=None):
        self.own_data = data is None
        self.data = data or tempfile.mkdtemp(prefix="r1spot-")
        app_h, app_c = socket.socketpair()
        st_h, st_c = socket.socketpair()

        def child():
            os.dup2(app_c.fileno(), 3)
            os.dup2(st_c.fileno(), 4)
            os.set_inheritable(3, True)
            os.set_inheritable(4, True)

        e = dict(os.environ, **(env or {}))
        self.proc = subprocess.Popen([BIN, "--data", self.data, *args], preexec_fn=child,
                                     close_fds=True, pass_fds=(3, 4), env=e)
        app_c.close()
        st_c.close()
        self.app = Chan(app_h)
        self.stream = Chan(st_h)

    def wait(self, timeout=5.0):
        return self.proc.wait(timeout)

    def close(self):
        self.app.sock.close()
        self.stream.sock.close()
        try:
            self.proc.wait(5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        if self.own_data:
            shutil.rmtree(self.data, ignore_errors=True)
