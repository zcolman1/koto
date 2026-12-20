"""r1spot --fake streams: OPEN/READ/CLOSE serve a fixture's bytes, PREPARE, QUALITY, two streams at most,
the script lines refuse/unplayable/drop-after/net-back/slow-read/crash, and the READ log."""
import os
import random
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import r1spot_client as c

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
FIXTURES = os.path.join(ROOT, "build", "fixtures")
LIMIT_MS = 300
# spotify/src/spot/fake.rs's tracks.
T01, T02, T03, T04, T05, T06 = ("0000000000000000000t0" + n for n in "123456")


def check(cond, what):
    if not cond:
        print("FAIL:", what)
        sys.exit(1)
    print("ok:", what)


def fields(p):
    return p.split(c.FS)


ids = iter(range(100, 100000))


def app(ty, payload=b"", timeout=5.0):
    n = next(ids)
    r = h.app.request(ty, n, payload, timeout)
    assert r[1] == n, r
    return r[0], r[2]


def stream(ty, payload, timeout=5.0):
    n = next(ids)
    r = h.stream.request(ty, n, payload, timeout)
    assert r[1] == n, r
    return r[0], r[2]


def read(handle, off, n):
    return stream(c.READ, "%d\x1f%d\x1f%d" % (handle, off, n))


def is_err(r, code):
    return r[0] == c.ERR and fields(r[1])[0] == code


log = tempfile.NamedTemporaryFile(prefix="r1spot-stream-", suffix=".log", delete=False)
saved = os.dup(2)
os.dup2(log.fileno(), 2)
try:
    h = c.Helper("--fake", FIXTURES, env={"R1SPOT_READ_LIMIT_MS": str(LIMIT_MS)})
finally:
    os.dup2(saved, 2)
    os.close(saved)
check(app(c.HELLO, "1") == (c.OK, b"1"), "HELLO")

want = open(os.path.join(FIXTURES, "vorbis_44k.ogg"), "rb").read()
ty, p = stream(c.OPEN, T01)
f = fields(p)
check(ty == c.OK and len(f) == 7, "OPEN t01 -> OK with 7 fields")
handle = int(f[0])
check(int(f[1]) == len(want) and f[2] == b"320", "size is the file's, kbps 320")
check([float(x) for x in f[3:]] == [-1.0, 0.9, -1.5, 1.0], "the fake's gain")

# The whole file in 8 KiB READs at shuffled, unaligned offsets.
got = bytearray(len(want))
seen = bytearray(len(want))
offsets = list(range(0, len(want), 8192)) + [random.Random(5).randrange(len(want)) for _ in range(20)]
random.Random(7).shuffle(offsets)
short = 0
for off in offsets:
    pos = off
    while pos < min(off + 8192, len(want)):
        ty, b = read(handle, pos, off + 8192 - pos)
        assert ty == c.OK and 1 <= len(b) <= off + 8192 - pos, (pos, ty, b[:40])
        assert b == want[pos:pos + len(b)], pos
        assert pos // 32768 == (pos + len(b) - 1) // 32768, "a READ stays in its 32 KiB block"
        if len(b) < 8192:
            short += 1
        got[pos:pos + len(b)] = b
        seen[pos:pos + len(b)] = b"\x01" * len(b)
        pos += len(b)
check(bytes(got) == want and all(seen), "READs at any offsets give the file back (%d short at the end)" % short)
check(read(handle, len(want), 100) == (c.OK, b""), "READ at size -> 0 bytes")
check(is_err(read(handle + 1000, 0, 10), b"offline"), "READ on an unknown handle -> ERR offline (a lost stream)")
check(is_err(read(handle, 100, 0), b"bad_request"), "READ of 0 bytes below size -> bad_request")
check(is_err(read(handle, len(want), 0), b"bad_request"), "READ of 0 bytes at size -> bad_request")
check(is_err(stream(c.OPEN, "nope"), b"bad_request"), "OPEN of a malformed id -> bad_request")

# drop-after: READs from there wait, then ERR offline after the limit; net-back lets them through.
# (vorbis_44k.ogg is 18 800 bytes, so the drop is at 10000.)
DROP = 10000
check(DROP + 200 < len(want), "the drop is inside the file")
check(app(c.FAKE, "drop-after %d" % DROP) == (c.OK, b""), "FAKE drop-after %d" % DROP)
check(read(handle, DROP - 1000, 1000) == (c.OK, want[DROP - 1000:DROP]), "READ before the drop is served")
t = time.monotonic()
r = read(handle, DROP, 8192)
dt = time.monotonic() - t
check(is_err(r, b"offline"), "READ at the drop -> ERR offline")
check(LIMIT_MS / 1000 * 0.9 <= dt < LIMIT_MS / 1000 + 1.0, "... after R1SPOT_READ_LIMIT_MS (%.0f ms)" % (dt * 1000))
n = next(ids)
h.stream.send(c.READ, n, "%d\x1f%d\x1f%d" % (handle, DROP + 100, 100))
time.sleep(0.1)
check(app(c.FAKE, "net-back") == (c.OK, b""), "FAKE net-back")
check(h.stream.recv() == (c.OK, n, want[DROP + 100:DROP + 200]), "the waiting READ is served after net-back")

