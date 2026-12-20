#!/usr/bin/env python3
"""a2dplate.py <btsnoop> [- [rate]]: how late bluealsa sent its A2DP media packets, for dropout checks
(docs/device-notes.md, "Bluetooth and the UI's frames"). On the R1, around the load to test:
    setsid nohup btmon -w /tmp/bt.snoop </dev/null >/dev/null 2>&1 &   ...   killall btmon
then adb pull /tmp/bt.snoop (tmpfs: no flash writes). Per packet of the busiest outgoing channel with an
RTP header: lateness = send time - (first send + RTP timestamp / clock), shifted so its minimum is 0:
how far behind its own schedule the sender fell. The clock (48000, 44100 or 90000; bluealsa's AAC uses
90 kHz) is the nearest to what the packets show unless given. A slow drift of the two clocks is taken
off by a line through the per-2 s minima; NODETREND=1 keeps it (a long stretch of falling behind
skews the line). Prints the worst packets, sequence gaps and send gaps over 60 ms."""
import sys, struct, collections
path = sys.argv[1]
rate = int(sys.argv[3]) if len(sys.argv) > 3 else 48000
d = open(path, 'rb').read()
assert d[:8] == b'btsnoop\0', 'not btsnoop'
off = 16
EPOCH = 0x00dcddb30f2f8000  # btsnoop's offset to 1970 in us
pk = collections.defaultdict(list)  # (handle,cid) -> [(t_s, seq, ts, len)]
while off + 24 <= len(d):
    olen, ilen, flags, drops, ts = struct.unpack('>IIIIq', d[off:off + 24])
    data = d[off + 24: off + 24 + ilen]
    off += 24 + ilen
    opcode = flags & 0xffff
    if opcode != 4 or len(data) < 8:  # ACL TX (monitor opcode 4)
        continue
    h, alen = struct.unpack('<HH', data[:4])
    pb = (h >> 12) & 3
    if pb == 1:  # continuation
        continue
    llen, cid = struct.unpack('<HH', data[4:8])
    p = data[8:]
    if len(p) < 12 or p[0] & 0xc0 != 0x80:
        continue
    seq, rts = struct.unpack('>HI', p[2:8])
    t = (ts - EPOCH) / 1e6
    pk[(h & 0xfff, cid)].append((t, seq, rts, llen))
key = max(pk, key=lambda k: len(pk[k]))
P = pk[key]
print(f'channel handle {key[0]:#x} cid {key[1]:#x}: {len(P)} packets over {P[-1][0]-P[0][0]:.1f} s')
# the RTP clock: the nearest of the usual ones to what the packets show
span_ts = (P[-1][2] - P[0][2]) % (1 << 32); span_t = P[-1][0] - P[0][0]
if len(sys.argv) <= 3:
    rate = min((48000, 44100, 90000), key=lambda r: abs(r - span_ts / span_t))
print(f'RTP clock {rate} (measured {span_ts / span_t:.0f})')
# unwrap ts
ts0 = P[0][2]; base = P[0][0]
u = []; prev = None; wrap = 0
for t, s, r, l in P:
    if prev is not None and r < prev and prev - r > 1 << 31: wrap += 1 << 32
    prev = r
    u.append((t, s, (r + wrap - ts0) / rate, l))
lat = [t - base - a for t, s, a, l in u]
# the two clocks drift apart slowly (~0.04 %): a line through the per-2 s minima comes off
bins = {}
for (t, s, a, l), x in zip(u, lat):
    k = int((t - base) // 2)
    if k not in bins or x < bins[k][1]: bins[k] = (t - base, x)
pts = list(bins.values())
import os
if len(pts) >= 3 and not os.environ.get("NODETREND"):
    n = len(pts); mx = sum(p[0] for p in pts) / n; my = sum(p[1] for p in pts) / n
    sl = sum((p[0] - mx) * (p[1] - my) for p in pts) / sum((p[0] - mx) ** 2 for p in pts)
    lat = [x - sl * (t - base) for (t, s, a, l), x in zip(u, lat)]
    print(f'drift {sl * 1e6:.0f} ppm taken off')
m = min(lat); lat = [x - m for x in lat]
# drift: fit by the lower envelope? report raw and per-segment
gaps = [(u[i][0], u[i][1], u[i-1][1]) for i in range(1, len(u)) if (u[i][1] - u[i-1][1]) & 0xffff != 1]
sendgaps = [(u[i][0], u[i][0] - u[i-1][0]) for i in range(1, len(u)) if u[i][0] - u[i-1][0] > 0.060]
print(f'lateness ms: max {1000*max(lat):.1f}, final {1000*lat[-1]:.1f}; seq gaps {len(gaps)}; send gaps >60 ms {len(sendgaps)}' +
      (f' (max {1000*max(g for _, g in sendgaps):.0f} ms)' if sendgaps else ''))
per = sorted(range(len(lat)), key=lambda i: -lat[i])[:5]
for i in per: print(f'   at +{u[i][0]-base:7.2f} s lateness {1000*lat[i]:6.1f} ms')
iv = [u[i][2] - u[i-1][2] for i in range(1, len(u))]
print(f'audio per packet ms: median {1000*sorted(iv)[len(iv)//2]:.2f}')
