"""r1spot --fake, the account side: LIST, COVER, ADVERTISE + the fake phone, ACCOUNT events, SIGN_OUT, list-fail."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import r1spot_client as c

FIX = os.path.join(c.HERE, "..", "..", "build", "fixtures")
ROAD, SHARED = "0000000000000000000p01", "0000000000000000000p03"
ALBUM1, ALBUM2 = "0000000000000000000a01", "0000000000000000000a02"


def check(cond, what):
    if not cond:
        print("FAIL:", what)
        sys.exit(1)
    print("ok:", what)


def records(p):
    return [r.split(c.FS.decode()) for r in p.decode().split(c.RS.decode())] if p else []


def req(h, ty, id_, payload=b""):
    """Send a request; return (type, payload) of its reply, collecting ACCOUNT events seen on the way into h.events."""
    h.app.send(ty, id_, payload)
    while True:
        t, i, p = h.app.recv()
        if t == c.ACCOUNT:
            h.events.append(p.decode().split(c.FS.decode()))
            continue
        if i != id_:
            check(False, "reply id %d matches request %d" % (i, id_))
        return t, p


def event(h, timeout=5.0):
    """The next ACCOUNT event (fields)."""
    if h.events:
        return h.events.pop(0)
    t, i, p = h.app.recv(timeout)
    check(t == c.ACCOUNT and i == 0, "an ACCOUNT event arrives")
    return p.decode().split(c.FS.decode())


# HELLO then ACCOUNT, 20 times: the first ACCOUNT is always signed_in/tester.
for n in range(20):
    h = c.Helper("--fake", FIX)
    ok = h.app.request(c.HELLO, 1, "1") == (c.OK, 1, b"1") and h.app.recv() == (c.ACCOUNT, 0, b"signed_in\x1ftester")
    h.close()
    if not ok:
        check(False, "HELLO -> OK then ACCOUNT signed_in/tester (run %d)" % n)
check(True, "HELLO -> OK, ACCOUNT signed_in/tester, 20 starts")

h = c.Helper("--fake", FIX)
h.events = []
check(h.app.request(c.HELLO, 1, "1") == (c.OK, 1, b"1"), "HELLO -> OK 1 first")
check(h.app.recv() == (c.ACCOUNT, 0, b"signed_in\x1ftester"), "then ACCOUNT signed_in/tester")

t, p = req(h, c.LIST, 2, "playlists")
recs = records(p)
check(t == c.OK and [r[:4] + r[5:] for r in recs] == [[ROAD, "Road", "3", "tester", "1"], [SHARED, "Shared", "1", "someone", "0"]],
      "LIST playlists -> Road (editable) and Shared (not), DJ left out")
t, p = req(h, c.LIST, 3, "album:" + ALBUM1)
recs = records(p)
check(t == c.OK and [r[1] for r in recs] == ["Album One", "Album Two", "Album Three"] and all(len(r) == 9 and r[6] == "1" and r[7] == ALBUM1 for r in recs),
      "LIST album -> 3 playable tracks in order")
t, p = req(h, c.LIST, 4, "albums")
check(t == c.OK and [r[0] for r in records(p)] == [ALBUM1, ALBUM2], "LIST albums")
t, p = req(h, c.LIST, 5, "liked")
check(t == c.OK and [r[6] for r in records(p)] == ["1", "1", "1", "0"], "LIST liked -> 4 tracks, the last unplayable")
t, p = req(h, c.LIST, 6, "playlist:" + ROAD)
check(t == c.OK and len(records(p)) == 3, "LIST playlist -> 3 tracks")
t, p = req(h, c.LIST, 7, "playlist:nope")
check(t == c.ERR and p.split(c.FS)[0] == b"bad_request", "LIST of an unknown id -> ERR")
t, p = req(h, c.LIST, 70, "bogus")
check(t == c.ERR and p.split(c.FS)[0] == b"bad_request", "LIST of an unknown key -> bad_request")
t, p = req(h, c.COVER, 8, "a1" * 20)
check(t == c.OK and p[:2] == b"\xff\xd8", "COVER -> a JPEG")
t, p = req(h, c.COVER, 9, "zz")
check(t == c.ERR, "COVER of a bad id -> ERR")

# list-fail / list-ok
check(req(h, c.FAKE, 10, "list-fail liked")[0] == c.OK, "FAKE list-fail")
t, p = req(h, c.LIST, 11, "liked")
check(t == c.ERR and p.split(c.FS)[0] == b"server", "failing LIST -> ERR server")
check(req(h, c.LIST, 12, "albums")[0] == c.OK, "other lists still answer")
req(h, c.FAKE, 13, "list-ok")
check(req(h, c.LIST, 14, "liked")[0] == c.OK, "list-ok restores it")

# sign out, then the phone signs in
check(req(h, c.ADVERTISE, 20, "1")[0] == c.OK, "ADVERTISE 1")
check(req(h, c.FAKE, 21, "signed-out")[0] == c.OK, "FAKE signed-out")
check(event(h) == ["signed_out", ""], "ACCOUNT signed_out")
t, p = req(h, c.LIST, 22, "liked")
check(t == c.ERR and p.split(c.FS)[0] == b"signed_out", "LIST while signed out -> ERR signed_out")
check(req(h, c.FAKE, 23, "phone-signin")[0] == c.OK, "FAKE phone-signin")
check(event(h) == ["signed_in", "tester"], "ACCOUNT signed_in tester")
check(req(h, c.LIST, 24, "liked")[0] == c.OK, "signed in again: LIST answers")
# advertising stopped itself: a second phone-signin does nothing
req(h, c.FAKE, 25, "signed-out")
check(event(h) == ["signed_out", ""], "signed out again")
req(h, c.FAKE, 26, "phone-signin")
try:
    ev = event(h, 0.6)
    check(False, "no sign-in without advertising (got %r)" % ev)
except TimeoutError:
    check(True, "no sign-in without advertising")

# SIGN_OUT, reject, ADVERTISE 0
check(req(h, c.ADVERTISE, 30, "1")[0] == c.OK, "ADVERTISE 1 again")
check(req(h, c.ADVERTISE, 31, "0")[0] == c.OK, "ADVERTISE 0")
req(h, c.FAKE, 32, "phone-signin")
try:
    event(h, 0.6)
    check(False, "no sign-in after ADVERTISE 0")
except TimeoutError:
    check(True, "no sign-in after ADVERTISE 0")
# offline: requests answer offline until online; then the next request signs in again (as session() reconnects).
req(h, c.FAKE, 41, "list-ok")
req(h, c.FAKE, 42, "offline")
check(event(h) == ["offline", ""], "FAKE offline -> ACCOUNT offline")
t, p = req(h, c.LIST, 43, "liked")
check(t == c.ERR and p.split(c.FS)[0] == b"offline", "LIST while offline -> ERR offline")
ty, _, p = h.stream.request(c.OPEN, 44, "0000000000000000000t01")
check(ty == c.ERR and p.split(c.FS)[0] == b"offline", "OPEN while offline -> ERR offline")
req(h, c.FAKE, 45, "online")
check(req(h, c.LIST, 46, "liked")[0] == c.OK, "online: the next LIST answers")
check(event(h) == ["signed_in", "tester"], "... and the account is signed in again")
req(h, c.FAKE, 33, "reject")
check(event(h) == ["rejected", ""], "ACCOUNT rejected")
t, p = req(h, c.LIST, 34, "liked")
check(t == c.ERR and p.split(c.FS)[0] == b"rejected", "LIST while rejected -> ERR rejected")
ty, _, p = h.stream.request(c.OPEN, 37, "0000000000000000000t01")
check(ty == c.ERR and p.split(c.FS)[0] == b"rejected", "OPEN while rejected -> ERR rejected")
req(h, c.FAKE, 38, "reject-free")
check(event(h) == ["needs_premium", ""], "ACCOUNT needs_premium")
t, p = req(h, c.LIST, 39, "liked")
check(t == c.ERR and p.split(c.FS)[0] == b"not_premium", "LIST after a login refused for Premium -> ERR not_premium")
check(req(h, c.ADVERTISE, 35, "x")[0] == c.ERR, "ADVERTISE x -> ERR")
check(req(h, c.SIGN_OUT, 36)[0] == c.OK, "SIGN_OUT")
check(event(h) == ["signed_out", ""], "ACCOUNT signed_out after SIGN_OUT")
h.close()

# Without --fake and with nothing saved: signed out, LIST says so.
h = c.Helper()
h.events = []
check(h.app.request(c.HELLO, 1, "1") == (c.OK, 1, b"1"), "HELLO (real)")
check(h.app.recv() == (c.ACCOUNT, 0, b"signed_out\x1f"), "then ACCOUNT signed_out")
t, p = req(h, c.LIST, 2, "liked")
check(t == c.ERR and p.split(c.FS)[0] == b"signed_out", "real, no credentials: LIST -> ERR signed_out")
check(os.path.exists(os.path.join(h.data, "device_id")), "device_id written")
h.close()
print("check_r1spot_account: ok")