check(app(c.FAKE, "slow-read 200") == (c.OK, b""), "FAKE slow-read 200")
t = time.monotonic()
check(read(handle, 0, 10) == (c.OK, want[:10]), "a slow READ is served")
check(time.monotonic() - t >= 0.19, "... after 200 ms")
app(c.FAKE, "slow-read 0")

check(stream(c.CLOSE, str(handle)) == (c.OK, b""), "CLOSE")
# An unknown handle is a lost stream (r1player pauses and opens it again), not a bad request.
check(is_err(read(handle, 0, 10), b"offline"), "READ after CLOSE -> ERR offline")
check(stream(c.CLOSE, str(handle)) == (c.OK, b""), "CLOSE again is OK")

# Errors from OPEN.
check(is_err(stream(c.OPEN, T06), b"unplayable"), "OPEN of a track without a file -> unplayable")
check(app(c.FAKE, "refuse " + T02) == (c.OK, b""), "FAKE refuse t02")
check(is_err(stream(c.OPEN, T02), b"refused"), "OPEN t02 -> refused")
check(is_err(app(c.PREPARE, T02), b"refused"), "PREPARE t02 -> refused")
check(app(c.FAKE, "unplayable " + T04) == (c.OK, b""), "FAKE unplayable t04")
check(is_err(stream(c.OPEN, T04), b"unplayable"), "OPEN t04 -> unplayable")
check(app(c.FAKE, "no-such-line")[0] == c.ERR, "an unknown FAKE line -> ERR")

# QUALITY.
check(app(c.QUALITY, "160") == (c.OK, b""), "QUALITY 160")
check(is_err(app(c.QUALITY, "128"), b"bad_request"), "QUALITY 128 -> bad_request")

# PREPARE, then OPEN of the prepared track; a third stream closes the least recently used.
ty, p = stream(c.OPEN, T01)
h1 = int(fields(p)[0])
check(fields(p)[2] == b"160", "OPEN after QUALITY 160 -> kbps 160")
check(app(c.PREPARE, T03) == (c.OK, b""), "PREPARE t03")
ty, p = stream(c.OPEN, T03)
h3 = int(fields(p)[0])
check(ty == c.OK and h3 not in (h1, handle), "OPEN of the prepared t03 -> a new handle")
check(read(h1, 0, 4) == (c.OK, b"OggS"), "t01 still open")
# A PREPARE never closes a stream in use: with both open it is dropped.
check(app(c.PREPARE, T05) == (c.OK, b""), "PREPARE t05 with both streams in use -> OK")
check(read(h3, 0, 4) == (c.OK, b"OggS"), "... t03 kept")
check(read(h1, 0, 4) == (c.OK, b"OggS"), "... t01 kept")
# t01 in use (paused: read long ago), t05 prepared, then another PREPARE (a second Quality pick): t05 goes, t01
# stays although it is the least recently used.
check(stream(c.CLOSE, str(h3)) == (c.OK, b""), "CLOSE t03")
check(read(h1, 0, 4) == (c.OK, b"OggS"), "t01 read")
check(app(c.PREPARE, T05) == (c.OK, b""), "PREPARE t05")
check(app(c.PREPARE, T03) == (c.OK, b""), "PREPARE t03: a third stream")
check(read(h1, 0, 4) == (c.OK, b"OggS"), "... the playing t01 kept")
# An OPEN with both in use closes the least recently used; its READs then answer offline.
ty, p = stream(c.OPEN, T03)
h3 = int(fields(p)[0])
ty, p = stream(c.OPEN, T05)
check(ty == c.OK, "OPEN t05 with t01 and t03 in use")
check(is_err(read(h1, 0, 4), b"offline"), "... closed t01: its READ -> ERR offline")
check(read(h3, 0, 4) == (c.OK, b"OggS"), "... and kept t03")

# The READ log (one line per READ), then crash.
h.app.send(c.FAKE, next(ids), "crash")
check(h.wait() == 101, "FAKE crash -> exit 101")
h.close()
lines = open(log.name).read().splitlines()
os.unlink(log.name)
reads = [l for l in lines if l.startswith("r1spot: read ")]
check("r1spot: read %d %d 8192" % (handle, DROP) in reads, "READs logged as 'r1spot: read <handle> <offset> <len>'")
check(len(reads) >= len(offsets) + 5, "every READ logged (%d lines)" % len(reads))
# --quality: the first OPEN's bitrate, before any QUALITY.
h = c.Helper("--fake", FIXTURES, "--quality", "96")
check(h.app.request(c.HELLO, 1, "1")[0] == c.OK, "HELLO (--quality 96)")
ty, _, p = h.stream.request(c.OPEN, 2, T01)
check(ty == c.OK and fields(p)[2] == b"96", "--quality 96: the first OPEN -> kbps 96")
h.close()
print("check_r1spot_stream: ok")
