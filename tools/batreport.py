#!/usr/bin/env python3
"""Reduce a batlog.sh log to start/end readings, drain and suspend gaps."""
import argparse
import sys
from datetime import datetime

GAP_SECONDS = 5 * 60


def parse(path):
    rows = []
    with open(path) as f:
        for n, raw in enumerate(f, 1):
            raw = raw.strip()
            if not raw:
                continue
            p = raw.split()
            try:
                if len(p) != 6:
                    raise ValueError("expected 6 fields")
                rows.append((int(p[0]), int(p[1]), int(p[2]), p[3], p[4], p[5]))
            except ValueError:
                print(f"warning: {path}:{n}: skipping malformed line: {raw!r}",
                      file=sys.stderr)
    return rows


def stamp(t):
    return datetime.fromtimestamp(t).strftime("%Y-%m-%d %H:%M:%S")


def describe(label, r):
    t, cap, uv, status, usb, ac = r
    return (f"{label}: {stamp(t)} ({t})  {cap} %  {uv // 1000} mV  "
            f"{status}  usb={usb} ac={ac}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("log")
    ap.add_argument("--from", dest="start", type=int, help="first epoch to include")
    ap.add_argument("--to", dest="end", type=int, help="last epoch to include")
    a = ap.parse_args()

    rows = parse(a.log)
    if a.start is not None:
        rows = [r for r in rows if r[0] >= a.start]
    if a.end is not None:
        rows = [r for r in rows if r[0] <= a.end]
    if len(rows) < 2:
        print("error: fewer than two readings in range", file=sys.stderr)
        return 1

    first, last = rows[0], rows[-1]
    hours = (last[0] - first[0]) / 3600
    pp = first[1] - last[1]
    mv = (first[2] - last[2]) // 1000
    rate = pp / hours if hours > 0 else 0.0
    print(describe("first", first))
    print(describe("last", last))
    print(f"drain {pp} pp, {mv} mV over {hours:.2f} h, {rate:.1f} pp/h")
    for prev, cur in zip(rows, rows[1:]):
        if cur[0] - prev[0] > GAP_SECONDS:
            print(f"gap {stamp(prev[0])} -> {stamp(cur[0])} "
                  f"({(cur[0] - prev[0]) / 3600:.1f} h)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
