#!/usr/bin/env python3
"""Synthetic MP4 fixtures for the demuxer tests (tests/unit/test_mp4.c).

big.m4b: a 20-hour-class book. The moov (first, as in a faststart file)
describes 1,600,000 AAC samples of 1024 frames at 22050 Hz in co64 chunks of
21 samples (the first chunk holds 10). Sample i is big_size(i) bytes, at most
400. The chunks are contiguous except for a 1000-byte gap before every
10,000th chunk. The mdat has a 64-bit size and is sparse: only its header and
its last byte (0xAB, the last byte of the last sample) are written.

varied.m4a: 41 samples at 44100 Hz with a varied stts, three stsc runs over 11
chunks written out of order with junk between them, a version 1 edit list,
a QuickTime chapter track with 3 entries (one in UTF-16 with a BOM) and a
version 0 chpl with 2 entries. varied_chpl.m4a is the same with a chpl of 3
entries titled Alpha, Beta, Gamma. Every byte of sample i is i; sample i is
varied_size(i) bytes.

big_unmerged_stts.m4b and big_unmerged_stsc.m4b: big.m4b's samples and
layout with one stts entry per sample, or one stsc entry per chunk.

layout.m4a: laid out like the user's iTunes-tagged tracks (The National,
Boxer): ftyp | moov | free | mdat, the moov first. In the moov: mvhd, a trak
whose stsz takes about 35 KB (8800 samples at 44100 Hz), and a udta whose
ilst holds text items, seven '----' items (one an iTunSMPB), a covr of
LAYOUT_COVER bytes (a JPEG's FF D8 ... FF D9 around filler), then a ©lyr, the
aART and a cprt after the cover; a free box ends the meta. The mdat is sparse
and makes the file about 8 MB.

The sample data is not valid AAC: these files test the container layer only.
Usage: make_big_mp4.py <outdir>
"""
import array
import struct
import sys

BIG_SAMPLES = 1_600_000
BIG_RATE = 22050
BIG_FIRST_CHUNK = 10
BIG_PER_CHUNK = 21
BIG_GAP_EVERY = 10_000
BIG_GAP = 1000


def big_size(i):
    return 100 + (i * 7919) % 301


def varied_size(i):
    return 10 + (i * 37) % 50


def box(typ, *parts):
    body = b"".join(parts)
    return struct.pack(">I4s", len(body) + 8, typ) + body


def full(typ, version, *parts):
    return box(typ, struct.pack(">I", version << 24), *parts)


def descriptor(tag, body):
    # 4-byte variable length size, as many encoders write it.
    n = len(body)
    size = bytes([0x80 | (n >> 21) & 0x7F, 0x80 | (n >> 14) & 0x7F, 0x80 | (n >> 7) & 0x7F, n & 0x7F])
    return bytes([tag]) + size + body


def mp4a(rate, asc):
    dsi = descriptor(0x05, asc)
    dcd = descriptor(0x04, bytes([0x40, 0x15]) + b"\0\0\0" + struct.pack(">II", 128000, 128000) + dsi)
    es = descriptor(0x03, struct.pack(">HB", 1, 0) + dcd + descriptor(0x06, b"\x02"))
    esds = full(b"esds", 0, es)
    entry = (b"\0" * 6 + struct.pack(">H", 1) + b"\0" * 8 + struct.pack(">HHHHI", 2, 16, 0, 0, rate << 16))
    return full(b"stsd", 0, struct.pack(">I", 1), box(b"mp4a", entry, esds))


def text_stsd():
    entry = b"\0" * 6 + struct.pack(">H", 1) + b"\0" * 51
    return full(b"stsd", 0, struct.pack(">I", 1), box(b"text", entry))


def mvhd(timescale, duration):
    return full(b"mvhd", 0, struct.pack(">IIII", 0, 0, timescale, duration), b"\0" * 80)


