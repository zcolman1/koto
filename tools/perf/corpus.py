#!/usr/bin/env python3
"""Deterministic benchmark music corpus for koto performance runs.

Builds a 60-album, A-Z library (~480 tracks, 60 distinct 600x600 JPEG covers,
and 6 multi-album 35 s 16-bit 44.1 kHz FLAC tracks for realistic playback and
cross-cover Now Playing swipes) under build/perf-corpus/ and syncs + pre-scans
it into /data/mnt/sd_0/.koto-perf/ on the R1.

Because .koto-perf starts with a dot, normal koto library scans ignore it.
"""
import argparse
import concurrent.futures
from datetime import date, timedelta
import hashlib
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tarfile
import time
from pathlib import Path

CORPUS_VERSION = 1
STRESS_VERSION = 1
REMOTE_BASE = "/data/mnt/sd_0/.koto-perf"
REMOTE_MUSIC = f"{REMOTE_BASE}/music"
REMOTE_DB = f"{REMOTE_BASE}/library.db"
REMOTE_MANIFEST = f"{REMOTE_BASE}/manifest.json"

STRESS_REMOTE_BASE = "/data/mnt/sd_0/.koto-perf-stress"
STRESS_REMOTE_MUSIC = f"{STRESS_REMOTE_BASE}/music"
STRESS_REMOTE_DB = f"{STRESS_REMOTE_BASE}/library.db"
STRESS_REMOTE_MANIFEST = f"{STRESS_REMOTE_BASE}/manifest.json"

STRESS_COVERS = 260
STRESS_ARTISTS = 500
STRESS_ALBUMS = 2500
STRESS_TRACKS_PER_ALBUM = 12  # 2500 * 12 = 30,000 tracks
STRESS_QUEUE_COUNT = 6

STRESS_GENRES = [
    "Electronic", "Ambient", "Jazz", "Indie", "Classical", "Folk",
    "Rock", "Soul", "Soundtrack", "Post-Rock", "Acoustic", "Synthwave",
]
STRESS_ADJS = [
    "Amber", "Blue", "Crimson", "Distant", "Electric", "Fading", "Glass", "Hollow",
    "Indigo", "Jade", "Kinetic", "Lunar", "Midnight", "Northern", "Ochre", "Pale",
    "Quiet", "Radiant", "Silver", "Tidal", "Umber", "Velvet", "Winter", "Xenon",
    "Yellow", "Zenith",
]
STRESS_NOUNS = [
    "Horizon", "Meridian", "Signal", "Echo", "Harbour", "Monolith", "Drift", "Nocturne",
    "Transit", "Orbit", "Passage", "Garden", "Static", "Almanac", "Compass", "Lantern",
    "Tide", "Pulse", "Study", "Relay", "Dunes", "Coda", "Rain", "Coast", "Field", "Sky",
]
STRESS_ARTIST_FIRST = [
    "Alba", "Bram", "Clara", "Dorian", "Elowen", "Freya", "Gideon", "Hana", "Ida", "Jonas",
    "Kai", "Lena", "Maren", "Nora", "Orla", "Petra", "Quentin", "Rowan", "Soren", "Tessa",
    "Una", "Vera", "Wren", "Xander", "Yara", "Zane",
]
STRESS_ARTIST_LAST = [
    "Solis", "Okafor", "Nordin", "Vale", "Hart", "Lind", "Moss", "Mori", "Sorensen", "Reed",
    "Moreno", "Park", "Holm", "Brandt", "Quinn", "Kolar", "Hale", "Ellis", "Berg", "Ward",
    "Brooks", "Novak", "Hayes", "Cruz", "Demir", "Porter",
]

