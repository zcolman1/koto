#!/usr/bin/env python3
"""Trial data, not product code: seeds a year of plays into a COPY of user.db (never the card's own), for looking at
and timing a year's recap on the R1.

Adds about N plays (default 10,000) over the year to play_log, with the matching listening rows (kind music), drawn
from the library's music tracks the way a person listens rather than from one fixed popularity:

- a few core artists, played all year, each with a standout song or two;
- seasonal albums from across the library's genres, each in rotation for a few weeks around its own peak and then
  fading, so each month has its own favourites and its own #1;
- a long tail of one-off discoveries.

Each active day has one to four sessions: an album played through in order from some track, or a shuffle of the
songs in favour that day. Sessions start at plausible hours (the commute, lunch, the evening) and their plays follow
each other by the tracks' lengths. Not every day is played: about two days in three, with one unbroken run from
2 June to 5 July, and the months weighted (a busy August, a quiet December).

--reseed first removes the year's play_log and listening rows (a copy seeded before).

usage: recap_seed_year.py [--reseed] <library.db> <user.db> [plays=10000] [year=2025]
"""
import datetime
import math
import random
import sqlite3
import sys
import time
from collections import defaultdict

args = sys.argv[1:]
reseed = "--reseed" in args
args = [a for a in args if a != "--reseed"]
if len(args) < 2:
    sys.exit(__doc__)
lib_path, ud_path = args[0], args[1]
N = int(args[2]) if len(args) > 2 else 10000
YEAR = int(args[3]) if len(args) > 3 else 2025
MONTH_WEIGHT = [0.8, 0.9, 1.0, 0.8, 1.1, 1.2, 1.4, 1.7, 1.0, 1.1, 0.7, 0.5]
CORE_ARTISTS = 6
SEASONAL_ALBUMS = 30
ALBUM_SESSION = 0.4  # the share of sessions that play an album through

db = sqlite3.connect(ud_path)
db.execute("ATTACH DATABASE ? AS lib", (lib_path,))
rows = db.execute("""SELECT t.path, t.title,
  coalesce((SELECT name FROM lib.artists WHERE id = t.artist_id), t.artist), a.title, a.identity, t.duration_ms,
  t.genre, t.disc, t.number
  FROM lib.tracks t JOIN lib.albums a ON a.id = t.album_id
  WHERE t.is_book = 0 AND t.duration_ms > 30000""").fetchall()
if not rows:
    sys.exit("no music tracks in the library")
rng = random.Random(YEAR)

tracks = [dict(path=r[0], title=r[1], artist=r[2], album=r[3], ident=r[4], dur=r[5], genre=r[6] or "Other",
               disc=r[7], num=r[8]) for r in rows]
albums = defaultdict(list)
for t in tracks:
    albums[t["ident"]].append(t)
for a in albums.values():
    a.sort(key=lambda t: (t["disc"], t["num"], t["title"]))
    # One or two standouts per album: what a shuffle reaches for.
    for t in a:
        t["pop"] = 1.0
    for t in rng.sample(a, min(len(a), 1 + (len(a) > 6))):
        t["pop"] = 6.0
by_artist = defaultdict(list)
for t in tracks:
    by_artist[t["artist"]].append(t)
album_genre = {k: max(set(t["genre"] for t in a), key=[t["genre"] for t in a].count) for k, a in albums.items()}

# Core artists: a few with enough songs to be someone's favourites.
deep = [a for a, ts in by_artist.items() if len(ts) >= 8]
core = rng.sample(deep, min(CORE_ARTISTS, len(deep)))
core_w = {a: 1.0 / (i + 1) ** 0.6 for i, a in enumerate(core)}

# Seasonal albums, spread over the genres (each genre's chance flattened by a square root) and over the year.
by_genre = defaultdict(list)
for k in albums:
    if len(albums[k]) >= 4:
        by_genre[album_genre[k]].append(k)
genres = list(by_genre)
gw = [math.sqrt(len(by_genre[g])) for g in genres]
seasonal = []
while len(seasonal) < SEASONAL_ALBUMS and any(by_genre.values()):
    g = rng.choices(genres, gw)[0]
    if by_genre[g]:
        k = by_genre[g].pop(rng.randrange(len(by_genre[g])))
        seasonal.append(k)
start = datetime.date(YEAR, 1, 1)
ndays = (datetime.date(YEAR + 1, 1, 1) - start).days
season = []  # (album, peak day, width in days, strength)
for i, k in enumerate(seasonal):
    peak = (i + rng.random()) * ndays / len(seasonal)
    season.append((k, peak, rng.uniform(10, 40), rng.uniform(0.6, 1.6)))