def tkhd(track_id):
    return full(b"tkhd", 0, struct.pack(">IIII", 0, 0, track_id, 0), b"\0" * 64)


def mdhd(timescale, duration):
    return full(b"mdhd", 0, struct.pack(">IIIIHH", 0, 0, timescale, duration, 0x55C4, 0))


def hdlr(kind, name):
    return full(b"hdlr", 0, struct.pack(">I4s", 0, kind), b"\0" * 12, name + b"\0")


def stts(runs):
    return full(b"stts", 0, struct.pack(">I", len(runs)), be32_array([v for run in runs for v in run]))


def stsc(runs):
    return full(b"stsc", 0, struct.pack(">I", len(runs)), be32_array([v for f, p in runs for v in (f, p, 1)]))


def be32_array(values):
    a = array.array("I", values)
    assert a.itemsize == 4
    if sys.byteorder == "little":
        a.byteswap()
    return a.tobytes()


def be64_array(values):
    a = array.array("Q", values)
    assert a.itemsize == 8
    if sys.byteorder == "little":
        a.byteswap()
    return a.tobytes()


def stsz(sizes):
    return full(b"stsz", 0, struct.pack(">II", 0, len(sizes)), be32_array(sizes))


def trak(track_id, timescale, duration, stbl_boxes, kind, name, extra=b""):
    smhd = full(b"smhd", 0, b"\0" * 4) if kind == b"soun" else full(b"nmhd", 0)
    dinf = box(b"dinf", full(b"dref", 0, struct.pack(">I", 1), full(b"url ", 1)))
    minf = box(b"minf", smhd, dinf, box(b"stbl", *stbl_boxes))
    return box(b"trak", tkhd(track_id), extra, box(b"mdia", mdhd(timescale, duration), hdlr(kind, name), minf))


def chunk_layout(n_samples, runs):
    """[(first_sample, count)] per chunk for stsc runs [(first_chunk, per_chunk)]."""
    chunks, sample, c = [], 0, 1
    while sample < n_samples:
        per = [p for first, p in runs if first <= c][-1]
        count = min(per, n_samples - sample)
        chunks.append((sample, count))
        sample += count
        c += 1
    return chunks


def make_big(path, unmerged_stts=False, unmerged_stsc=False):
    """unmerged_stts: one stts entry per sample (all 1024), as some muxers
    write it; unmerged_stsc: one stsc entry per chunk. The layout is the same."""
    sizes = [big_size(i) for i in range(BIG_SAMPLES)]
    runs = [(1, BIG_FIRST_CHUNK), (2, BIG_PER_CHUNK)]
    chunks = chunk_layout(BIG_SAMPLES, runs)
    stts_runs = [(1, 1024)] * BIG_SAMPLES if unmerged_stts else [(BIG_SAMPLES, 1024)]
    stsc_runs = [(c + 1, count) for c, (_, count) in enumerate(chunks)] if unmerged_stsc else runs
    ftyp = box(b"ftyp", b"M4B ", struct.pack(">I", 0), b"M4B isommp42")

    def moov(offsets):
        stbl = [mp4a(BIG_RATE, bytes([0x13, 0x90])), stts(stts_runs), stsc(stsc_runs), stsz(sizes),
                full(b"co64", 0, struct.pack(">I", len(offsets)), be64_array(offsets))]
        dur = BIG_SAMPLES * 1024
        return box(b"moov", mvhd(BIG_RATE, dur), trak(1, BIG_RATE, dur, stbl, b"soun", b"SoundHandler"))

    # The moov's size does not depend on the offsets' values: size it first.
    moov_len = len(moov([0] * len(chunks)))
    pos = len(ftyp) + moov_len + 16  # 16: the mdat's 64-bit header
    offsets = []
    for c, (first, count) in enumerate(chunks):
        if c and c % BIG_GAP_EVERY == 0:
            pos += BIG_GAP
        offsets.append(pos)
        pos += sum(sizes[first:first + count])
    head = ftyp + moov(offsets)
    assert len(head) == len(ftyp) + moov_len
    mdat_size = pos - len(head)
    with open(path, "wb") as f:
        f.write(head)
        f.write(struct.pack(">I4sQ", 1, b"mdat", mdat_size))
        f.seek(pos - 1)
        f.write(b"\xab")