# 60 deterministic albums spanning A-Z (at least 2 per letter for A-Z strip coverage,
# and 60 distinct covers so scrolling exceeds the 2 MiB thumbcache).
# Tuple: (album_title, artist, year, genre)
ALBUM_SPECS = [
    ("Amber Horizon", "Alba Solis", 2021, "Electronic"),
    ("Afterglow", "Ander Vance", 2019, "Ambient"),
    ("Blue Meridian", "Bram Okafor", 2022, "Jazz"),
    ("Broken Compass", "Boreal Echo", 2018, "Indie"),
    ("City at Night", "Cinder Lane", 2020, "Electronic"),
    ("Cobalt Rain", "Clara Nordin", 2023, "Classical"),
    ("Driftwood Tales", "Dorian Vale", 2017, "Folk"),
    ("Dusk Telemetry", "Delta Nine", 2021, "Electronic"),
    ("Electric Garden", "Elowen Hart", 2022, "Indie"),
    ("Evening Static", "Ember Choir", 2016, "Ambient"),
    ("Fjord Signals", "Freya Lind", 2020, "Folk"),
    ("First Snow", "Fathom Line", 2019, "Classical"),
    ("Glass Harbour", "Gideon Moss", 2021, "Jazz"),
    ("Golden Hour", "Gale Force", 2023, "Indie"),
    ("Harbour Lights", "Hana Mori", 2018, "Ambient"),
    ("Hollow Pines", "Henrik Sol", 2020, "Folk"),
    ("Indigo Drift", "Ida Sorensen", 2022, "Electronic"),
    ("Ironwood", "Ivo Novak", 2017, "Rock"),
    ("Jade Monsoon", "Juno Park", 2021, "Jazz"),
    ("January Tape", "Jonas Reed", 2019, "Indie"),
    ("Kinetic Bloom", "Kai Moreno", 2023, "Electronic"),
    ("Kestrel Flight", "Kira Weiss", 2018, "Folk"),
    ("Lantern Walk", "Lena Park", 2020, "Ambient"),
    ("Low Tide", "Luca Ferri", 2022, "Jazz"),
    ("Midnight Relay", "Maren Holm", 2021, "Electronic"),
    ("Monolith", "Milo Thorne", 2016, "Rock"),
    ("Northern Lights", "Nora Brandt", 2021, "Ambient"),
    ("Nocturne Four", "Niels Krogh", 2019, "Classical"),
    ("Ochre Dunes", "Orla Quinn", 2022, "Folk"),
    ("Open Water", "Oskar Lind", 2020, "Indie"),
    ("Paper Boats", "Petra Kolar", 2020, "Folk"),
    ("Polar Night", "Pillar Sound", 2023, "Ambient"),
    ("Quiet Hours", "Quentin Hale", 2018, "Jazz"),
    ("Quartz Field", "Qiana Reyes", 2021, "Electronic"),
    ("Redwood Haze", "Rowan Ellis", 2019, "Indie"),
    ("Riverstone", "Rina Sato", 2022, "Classical"),
    ("Silver Transit", "Soren Berg", 2021, "Electronic"),
    ("Slow Drive", "Sable Coast", 2020, "Indie"),
    ("Sunset Tapes", "Solstice Trio", 2023, "Jazz"),
    ("Timberline", "Tessa Ward", 2018, "Folk"),
    ("Tidal Pulse", "Tomas Vega", 2022, "Electronic"),
    ("Twilight Study", "Taro Yamada", 2019, "Classical"),
    ("Umber Skies", "Una Brooks", 2020, "Ambient"),
    ("Undercurrent", "Ulrik Holm", 2021, "Rock"),
    ("Velvet Orbit", "Vera Novak", 2023, "Electronic"),
    ("Vapor Trail", "Vance Trio", 2017, "Jazz"),
    ("Winter Almanac", "Wren Hayes", 2021, "Folk"),
    ("Warm Static", "Weston Cole", 2019, "Indie"),
    ("White Cedar", "Willa Frost", 2022, "Ambient"),
    ("Xenon Garden", "Xander Cruz", 2020, "Electronic"),
    ("Xylem", "Xenia Polak", 2018, "Classical"),
    ("Yellowstone FM", "Yara Demir", 2022, "Indie"),
    ("Yearling", "Yuki Tanaka", 2021, "Folk"),
    ("Zephyr Code", "Zane Porter", 2023, "Electronic"),
    ("Zenith Brass", "Zara Alver", 2019, "Jazz"),
    ("Zero Meridian", "Zev Klein", 2020, "Ambient"),
    ("Arcadia Loop", "Alba Solis", 2022, "Electronic"),
    ("Cinder Coast", "Cinder Lane", 2021, "Electronic"),
    ("Meadowlark", "Maren Holm", 2020, "Folk"),
    ("Solstice Tape", "Soren Berg", 2023, "Ambient"),
]

TRACK_NOUNS = [
    "Prelude", "Drift", "Signal", "Passage", "Echo", "Horizon", "Lantern", "Coda",
]

# Six distinct albums contribute the 6 long (35 s) lossless FLAC tracks that form the
# default playback queue so Now Playing cover-swipes cross distinct covers & backdrops.
QUEUE_ALBUM_INDICES = [0, 4, 8, 12, 16, 20]

# Distinct cover palette triplets (c0, c1, c2) & gradient types so covers have rich
# varied luminance/hue for blur, mesh, duotone, and reflection backdrops.
GRAD_TYPES = ["linear", "radial", "circular", "spiral"]
PALETTES = [
    ("0x1e3a8a", "0x22d3ee", "0x0f172a"),
    ("0xf59e0b", "0x7c2d12", "0x1c1917"),
    ("0x7e22ce", "0xdb2777", "0x111827"),
    ("0xfb923c", "0xfde047", "0xbe123c"),
    ("0xe5e7eb", "0x94a3b8", "0x334155"),
    ("0x065f46", "0x84cc16", "0x064e3b"),
    ("0x991b1b", "0xf97316", "0x450a0a"),
    ("0x0f766e", "0x5eead4", "0x134e4a"),
    ("0x4338ca", "0xa5b4fc", "0x1e1b4b"),
    ("0xb45309", "0xfcd34d", "0x451a03"),
    ("0x86198f", "0xf472b6", "0x2e1065"),
    ("0x15803d", "0xbef264", "0x052e16"),
]


def corpus_spec_hash():
    payload = json.dumps({
        "version": CORPUS_VERSION,
        "albums": ALBUM_SPECS,
        "queue_indices": QUEUE_ALBUM_INDICES,
        "track_nouns": TRACK_NOUNS,
    }, sort_keys=True).encode()
    return hashlib.sha256(payload).hexdigest()[:16]


def queue_rel_paths():
    paths = []
    for idx in QUEUE_ALBUM_INDICES:
        album, artist, _, _ = ALBUM_SPECS[idx]
        paths.append(f"{artist}/{album}/01 {TRACK_NOUNS[0]}.flac")
    return paths


def _run(cmd, timeout=120):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, timeout=timeout)
    if r.returncode != 0:
        raise RuntimeError(f"command failed ({r.returncode}): {cmd}\n{r.stdout}{r.stderr}")
    return r.stdout


def _ffmpeg(*args):
    _run(["ffmpeg", "-v", "error", "-nostdin", "-y", *args])


