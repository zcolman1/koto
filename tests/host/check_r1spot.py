"""r1spot: HELLO answers OK 1, a wrong version is refused, FAKE needs --fake, EOF on fd 3 exits 0 (at once, even with a
blocking task running)."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import r1spot_client as c


def check(cond, what):
    if not cond:
        print("FAIL:", what)
        sys.exit(1)
    print("ok:", what)


h = c.Helper()
check(h.app.request(c.HELLO, 1, "1") == (c.OK, 1, b"1"), "HELLO 1 -> OK 1")
ty, id_, p = h.app.request(c.FAKE, 4, "crash")
check(ty == c.ERR, "FAKE without --fake -> ERR")
h.app.sock.close()
check(h.wait() == 0, "EOF on fd 3 -> exit 0")
h.close()

# EOF on fd 3 while a blocking task runs (as a getaddrinfo that hangs): the helper exits at once, not when the task
# ends (r1player's suspend waits for it to exit).
FIX = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "build", "fixtures")
h = c.Helper("--fake", FIX)
check(h.app.request(c.HELLO, 1, "1") == (c.OK, 1, b"1"), "HELLO (fake)")
check(h.app.request(c.FAKE, 2, "blocking 5000")[0] == c.OK, "FAKE blocking 5000")
t = time.monotonic()
h.app.sock.close()
check(h.wait(10) == 0, "EOF on fd 3 with a blocking task -> exit 0")
dt = time.monotonic() - t
check(dt < 1.5, "... within 1.5 s (%.1f s)" % dt)
h.close()

h = c.Helper()
ty, id_, p = h.app.request(c.HELLO, 9, "2")
check((ty, id_) == (c.ERR, 9) and p.split(c.FS)[0] == b"bad_request", "HELLO 2 -> ERR bad_request")
check(h.wait() == 0, "wrong version -> exit")
h.close()
print("check_r1spot: ok")