def favour(day):
    """Each track's weight for a shuffle on this day of the year."""
    w = {}
    for a, aw in core_w.items():
        for t in by_artist[a]:
            w[t["path"]] = w.get(t["path"], 0) + 1.2 * aw * t["pop"]
    for k, peak, width, s in season:
        f = s * math.exp(-0.5 * ((day - peak) / width) ** 2)
        if f < 0.02:
            continue
        for t in albums[k]:
            w[t["path"]] = w.get(t["path"], 0) + 4.0 * f * t["pop"]
    return w


def album_now(day):
    """An album to play through on this day: one in season, a core artist's, or now and then any."""
    cands, ws = [], []
    for k, peak, width, s in season:
        f = s * math.exp(-0.5 * ((day - peak) / width) ** 2)
        if f > 0.05:
            cands.append(k)
            ws.append(3.0 * f)
    for a, aw in core_w.items():
        for k in {t["ident"] for t in by_artist[a]}:
            cands.append(k)
            ws.append(0.4 * aw)
    if rng.random() < 0.15 or not cands:
        return rng.choice(list(albums))
    return rng.choices(cands, ws)[0]


track_of = {t["path"]: t for t in tracks}
run = (datetime.date(YEAR, 6, 2), datetime.date(YEAR, 7, 5))
days = [start + datetime.timedelta(d) for d in range(ndays)]
active = [d for d in days if run[0] <= d <= run[1] or (rng.random() < 0.62 and not (run[0] - d).days == 1
                                                         and not (d - run[1]).days == 1)]
day_w = [MONTH_WEIGHT[d.month - 1] for d in active]
per_day = N / sum(day_w)

if reseed:
    db.execute("DELETE FROM play_log WHERE day LIKE ?", (f"{YEAR}-%",))
    db.execute("DELETE FROM listening WHERE day LIKE ?", (f"{YEAR}-%",))

listened, made = {}, 0
for d, dw in zip(active, day_w):
    yday = (d - start).days
    want = max(1, round(rng.gauss(per_day * dw, per_day * dw * 0.35)))
    w = favour(yday)
    paths, weights = list(w), list(w.values())
    hours = sorted(rng.sample([8, 12, 17, 19, 21], k=rng.choice([1, 2, 2, 3, 3, 4])))
    left, plays = want, []
    for i, h in enumerate(hours):
        n = left if i == len(hours) - 1 else max(1, left // (len(hours) - i) + rng.randint(-2, 2))
        left -= n
        at = datetime.datetime(d.year, d.month, d.day, h, rng.randint(0, 59), rng.randint(0, 59))
        if rng.random() < ALBUM_SESSION:
            a = albums[album_now(yday)]
            k = rng.randrange(len(a)) if rng.random() < 0.4 else 0
            seq = [a[(k + j) % len(a)] for j in range(n)]
        else:
            seq = [track_of[p] for p in rng.choices(paths, weights, k=n)] if paths else rng.sample(tracks, n)
            if rng.random() < 0.2:  # a discovery or two
                seq[rng.randrange(n)] = rng.choice(tracks)
        for t in seq:
            if at.date() != d:
                break
            plays.append((at, t))
            at += datetime.timedelta(milliseconds=t["dur"] + rng.randint(500, 4000))
    for at, t in plays:
        day = at.date().isoformat()
        db.execute("INSERT INTO play_log(at, day, path, title, artist, album, album_identity, duration_ms)"
                   " VALUES(?,?,?,?,?,?,?,?)", (int(time.mktime(at.timetuple())), day, t["path"], t["title"],
                                                t["artist"], t["album"], t["ident"], t["dur"]))
        listened[day] = listened.get(day, 0) + t["dur"]
        made += 1
for day, ms in listened.items():
    db.execute("INSERT INTO listening(day, kind, ms) VALUES(?, 0, ?)"
               " ON CONFLICT(day, kind) DO UPDATE SET ms = ms + excluded.ms", (day, ms))
for table in ("recap_summary", "recap_covers"):  # stored page summaries; recap_covers is new (made at open when missing)
    if db.execute("SELECT 1 FROM sqlite_schema WHERE name = ?", (table,)).fetchone():
        db.execute(f"DELETE FROM {table}")
db.commit()
q = lambda sql: db.execute(sql, (f"{YEAR}%",)).fetchone()[0]
print(f"seeded {made} plays on {len(listened)} days of {YEAR} from {len(tracks)} tracks; artists",
      q("SELECT count(DISTINCT artist) FROM play_log WHERE day LIKE ?"), "albums",
      q("SELECT count(DISTINCT album_identity) FROM play_log WHERE day LIKE ?"), "genres in season",
      len({album_genre[k] for k in seasonal}))