def _make_base_audio(cache_dir: Path):
    """Generates two realistic FLAC sources:
    - long.flac: 35 s stereo 44.1 kHz 16-bit multi-harmonic chord + pink noise (~700 kbps,
      so FLAC decoding and SD I/O do real work rather than trivial silence compression).
    - short.flac: 1.5 s stereo 44.1 kHz 16-bit clip for library browsing tracks.
    """
    long_flac = cache_dir / "_base_long.flac"
    short_flac = cache_dir / "_base_short.flac"
    if not long_flac.exists():
        # Mix pink noise (-24 dB) with a rich stereo chord so LPC residuals are realistic.
        filt = (
            "anoisesrc=d=35:c=pink:r=44100:a=0.06:s=42[n];"
            "aevalsrc=0.14*sin(2*PI*220*t)+0.10*sin(2*PI*277.18*t)+0.09*sin(2*PI*329.63*t)+0.06*sin(2*PI*440*t)"
            "|0.14*sin(2*PI*221*t)+0.10*sin(2*PI*278.5*t)+0.09*sin(2*PI*331*t)+0.06*sin(2*PI*442*t)"
            ":s=44100:d=35[c];"
            "[n][c]amix=inputs=2:normalize=0"
        )
        _ffmpeg("-filter_complex", filt, "-c:a", "flac", "-sample_fmt", "s16", long_flac)
    if not short_flac.exists():
        filt = (
            "aevalsrc=0.15*sin(2*PI*330*t)+0.10*sin(2*PI*440*t)"
            "|0.15*sin(2*PI*332*t)+0.10*sin(2*PI*443*t):s=44100:d=1.5"
        )
        _ffmpeg("-filter_complex", filt, "-c:a", "flac", "-sample_fmt", "s16", short_flac)
    return long_flac, short_flac


def _build_album(idx, music_root: Path, long_flac: Path, short_flac: Path):
    album, artist, year, genre = ALBUM_SPECS[idx]
    adir = music_root / artist / album
    adir.mkdir(parents=True, exist_ok=True)
    pal = PALETTES[idx % len(PALETTES)]
    gtype = GRAD_TYPES[idx % len(GRAD_TYPES)]
    grad = f"gradients=s=600x600:c0={pal[0]}:c1={pal[1]}:c2={pal[2]}:n=3:type={gtype}:seed={idx + 3}"
    _ffmpeg("-f", "lavfi", "-i", grad, "-q:v", "4", "-frames:v", "1", adir / "cover.jpg")

    is_queue_album = idx in QUEUE_ALBUM_INDICES
    for t_idx, noun in enumerate(TRACK_NOUNS, 1):
        src = long_flac if (is_queue_album and t_idx == 1) else short_flac
        title = f"{noun}" if t_idx == 1 else f"{noun} {idx + 1}"
        out = adir / f"{t_idx:02d} {noun}.flac"
        _ffmpeg(
            "-i", src, "-map", "0:a", "-c", "copy",
            "-metadata", f"title={title}",
            "-metadata", f"artist={artist}",
            "-metadata", f"album_artist={artist}",
            "-metadata", f"album={album}",
            "-metadata", f"date={year}",
            "-metadata", f"genre={genre}",
            "-metadata", f"track={t_idx}",
            out,
        )