def make_varied(path, chpl_titles):
    n = 41
    sizes = [varied_size(i) for i in range(n)]
    runs = [(1, 3), (4, 1), (6, 5)]
    chunks = chunk_layout(n, runs)
    assert len(chunks) == 11 and chunks[-1] == (36, 5)
    stts_runs = [(10, 1024), (5, 2048), (3, 512), (23, 1024)]
    duration = sum(c * d for c, d in stts_runs)  # 45568
    titles = [b"Intro", "Middle".encode("utf-16-be"), "Ünd".encode()]
    chap_texts = [titles[0], b"\xfe\xff" + titles[1], titles[2]]
    encd = box(b"encd", struct.pack(">I", 0x100))
    chap_samples = [struct.pack(">H", len(t)) + t + encd for t in chap_texts]
    chap_times = [(1, 20000), (1, 15000), (1, 10000)]  # 1000 Hz: starts at 0, 20 s, 35 s

    ftyp = box(b"ftyp", b"M4A ", struct.pack(">I", 0), b"M4A isommp42")
    # mdat payload: the audio chunks in the order 10, 9, ..., 0 with 3 junk
    # bytes before each, then the three chapter samples.
    payload = bytearray()
    audio_off = [0] * len(chunks)
    for c in reversed(range(len(chunks))):
        payload += b"\xee" * 3
        audio_off[c] = len(payload)
        first, count = chunks[c]
        for i in range(first, first + count):
            payload += bytes([i]) * sizes[i]
    chap_off = len(payload)
    for s in chap_samples:
        payload += s

    def moov(base):
        audio_stbl = [mp4a(44100, bytes([0x12, 0x10])), stts(stts_runs), stsc(runs), stsz(sizes),
                      full(b"stco", 0, struct.pack(">I", len(chunks)), be32_array([base + o for o in audio_off]))]
        # A version 1 edit list: skip 1024 priming frames, then play 1000
        # movie units (mvhd timescale 1000) = 44100 media frames.
        elst = full(b"elst", 1, struct.pack(">I", 1), struct.pack(">QqHH", 1000, 1024, 1, 0))
        tref = box(b"tref", box(b"chap", struct.pack(">I", 2)))
        audio = trak(1, 44100, duration, audio_stbl, b"soun", b"SoundHandler", box(b"edts", elst) + tref)
        text_stbl = [text_stsd(), stts(chap_times), stsc([(1, 3)]),
                     stsz([len(s) for s in chap_samples]),
                     full(b"stco", 0, struct.pack(">I", 1), struct.pack(">I", base + chap_off))]
        text = trak(2, 1000, 45000, text_stbl, b"text", b"SubtitleHandler")
        # A version 0 Nero chpl, its starts in 100 ns units.
        starts = [0, 200_000_000, 350_000_000]
        chpl = full(b"chpl", 0, bytes([len(chpl_titles)]),
                    *(struct.pack(">QB", starts[k], len(t)) + t for k, t in enumerate(chpl_titles)))
        return box(b"moov", mvhd(1000, 1000), audio, text, box(b"udta", chpl))

    moov_len = len(moov(0))
    base = len(ftyp) + moov_len + 8
    with open(path, "wb") as f:
        f.write(ftyp + moov(base) + box(b"mdat", bytes(payload)))


LAYOUT_SAMPLES = 8800
LAYOUT_PER_CHUNK = 22
LAYOUT_COVER = 155851
LAYOUT_SIZE = 8_400_000


