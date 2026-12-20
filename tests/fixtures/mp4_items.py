#!/usr/bin/env python3
"""Add tag items that ffmpeg's mov muxer cannot write to an MP4 (tests/unit/test_tags.c).

Usage: mp4_items.py IN OUT ITEM...

IN is an ffmpeg .m4a/.m4b whose moov comes after its mdat, so that growing the
moov moves no sample: OUT is IN with each ITEM appended to moov/udta/meta/ilst
(each box made when it is missing) and every enclosing box size fixed. A file
whose moov precedes its mdat is refused (exit 1). ITEM forms:

  text:KEY=VALUE        KEY { data type 1 (UTF-8) VALUE }, e.g. text:©mvn=The First Law
  int16:KEY=N           KEY { data type 21, N as a 16-bit big-endian integer }, e.g. int16:©mvi=2
  free:MEAN:NAME=VALUE  '----' { mean MEAN, name NAME, data type 1 VALUE },
                        e.g. free:com.apple.iTunes:SERIES=Name

KEY is four characters, '©' standing for the byte 0xA9.
"""
import struct
import sys


def boxes(data, start, end):
    """The (type, header length, start, end) of each box in data[start:end]."""
    out = []
    pos = start
    while pos + 8 <= end:
        size, kind = struct.unpack(">I4s", data[pos:pos + 8])
        head = 8
        if size == 1:
            size = struct.unpack(">Q", data[pos + 8:pos + 16])[0]
            head = 16
        elif size == 0:
            size = end - pos
        if size < head or pos + size > end:
            sys.exit(f"mp4_items: bad box at {pos}")
        out.append((kind, head, pos, pos + size))
        pos += size
    return out


def box(kind, body):
    return struct.pack(">I4s", 8 + len(body), kind) + body


def fourcc(key):
    b = key.encode("latin-1")
    if len(b) != 4:
        sys.exit(f"mp4_items: key {key!r} is not four characters")
    return b


def data_box(type_, value):
    return box(b"data", struct.pack(">II", type_, 0) + value)


def item(spec):
    kind, _, rest = spec.partition(":")
    left, eq, value = rest.partition("=")
    if not eq:
        sys.exit(f"mp4_items: no '=' in {spec!r}")
    if kind == "text":
        return box(fourcc(left), data_box(1, value.encode("utf-8")))
    if kind == "int16":
        return box(fourcc(left), data_box(21, struct.pack(">h", int(value))))
    if kind == "free":
        mean, colon, name = left.rpartition(":")
        if not colon:
            sys.exit(f"mp4_items: no mean in {spec!r}")
        return box(b"----", box(b"mean", b"\0\0\0\0" + mean.encode("utf-8")) +
                   box(b"name", b"\0\0\0\0" + name.encode("utf-8")) + data_box(1, value.encode("utf-8")))
    sys.exit(f"mp4_items: unknown item kind {kind!r}")


def with_child(data, start, end, skip, want, make, change):
    """The body data[start:end] (its first skip bytes kept as they are) with its
    first child of type want changed by change (made by make() when missing)."""
    body = data[start:start + skip]
    found = False
    for kind, head, s, e in boxes(data, start + skip, end):
        if kind == want and not found:
            found = True
            body += box(kind, change(data, s + head, e))
        else:
            body += data[s:e]
    if not found:
        made = make()
        body += box(want, change(made, 0, len(made)))
    return body


def main():
    if len(sys.argv) < 4:
        sys.exit("usage: mp4_items.py IN OUT ITEM...")
    src, dst, specs = sys.argv[1], sys.argv[2], sys.argv[3:]
    data = open(src, "rb").read()
    top = boxes(data, 0, len(data))
    kinds = [k for k, _, _, _ in top]
    if b"moov" not in kinds or b"mdat" not in kinds or kinds.index(b"moov") < kinds.index(b"mdat"):
        print(f"mp4_items: {src}: the moov must come after the mdat", file=sys.stderr)
        sys.exit(1)
    items = b"".join(item(s) for s in specs)

    def ilst(d, s, e):
        return d[s:e] + items

    def meta(d, s, e):
        # an ISO meta is a full box (version and flags) ahead of its children
        return with_child(d, s, e, 4, b"ilst", lambda: b"", ilst)

    def new_meta():
        hdlr = box(b"hdlr", b"\0\0\0\0" + b"\0\0\0\0" + b"mdirappl" + b"\0" * 9)
        return b"\0\0\0\0" + hdlr

    def udta(d, s, e):
        return with_child(d, s, e, 0, b"meta", new_meta, meta)

    def moov(d, s, e):
        return with_child(d, s, e, 0, b"udta", lambda: b"", udta)

    out = b""
    for kind, head, s, e in top:
        if kind == b"moov":
            out += box(b"moov", moov(data, s + head, e))
        else:
            out += data[s:e]
    open(dst, "wb").write(out)


main()