def build_local_corpus(cache_dir: Path, force: bool = False):
    """Generates the corpus in cache_dir if missing or outdated. Returns manifest dict."""
    spec_hash = corpus_spec_hash()
    manifest_path = cache_dir / "manifest.json"
    tar_path = cache_dir / "corpus.tar"
    music_dir = cache_dir / "music"

    if not force and manifest_path.exists() and tar_path.exists():
        try:
            m = json.loads(manifest_path.read_text())
            if m.get("version") == CORPUS_VERSION and m.get("hash") == spec_hash:
                return m
        except (OSError, ValueError):
            pass

    if music_dir.exists():
        shutil.rmtree(music_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    music_dir.mkdir(parents=True, exist_ok=True)

    print(f"corpus: generating {len(ALBUM_SPECS)} albums into {cache_dir} ...", flush=True)
    long_flac, short_flac = _make_base_audio(cache_dir)
    workers = min(8, os.cpu_count() or 4)
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(_build_album, i, music_dir, long_flac, short_flac) for i in range(len(ALBUM_SPECS))]
        for f in futs:
            f.result()

    manifest = {
        "version": CORPUS_VERSION,
        "hash": spec_hash,
        "albums": len(ALBUM_SPECS),
        "tracks": len(ALBUM_SPECS) * len(TRACK_NOUNS),
        "queue_paths": queue_rel_paths(),
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")

    with tarfile.open(tar_path, "w") as tf:
        tf.add(music_dir, arcname="music")
    return manifest


def _adb(*args, check=True, timeout=180):
    r = subprocess.run(["adb", *[str(a) for a in args]], capture_output=True, text=True, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError(f"adb {args} failed ({r.returncode}): {r.stdout}{r.stderr}")
    return r


def ensure_device_corpus(cache_dir: Path, r1player_bin: Path, force: bool = False):
    """Ensures the standardized benchmark corpus exists and is scanned on the R1."""
    manifest = build_local_corpus(cache_dir, force=force)
    want_hash = manifest["hash"]

    if not force:
        r = _adb("shell", f"cat {REMOTE_MANIFEST} 2>/dev/null || true", check=False)
        try:
            remote = json.loads(r.stdout.strip())
            if (remote.get("version") == CORPUS_VERSION
                    and remote.get("hash") == want_hash):
                db_ok = _adb("shell", f"[ -s {REMOTE_DB} ] && echo OK || echo NO").stdout.strip()
                if db_ok == "OK":
                    return manifest
        except ValueError:
            pass

    # Verify the SD card is mounted before writing.
    mnt = _adb("shell", "mount | grep '/sd_0' || true").stdout.strip()
    if not mnt:
        raise RuntimeError("SD card is not mounted at /data/mnt/sd_0 on the R1")

    tar_path = cache_dir / "corpus.tar"
    print(f"corpus: pushing {tar_path.stat().st_size / (1024 * 1024):.1f} MiB corpus to {REMOTE_BASE} ...", flush=True)
    _adb("shell", f"rm -rf {REMOTE_BASE} && mkdir -p {REMOTE_BASE}")
    _adb("push", tar_path, f"{REMOTE_BASE}/corpus.tar")
    _adb("shell", f"tar -xf {REMOTE_BASE}/corpus.tar -C {REMOTE_BASE} && rm -f {REMOTE_BASE}/corpus.tar")

    # Pre-scan with the target r1player binary so library.db + packed covers are ready.
    print("corpus: scanning benchmark library on R1 ...", flush=True)
    _adb("push", r1player_bin, "/tmp/r1player")
    _adb("shell", "chmod +x /tmp/r1player")
    scan_out = _adb(
        "shell",
        f"R1_LIBRARY_ROOT={REMOTE_MUSIC} R1_LIBRARY_DB={REMOTE_DB} /tmp/r1player --scan",
        timeout=240,
    ).stdout
    if "scan:" not in scan_out:
        raise RuntimeError(f"corpus scan failed:\n{scan_out}")
    print(f"corpus: {scan_out.strip()}", flush=True)

    _adb("push", cache_dir / "manifest.json", REMOTE_MANIFEST)
    return manifest


def stress_spec_hash():
    payload = json.dumps({
        "version": STRESS_VERSION,
        "covers": STRESS_COVERS,
        "artists": STRESS_ARTISTS,
        "albums": STRESS_ALBUMS,
        "tracks_per_album": STRESS_TRACKS_PER_ALBUM,
        "queue_count": STRESS_QUEUE_COUNT,
    }, sort_keys=True).encode()
    return hashlib.sha256(payload).hexdigest()[:16]


def _sortkey(text: str, strip_articles: bool = True) -> str:
    s = text.strip().lower()
    if strip_articles:
        for art in ("the ", "an ", "a "):
            if s.startswith(art) and len(s) > len(art):
                s = s[len(art):].lstrip()
                break
    return s


def _stress_queue_rel_paths():
    return [f"Queue/Album {i + 1:02d}/01 Prelude.flac" for i in range(STRESS_QUEUE_COUNT)]


def _make_hires_flac(cache_dir: Path) -> Path:
    """Generates a 25 s 24-bit/96 kHz stereo FLAC with rich spectral content (~2 Mbps)."""
    out = cache_dir / "_base_hires_96k24.flac"
    if not out.exists():
        filt = (
            "anoisesrc=d=25:c=pink:r=96000:a=0.05:s=99[n];"
            "aevalsrc=0.14*sin(2*PI*220*t)+0.10*sin(2*PI*277.18*t)+0.09*sin(2*PI*329.63*t)+0.06*sin(2*PI*440*t)"
            "|0.14*sin(2*PI*221*t)+0.10*sin(2*PI*278.5*t)+0.09*sin(2*PI*331*t)+0.06*sin(2*PI*442*t)"
            ":s=96000:d=25[c];"
            "[n][c]amix=inputs=2:normalize=0"
        )
        _ffmpeg("-filter_complex", filt, "-c:a", "flac", "-sample_fmt", "s32", "-bits_per_raw_sample", "24", out)
    return out


def _make_tiny_flac(cache_dir: Path) -> Path:
    out = cache_dir / "_base_tiny.flac"
    if not out.exists():
        _ffmpeg(
            "-filter_complex", "aevalsrc=0.1*sin(2*PI*440*t)|0.1*sin(2*PI*442*t):s=44100:d=0.2",
            "-c:a", "flac", "-sample_fmt", "s16", out,
        )
    return out


def _build_cover_seed(idx: int, seed_root: Path, tiny_flac: Path):
    d = seed_root / f"c{idx:03d}"
    d.mkdir(parents=True, exist_ok=True)
    pal = PALETTES[idx % len(PALETTES)]
    gtype = GRAD_TYPES[idx % len(GRAD_TYPES)]
    # Mix palette order & seed so all 260 covers are visually and hash-distinct.
    c0, c1, c2 = pal[idx % 3], pal[(idx + 1) % 3], pal[(idx + 2) % 3]
    grad = f"gradients=s=600x600:c0={c0}:c1={c1}:c2={c2}:n=3:type={gtype}:seed={idx + 101}"
    _ffmpeg("-f", "lavfi", "-i", grad, "-q:v", "4", "-frames:v", "1", d / "cover.jpg")
    _ffmpeg(
        "-i", tiny_flac, "-map", "0:a", "-c", "copy",
        "-metadata", f"title=Seed {idx}",
        "-metadata", f"artist=Seed Artist {idx}",
        "-metadata", f"album_artist=Seed Artist {idx}",
        "-metadata", f"album=Seed Album {idx}",
        "-metadata", "track=1",
        d / "01.flac",
    )


def _populate_stress_db(db_path: Path, cover_pool: list, real_queue_info: list):
    """Expands a scanned schema-v12 library.db to 30,000 tracks / 2,500 albums / 500 artists."""
    conn = sqlite3.connect(str(db_path))
    conn.execute("PRAGMA synchronous = OFF")
    conn.execute("PRAGMA temp_store = MEMORY")
    cur = conn.cursor()

    # Clear seed rows while keeping the exact schema, triggers, indexes, and meta rows.
    cur.execute("DELETE FROM tracks")
    cur.execute("DELETE FROM albums")
    cur.execute("DELETE FROM artists")
    cur.execute("DELETE FROM playlists")
    cur.execute("DELETE FROM genres")
    cur.execute("DELETE FROM track_marks")

    # 500 deterministic artists spread across A-Z.
    artists = []
    for i in range(STRESS_ARTISTS):
        first = STRESS_ARTIST_FIRST[i % 26]
        last = STRESS_ARTIST_LAST[(i // 26) % 26]
        suffix = f" {i // 676 + 1}" if i >= 676 else (f" {(i // 26) + 1}" if i >= 26 else "")
        name = f"{first} {last}{suffix}"
        artists.append((i + 1, name, _sortkey(name), 0, 0))
    cur.executemany("INSERT INTO artists(id, name, name_key, tracks, albums) VALUES(?,?,?,?,?)", artists)

    base_ts = int(time.time()) - 86400 * 180
    albums_rows = []
    tracks_rows = []
    track_id = 1

    # Queue albums occupy the first STRESS_QUEUE_COUNT albums so their real hi-res FLAC files
    # sit in music/Queue/Album NN/01 Prelude.flac with distinct packed covers.
    for a_idx in range(STRESS_ALBUMS):
        album_id = a_idx + 1
        artist_id = (a_idx % STRESS_ARTISTS) + 1
        artist_name = artists[artist_id - 1][1]
        artist_key = artists[artist_id - 1][2]
        adj = STRESS_ADJS[a_idx % 26]
        noun = STRESS_NOUNS[(a_idx // 26) % 26]
        vol = a_idx // (26 * 26)
        title = f"{adj} {noun}" if vol == 0 else f"{adj} {noun} Vol {vol + 1}"
        # Keep the 6 queue albums uniquely named and easily searchable ("Amber ...").
        if a_idx < STRESS_QUEUE_COUNT:
            title = f"Amber Stress {a_idx + 1:02d}"
        title_key = _sortkey(title)
        identity = f"a\x1f{title}\x1f{artist_name}"
        year = 1978 + (a_idx % 48)
        genre = STRESS_GENRES[a_idx % len(STRESS_GENRES)]
        genre_key = _sortkey(genre, strip_articles=False)
        cover_src, cover_color = cover_pool[a_idx % len(cover_pool)]
        added = base_ts + a_idx * 3600

        is_queue = a_idx < STRESS_QUEUE_COUNT
        if is_queue:
            codec, rate, bits, kbps, fmt = "FLAC", 96000, 24, 2200, "FLAC 24/96"
        else:
            kind = a_idx % 4
            if kind == 0:
                codec, rate, bits, kbps, fmt = "FLAC", 44100, 16, 850, "FLAC 16/44.1"
            elif kind == 1:
                codec, rate, bits, kbps, fmt = "FLAC", 96000, 24, 2400, "FLAC 24/96"
            elif kind == 2:
                codec, rate, bits, kbps, fmt = "MP3", 44100, 16, 320, "MP3 320k"
            else:
                codec, rate, bits, kbps, fmt = "AAC", 44100, 16, 256, "AAC 256k"

        alb_dur = 0
        for t_num in range(1, STRESS_TRACKS_PER_ALBUM + 1):
            t_noun = STRESS_NOUNS[(a_idx + t_num) % len(STRESS_NOUNS)]
            t_title = f"{STRESS_ADJS[(a_idx * 3 + t_num) % 26]} {t_noun} {t_num:02d}"
            if is_queue and t_num == 1:
                rel_path, fsize, mtime = real_queue_info[a_idx]
                folder = rel_path.rsplit("/", 1)[0]
                t_title = f"Amber Prelude {a_idx + 1:02d}"
                dur_ms = 25000
            else:
                folder = f"Lib/{artist_id:03d}/{album_id:04d}"
                rel_path = f"{folder}/{t_num:02d} {t_noun}.flac"
                fsize = 18_000_000 + (track_id % 1000) * 1024
                mtime = added
                dur_ms = 180_000 + ((a_idx * 17 + t_num * 31) % 180) * 1000
            alb_dur += dur_ms
            tracks_rows.append((
                track_id, rel_path, folder, mtime, fsize,
                t_title, artist_name, artist_name, title, genre,
                1, t_num, year, dur_ms, rate, bits, 2, codec, kbps, 0,
                0, 0, "", _sortkey(t_title), album_id, artist_id, 1,
                added, genre_key, None, None, None, None,
                "", "", "", "", None,
            ))
            track_id += 1

        albums_rows.append((
            album_id, identity, title, title_key, artist_name, artist_key, artist_id,
            year, STRESS_TRACKS_PER_ALBUM, alb_dur, fmt, added, cover_src, 1, cover_color,
        ))

    cur.executemany(
        "INSERT INTO albums(id, identity, title, title_key, artist, artist_key, artist_id,"
        " year, tracks, duration_ms, format, added, cover_src, cover_state, color)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        albums_rows,
    )
    cur.executemany(
        "INSERT INTO tracks(id, path, folder, mtime, size, title, artist, album_artist, album, genre,"
        " disc, number, year, duration_ms, rate, bits, channels, codec, kbps, is_book,"
        " cover_offset, cover_length, cover_mime, title_key, album_id, artist_id, seen,"
        " added, genre_key, rg_track_gain, rg_track_peak, rg_album_gain, rg_album_peak,"
        " series, series_part, series_key, author_key, series_num)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        tracks_rows,
    )

    # Refresh summary tables exactly as library_writer_refresh_summary() does.
    cur.execute(
        "INSERT INTO genres(genre_key, name, albums) "
        "SELECT genre_key, min(genre), count(DISTINCT album_id) FROM tracks "
        "WHERE is_book = 0 AND genre_key != '' GROUP BY genre_key"
    )
    cur.execute(
        "INSERT INTO track_marks(place, title_key, path) "
        "SELECT n, title_key, path FROM ("
        "  SELECT title_key, path, row_number() OVER (ORDER BY title_key, path) - 1 AS n "
        "  FROM tracks WHERE is_book = 0"
        ") WHERE n % 1024 = 0"
    )
    cur.execute("UPDATE meta SET value = (SELECT count(*) FROM tracks WHERE is_book = 0) WHERE name = 'music_tracks'")
    cur.execute(
        "UPDATE meta SET value = (SELECT count(*) FROM artists ar WHERE EXISTS "
        "(SELECT 1 FROM tracks t WHERE t.artist_id = ar.id AND t.is_book = 0)) WHERE name = 'music_artists'"
    )
    cur.execute(
        "UPDATE artists SET "
        "tracks = (SELECT count(*) FROM tracks WHERE artist_id = artists.id AND is_book = 0), "
        "albums = (SELECT count(DISTINCT album_id) FROM tracks WHERE artist_id = artists.id AND is_book = 0)"
    )
    cur.execute("UPDATE meta SET value = 0 WHERE name = 'summary_stale'")
    cur.execute("ANALYZE")
    conn.commit()
    conn.execute("PRAGMA journal_mode = DELETE")
    conn.close()
    return albums_rows, tracks_rows


def _populate_stress_user_db(user_db_path: Path, albums_rows: list, tracks_rows: list):
    """Builds a populated schema-v2 user.db so Control Panel recent/most/listening widgets do real work."""
    if user_db_path.exists():
        user_db_path.unlink()
    conn = sqlite3.connect(str(user_db_path))
    conn.executescript("""
        CREATE TABLE favourites(path TEXT PRIMARY KEY, added INTEGER NOT NULL);
        CREATE TABLE favourite_albums(identity TEXT PRIMARY KEY, added INTEGER NOT NULL);
        CREATE TABLE books(key TEXT PRIMARY KEY, file TEXT NOT NULL, pos_ms INTEGER NOT NULL,
            paused_at INTEGER NOT NULL, finished INTEGER NOT NULL DEFAULT 0, played_at INTEGER NOT NULL,
            listened_ms INTEGER NOT NULL DEFAULT 0);
        CREATE TABLE plays(path TEXT PRIMARY KEY, count INTEGER NOT NULL, last INTEGER NOT NULL);
        CREATE INDEX plays_last ON plays(last);
        CREATE TABLE listening(day TEXT NOT NULL, kind INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, kind));
        CREATE TABLE shows(id INTEGER PRIMARY KEY AUTOINCREMENT, feed TEXT NOT NULL UNIQUE,
            title TEXT NOT NULL, author TEXT NOT NULL, cover_url TEXT NOT NULL, cover_key TEXT NOT NULL,
            added INTEGER NOT NULL, checked INTEGER NOT NULL, speed INTEGER NOT NULL DEFAULT 0,
            cover_failed TEXT NOT NULL DEFAULT '', subscribed INTEGER NOT NULL DEFAULT 1);
        CREATE TABLE episodes(id INTEGER PRIMARY KEY AUTOINCREMENT, show INTEGER NOT NULL,
            guid TEXT NOT NULL, title TEXT NOT NULL, url TEXT NOT NULL, file TEXT NOT NULL DEFAULT '',
            published INTEGER NOT NULL, found INTEGER NOT NULL, played_at INTEGER NOT NULL DEFAULT 0,
            duration_ms INTEGER NOT NULL, size INTEGER NOT NULL, pos_ms INTEGER NOT NULL DEFAULT 0,
            listened_ms INTEGER NOT NULL DEFAULT 0, played INTEGER NOT NULL DEFAULT 0, placed INTEGER NOT NULL DEFAULT 0,
            paused_at INTEGER NOT NULL DEFAULT 0, partial TEXT NOT NULL DEFAULT '', UNIQUE(show, guid));
        CREATE INDEX episodes_show ON episodes(show, published);
        CREATE TABLE bookmarks(id INTEGER PRIMARY KEY AUTOINCREMENT, key TEXT NOT NULL,
            file TEXT NOT NULL, pos_ms INTEGER NOT NULL, added INTEGER NOT NULL);
        CREATE INDEX bookmarks_key ON bookmarks(key);
        CREATE TRIGGER episode_bookmarks AFTER DELETE ON episodes BEGIN
            DELETE FROM bookmarks WHERE key = 'pod:' || OLD.id; END;
        CREATE TABLE scrobbles(id INTEGER PRIMARY KEY AUTOINCREMENT, artist TEXT NOT NULL,
            title TEXT NOT NULL, album TEXT NOT NULL, started INTEGER NOT NULL, duration_s INTEGER NOT NULL);
        CREATE TABLE stations(id INTEGER PRIMARY KEY, uuid TEXT NOT NULL UNIQUE,
            name TEXT NOT NULL, url TEXT NOT NULL, codec TEXT NOT NULL, bitrate INTEGER NOT NULL,
            country TEXT NOT NULL, favicon TEXT NOT NULL, position INTEGER NOT NULL,
            homepage TEXT NOT NULL DEFAULT '');
        CREATE TABLE play_log(id INTEGER PRIMARY KEY, at INTEGER NOT NULL, day TEXT NOT NULL,
            path TEXT NOT NULL, title TEXT NOT NULL, artist TEXT NOT NULL, album TEXT NOT NULL,
            album_identity TEXT NOT NULL, duration_ms INTEGER NOT NULL);
        CREATE INDEX play_log_day ON play_log(day);
        CREATE TABLE recap_summary(from_day TEXT NOT NULL, to_day TEXT NOT NULL,
            plays INTEGER NOT NULL, music_ms INTEGER NOT NULL, artist TEXT NOT NULL, album1 TEXT NOT NULL,
            album2 TEXT NOT NULL, album3 TEXT NOT NULL, album4 TEXT NOT NULL, PRIMARY KEY(from_day, to_day));
        CREATE TABLE recap_covers(from_day TEXT NOT NULL, to_day TEXT NOT NULL, rank INTEGER NOT NULL,
            album_identity TEXT NOT NULL, PRIMARY KEY(from_day, to_day, rank));
        CREATE TABLE playlist_plays(path TEXT PRIMARY KEY, last INTEGER NOT NULL);
        PRAGMA user_version = 2;
    """)

    now = int(time.time())
    today = date.today()
    cur = conn.cursor()

    # 2,000 played tracks across 250 albums (so Recently played & Most played strips join heavily).
    plays = []
    play_log = []
    log_id = 1
    album_id_to_identity = {a[0]: a[1] for a in albums_rows}
    for i in range(2000):
        tr = tracks_rows[i * 15 % len(tracks_rows)]
        rel_path, title, artist, album, dur_ms, alb_id = tr[1], tr[5], tr[6], tr[8], tr[13], tr[24]
        count = 1 + ((i * 7) % 42)
        last = now - i * 900
        plays.append((rel_path, count, last))
        day_str = (today - timedelta(days=i % 90)).isoformat()
        play_log.append((log_id, last, day_str, rel_path, title, artist, album, album_id_to_identity[alb_id], dur_ms))
        log_id += 1
    cur.executemany("INSERT OR IGNORE INTO plays(path, count, last) VALUES(?,?,?)", plays)
    cur.executemany(
        "INSERT INTO play_log(id, at, day, path, title, artist, album, album_identity, duration_ms) "
        "VALUES(?,?,?,?,?,?,?,?,?)",
        play_log,
    )

    # 30 days of listening totals including all 7 days of the current week.
    listen_rows = []
    for d in range(30):
        day_str = (today - timedelta(days=d)).isoformat()
        music_ms = (25 + (d * 19) % 95) * 60_000
        listen_rows.append((day_str, 0, music_ms))
        if d % 3 == 0:
            listen_rows.append((day_str, 1, 20 * 60_000))
    cur.executemany("INSERT INTO listening(day, kind, ms) VALUES(?,?,?)", listen_rows)

    fav_tracks = [(tracks_rows[i * 100][1], now - i * 600) for i in range(200)]
    fav_albums = [(albums_rows[i * 40][1], now - i * 1200) for i in range(50)]
    cur.executemany("INSERT OR IGNORE INTO favourites(path, added) VALUES(?,?)", fav_tracks)
    cur.executemany("INSERT OR IGNORE INTO favourite_albums(identity, added) VALUES(?,?)", fav_albums)

    cur.execute("ANALYZE")
    conn.commit()
    conn.execute("PRAGMA journal_mode = DELETE")
    conn.close()


def build_stress_corpus(cache_dir: Path, host_bin: Path, force: bool = False):
    """Builds the 30,000-track / 2,500-album / 260-cover + user.db stress corpus on the host."""
    spec_hash = stress_spec_hash()
    manifest_path = cache_dir / "manifest.json"
    tar_path = cache_dir / "stress.tar"

    if not force and manifest_path.exists() and tar_path.exists():
        try:
            m = json.loads(manifest_path.read_text())
            if m.get("version") == STRESS_VERSION and m.get("hash") == spec_hash:
                return m
        except (OSError, ValueError):
            pass

    if not host_bin.is_file():
        raise RuntimeError(f"stress corpus builder needs host r1player at {host_bin} (run `make host`)")

    stage = cache_dir / "stage"
    seed_root = cache_dir / "_seed_covers"
    for d in (stage, seed_root):
        if d.exists():
            shutil.rmtree(d)
    cache_dir.mkdir(parents=True, exist_ok=True)
    stage.mkdir(parents=True, exist_ok=True)
    seed_root.mkdir(parents=True, exist_ok=True)

    print(f"stress corpus: generating {STRESS_COVERS} covers + {STRESS_QUEUE_COUNT} 24/96 FLAC queue tracks ...", flush=True)
    hires_flac = _make_hires_flac(cache_dir)
    tiny_flac = _make_tiny_flac(cache_dir)

    workers = min(8, os.cpu_count() or 4)
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(_build_cover_seed, i, seed_root, tiny_flac) for i in range(STRESS_COVERS)]
        for f in futs:
            f.result()

    # Scan the 260 seed covers with host r1player to produce authentic schema-v12 library.db + .r1c covers.
    db_path = stage / "library.db"
    env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
    env.update(R1_LIBRARY_ROOT=str(seed_root), R1_LIBRARY_DB=str(db_path))
    r = subprocess.run([str(host_bin), "--scan"], env=env, capture_output=True, text=True, timeout=180)
    if r.returncode != 0 or "scan:" not in r.stdout:
        raise RuntimeError(f"host cover seed scan failed:\n{r.stdout}{r.stderr}")

    conn = sqlite3.connect(str(db_path))
    cover_pool = conn.execute(
        "SELECT cover_src, color FROM albums WHERE cover_state = 1 AND cover_src != '' ORDER BY id"
    ).fetchall()
    conn.close()
    if len(cover_pool) < STRESS_COVERS:
        raise RuntimeError(f"expected {STRESS_COVERS} packed covers, got {len(cover_pool)}")

    # Materialize the 6 real 24-bit/96 kHz FLAC queue tracks in stage/music/.
    music_dir = stage / "music"
    music_dir.mkdir(parents=True, exist_ok=True)
    real_queue_info = []
    for i, rel in enumerate(_stress_queue_rel_paths()):
        out = music_dir / rel
        out.parent.mkdir(parents=True, exist_ok=True)
        _ffmpeg(
            "-i", hires_flac, "-map", "0:a", "-c", "copy",
            "-metadata", f"title=Amber Prelude {i + 1:02d}",
            "-metadata", f"artist={STRESS_ARTIST_FIRST[i]} {STRESS_ARTIST_LAST[0]}",
            "-metadata", f"album_artist={STRESS_ARTIST_FIRST[i]} {STRESS_ARTIST_LAST[0]}",
            "-metadata", f"album=Amber Stress {i + 1:02d}",
            "-metadata", "genre=Electronic",
            "-metadata", "track=1",
            out,
        )
        st = out.stat()
        real_queue_info.append((rel, st.st_size, int(st.st_mtime)))

    print(f"stress corpus: populating {STRESS_ALBUMS} albums / {STRESS_ALBUMS * STRESS_TRACKS_PER_ALBUM} tracks + user.db ...", flush=True)
    albums_rows, tracks_rows = _populate_stress_db(db_path, cover_pool, real_queue_info)
    _populate_stress_user_db(stage / "user.db", albums_rows, tracks_rows)

    shutil.rmtree(seed_root, ignore_errors=True)
    manifest = {
        "version": STRESS_VERSION,
        "hash": spec_hash,
        "tier": "stress",
        "albums": STRESS_ALBUMS,
        "artists": STRESS_ARTISTS,
        "tracks": STRESS_ALBUMS * STRESS_TRACKS_PER_ALBUM,
        "covers": len(cover_pool),
        "queue_paths": _stress_queue_rel_paths(),
        "queue_format": "FLAC 24/96",
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")

    with tarfile.open(tar_path, "w") as tf:
        for name in ("music", "covers", "library.db", "user.db"):
            tf.add(stage / name, arcname=name)
    return manifest


def ensure_stress_corpus(cache_dir: Path, host_bin: Path, force: bool = False):
    """Ensures the 30,000-track stress corpus + populated user.db + 260 covers are on the R1."""
    manifest = build_stress_corpus(cache_dir, host_bin, force=force)
    want_hash = manifest["hash"]

    if not force:
        r = _adb("shell", f"cat {STRESS_REMOTE_MANIFEST} 2>/dev/null || true", check=False)
        try:
            remote = json.loads(r.stdout.strip())
            if remote.get("version") == STRESS_VERSION and remote.get("hash") == want_hash:
                ok = _adb(
                    "shell",
                    f"[ -s {STRESS_REMOTE_DB} ] && [ -s {STRESS_REMOTE_BASE}/user.db ] && echo OK || echo NO",
                ).stdout.strip()
                if ok == "OK":
                    return manifest
        except ValueError:
            pass

    mnt = _adb("shell", "mount | grep '/sd_0' || true").stdout.strip()
    if not mnt:
        raise RuntimeError("SD card is not mounted at /data/mnt/sd_0 on the R1")

    tar_path = cache_dir / "stress.tar"
    print(f"stress corpus: pushing {tar_path.stat().st_size / (1024 * 1024):.1f} MiB to {STRESS_REMOTE_BASE} ...", flush=True)
    _adb("shell", f"rm -rf {STRESS_REMOTE_BASE} && mkdir -p {STRESS_REMOTE_BASE}")
    _adb("push", tar_path, f"{STRESS_REMOTE_BASE}/stress.tar", timeout=240)
    _adb(
        "shell",
        f"tar -xf {STRESS_REMOTE_BASE}/stress.tar -C {STRESS_REMOTE_BASE} && rm -f {STRESS_REMOTE_BASE}/stress.tar",
        timeout=240,
    )
    _adb("push", cache_dir / "manifest.json", STRESS_REMOTE_MANIFEST)
    return manifest


def main():
    repo = Path(__file__).resolve().parents[2]
    ap = argparse.ArgumentParser(description="Build and optionally sync a standardized perf corpus.")
    ap.add_argument("--tier", choices=["default", "stress"], default="default")
    ap.add_argument("--cache", type=Path, default=None)
    ap.add_argument("--sync", action="store_true", help="push (and scan if default) onto the connected R1")
    ap.add_argument("--binary", type=Path, default=repo / "build/target/r1player")
    ap.add_argument("--host-binary", type=Path, default=repo / "build/host/r1player")
    ap.add_argument("--force", action="store_true", help="rebuild (and re-push if --sync) even if cached")
    args = ap.parse_args()
    cache = args.cache or (repo / ("build/perf-corpus-stress" if args.tier == "stress" else "build/perf-corpus"))
    if args.tier == "stress":
        m = ensure_stress_corpus(cache, args.host_binary, force=args.force) if args.sync else build_stress_corpus(cache, args.host_binary, force=args.force)
    else:
        m = ensure_device_corpus(cache, args.binary, force=args.force) if args.sync else build_local_corpus(cache, force=args.force)
    print(json.dumps(m, indent=2))


if __name__ == "__main__":
    main()