def tag_item(typ, data_type, value):
    return box(typ, full(b"data", 0, struct.pack(">I", 0), value) if data_type == 0 else
               box(b"data", struct.pack(">II", data_type, 0), value))


def freeform(name, value):
    return box(b"----", full(b"mean", 0, b"com.apple.iTunes"), full(b"name", 0, name),
               box(b"data", struct.pack(">II", 1, 0), value))


def make_layout(path):
    sizes = [600 + (i * 31) % 97 for i in range(LAYOUT_SAMPLES)]
    runs = [(1, LAYOUT_PER_CHUNK)]
    chunks = chunk_layout(LAYOUT_SAMPLES, runs)
    dur = LAYOUT_SAMPLES * 1024
    smpb = " 00000000 00000840 000001C0 %016X 00000000 00000000" % (dur - 2112 - 448)
    cover = b"\xff\xd8\xff\xe0" + bytes((i * 7) & 0xFF for i in range(LAYOUT_COVER - 6)) + b"\xff\xd9"
    assert len(cover) == LAYOUT_COVER
    ftyp = box(b"ftyp", b"M4A ", struct.pack(">I", 0), b"M4A mp42isom")

    def moov(base):
        offsets, pos = [], base
        for first, count in chunks:
            offsets.append(pos)
            pos += sum(sizes[first:first + count])
        stbl = [mp4a(44100, bytes([0x12, 0x10])), stts([(LAYOUT_SAMPLES, 1024)]), stsc(runs), stsz(sizes),
                full(b"stco", 0, struct.pack(">I", len(offsets)), be32_array(offsets))]
        ilst = box(b"ilst",
                   tag_item(b"\xa9nam", 1, b"Fake Empire"), tag_item(b"\xa9ART", 1, b"The National"),
                   tag_item(b"\xa9alb", 1, b"Boxer"), tag_item(b"trkn", 0, struct.pack(">HHHH", 0, 1, 12, 0)),
                   tag_item(b"disk", 0, struct.pack(">HHH", 0, 1, 1)), tag_item(b"\xa9day", 1, b"2007"),
                   tag_item(b"\xa9too", 1, b"iTunes 7.4"),
                   freeform(b"iTunNORM", b" 000004A1 00000510" * 5), freeform(b"iTunSMPB", smpb.encode()),
                   *(freeform(b"Extra%d" % k, b"x" * (40 + 30 * k)) for k in range(5)),
                   tag_item(b"covr", 13, cover), tag_item(b"\xa9lyr", 1, b"la " * 200),
                   tag_item(b"aART", 1, b"The National Band"), tag_item(b"cprt", 1, b"(P) 2007"))
        meta = full(b"meta", 0, hdlr(b"mdir", b""), ilst, box(b"free", b"\0" * 9228))
        return box(b"moov", mvhd(44100, dur), trak(1, 44100, dur, stbl, b"soun", b"SoundHandler"),
                   box(b"udta", meta))

    moov_len = len(moov(0))
    free = box(b"free")
    base = len(ftyp) + moov_len + len(free) + 8
    with open(path, "wb") as f:
        f.write(ftyp + moov(base) + free + struct.pack(">I4s", LAYOUT_SIZE - base + 8, b"mdat"))
        f.seek(LAYOUT_SIZE - 1)
        f.write(b"\0")


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: make_big_mp4.py <outdir>")
    out = sys.argv[1]
    make_layout(out + "/layout.m4a")
    make_big(out + "/big.m4b")
    make_big(out + "/big_unmerged_stts.m4b", unmerged_stts=True)
    make_big(out + "/big_unmerged_stsc.m4b", unmerged_stsc=True)
    # The chpl disagrees with the chapter track in count (the track wins)...
    make_varied(out + "/varied.m4a", [b"Old", b"List"])
    # ...or agrees (the chpl wins).
    make_varied(out + "/varied_chpl.m4a", [b"Alpha", b"Beta", b"Gamma"])


if __name__ == "__main__":
    main()
