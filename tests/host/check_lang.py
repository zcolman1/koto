#!/usr/bin/env python3
"""Host UI check: the pseudo tour. Runs koto (SDL dummy video) under the pseudo test language (ui.lang=pseudo), visits
each page, dumps its labels and reports English still on screen: a *leftover* is a word of 3+ ASCII letters outside the
«...» spans that is neither library data nor a brand name. A *cut* is a label with « and no » after it (a translation
the label's buffer cut short; reported, never failing).

  python3 tests/host/check_lang.py [--report] [page...]

Pages: home, every name in ui_go's table (src/ui/ui.c), np (after playing a fixture track), cpanel, lock and
sheet-settings (Settings > Appearance's sheet). No pages: all. Per page it prints
  <page>: <n> labels, <k> leftovers, <c> cut
and then each leftover's label. Exit 1 if any page has a leftover (or a case fails), unless --report.

Also the case data_untouched: an album titled "Settings" (made on a card copy of its own, by retagging a fixture track)
shows exactly "Settings" on its page under pseudo: library data never goes through tr().

Run from the repo root after `make host fixtures`. Needs ffmpeg (the data_untouched case) and sqlite3 (the allowlist).
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parents[2]
BIN = REPO / "build/host/koto"
FIXTURES = REPO / "build/fixtures/lib"

BRANDS = ("Wi-Fi Wi Fi Bluetooth Last.fm Spotify TIDAL LocalSend USB DAC EQ koto R1 ADB AAC LDAC SBC aptX FLAC MP3 ALAC "
          "DSD Opus Ogg WAV kHz dB GB MB KB bit UTC").split()
EXTRA_PAGES = ["np", "cpanel", "lock", "sheet-settings"]
PSEUDO_MAP = dict(zip("aeioucnysz" "gl" "rtdk", "áéíóúçñýšž" "ğľ" "řţďķ"))
PSEUDO_MAP.update({k.upper(): v.upper() for k, v in PSEUDO_MAP.items()})
LEFT = "«"
RIGHT = "»"
TAP = ["key power down", "wait 100", "key power up", "wait 400"]  # the power key's tap locks the screen


def pseudo(text):
    """What tr() returns for text under ui.lang=pseudo: src/core/lang.c's pseudo_walk and padding."""
    out, letters, i = [], 0, 0
    while i < len(text):
        c = text[i]
        if c == "%":  # a printf conversion: copied
            m = re.match(r"%%|%[-+ #'$.*0-9hlLqjzt]*[A-Za-z]?", text[i:])
            out.append(m.group(0))
            i += len(m.group(0))
            continue
        if c == "{" and "}" in text[i:]:  # {name}: copied
            j = text.index("}", i) + 1
            out.append(text[i:j])
            i = j
            continue
        if c.isascii() and c.isalpha():
            letters += 1
        out.append(PSEUDO_MAP.get(c, c))
        i += 1
    if not letters:
        return text
    return f"{LEFT}{''.join(out)} {'~' * ((letters * 35 + 99) // 100)}{RIGHT}"


def words(text):
    return [w.lower() for w in re.findall(r"[A-Za-z]+", text) if len(w) >= 3]


def run(command, env, timeout=300):
    result = subprocess.run(command, env=env, text=True, capture_output=True, timeout=timeout)
    return result.returncode, result.stdout + result.stderr


class Rig:
    def __init__(self, base):
        self.base = Path(base)
        self.card = self.base / "lib"
        shutil.copytree(FIXTURES, self.card)
        self.db = self.base / "db/library.db"
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("R1_")}
        self.env.update(SDL_VIDEODRIVER="dummy", R1_PCM="null", R1_KEYS="/nonexistent", R1_NO_REEXEC="1")
        self.scan(self.card, self.db)

    def scan(self, card, db):
        code, out = run([str(BIN), "--scan"], dict(self.env, R1_LIBRARY_ROOT=str(card), R1_LIBRARY_DB=str(db)))
        assert code == 0, f"scan failed\n{out}"

    def play(self, script, card=None, db=None, lang="pseudo"):
        """One koto run on a state directory of its own (settings.ini: setup.done=1, ui.lang); its output."""
        d = Path(tempfile.mkdtemp(prefix="run-", dir=self.base))  # the runs are side by side
        (d / "settings.ini").write_text("setup.done=1\n" + (f"ui.lang={lang}\n" if lang else ""))
        (d / "verify.txt").write_text("\n".join(["wait 300", "await scanned 30000", *script, "quit"]) + "\n")
        shutil.copy(db or self.db, d / "library.db")
        env = dict(self.env, R1_STATE_DIR=str(d), R1_VERIFY=str(d / "verify.txt"), R1_LIBRARY_DB=str(d / "library.db"),
                   R1_LIBRARY_ROOT=str(card or self.card))
        out = run([str(BIN)], env)[1]
        assert "await: timed out" not in out, f"a wait was never met\n{out}"
        return out


def ui_go_pages():
    src = (REPO / "src/ui/ui.c").read_text()
    body = src[src.index("bool ui_go("):]
    body = body[:body.index("\n}\n")]
    return ["home", *re.findall(r'\{"([a-z-]+)", SCR_', body)]


def data_strings(card, db, files):
    """The exact strings of library data: the database's titles, artists, albums, album artists, genres, series,
    playlists; with files, the card's file names (with and without extension) and folder names. Subtracted from each
    label before it is checked, so a UI word that is also a data word elsewhere is still a leftover."""
    found = set()
    con = sqlite3.connect(f"file:{db}?mode=ro", uri=True)
    for sql in ("select title, artist, album, album_artist, genre, series from tracks",
                "select title, artist from albums", "select name from artists", "select name from genres",
                "select name from playlists"):
        for row in con.execute(sql):
            found.update(str(c) for c in row if c)
    # The Playlists page shows each playlist's folder: its parent folder names (and the folder path) are data.
    for (path,) in con.execute("select path from playlists"):
        parent = Path(path).parent
        found.update(part for part in parent.parts if part not in ("/", "."))
        if str(parent) not in (".", "/"):
            found.add(str(parent))
    con.close()
    if files:
        for p in Path(card).rglob("*"):
            found.update((p.name, p.stem))
    return sorted((s for s in found if len(s) >= 3), key=len, reverse=True)


def dump_labels(out):
    return [m.group(1) for m in re.finditer(r"^dump: -?\d+ (.*)$", out, re.M)]


def unique(labels):
    return list(dict.fromkeys(labels))


def leftovers_of(label, data):
    text = label
    for d in data:
        text = re.sub(r"(?<![A-Za-z])" + re.escape(d) + r"(?![A-Za-z])", " ", text, flags=re.I)
    text = re.sub(f"{LEFT}[^{RIGHT}]*({RIGHT}|$)", " ", text)
    for brand in sorted(BRANDS, key=len, reverse=True):
        text = re.sub(re.escape(brand), " ", text, flags=re.I)
    return words(text)


def page_script(page, rig):
    english = "ReplayGain"
    if page == "home":
        return ["go home", "wait 500", "dumpall"]
    if page == "np":
        return ["go tracks", "wait 400", "tapon Come Together", "wait 1000", "np", "wait 800", "dumpall"]
    if page == "cpanel":
        return ["panel open", "wait 800", "dumpall"]
    if page == "lock":
        return [*TAP, "lock", "dumpall"]
    if page == "sheet-settings":
        # The row's text is its English or its pseudo form (once wrapped): tap whichever is found.
        return ["go sound", "wait 500", f"tapon {english}", "wait 300", f"tapon {pseudo(english)}", "wait 600", "dumpall"]
    if page == "settings-search":  # "p", "o", "e" (none of them in "Last.fm", which a mark would split)
        return ["go settings-search", "wait 600", "tap 456 513", "wait 200", "dumpall", "tap 444 670", "wait 200", "tap 408 513",
                "wait 200", "dumpall", "tap 444 670", "wait 200", "tap 120 513", "wait 200", "dumpall"]
    return [f"go {page}", "wait 600", "dumpall"]


FILE_PAGES = ("folders", "files", "filepick", "library-settings")  # the pages that list the card's file and folder names


def tour(page, rig, data, with_files):
    try:
        out = rig.play(page_script(page, rig))
    except subprocess.TimeoutExpired as e:
        return page, 0, [], [], [f"ERROR timed out after {e.timeout} s"]
    labels = unique(dump_labels(out))
    problems = []
    if not labels:
        problems.append(f"no labels\n{out[-600:]}")
    if page == "sheet-settings":
        # The row's text is its English or its pseudo form (once wrapped); By track is on screen only
        # when the sheet is open (the page's own value row says Off).
        if not {"By track", pseudo("By track")} & set(labels):
            problems.append("ERROR the ReplayGain sheet did not open: no By track option")
    if page == "settings":
        # Proof that dumpall scrolls: rows far down the page, read under English.
        english = set(unique(dump_labels(rig.play(page_script(page, rig), lang=None))))
        for want in ("Wi-Fi", "System"):
            if want not in english:
                problems.append(f"ERROR dumpall did not reach {want!r} under English")
    check = data[True] if page in FILE_PAGES else data[False]
    left = [l for l in labels if leftovers_of(l, check)]
    cut = [l for l in labels if LEFT in l and RIGHT not in l[l.rindex(LEFT):]]
    return page, len(labels), left, cut, problems


def data_untouched(rig):
    """An album titled with a UI word, on a card copy of its own: its page shows the title as it is."""
    card = rig.base / "card_settings"
    shutil.copytree(FIXTURES, card)
    album = card / "Setting Artist/Settings"
    album.mkdir(parents=True)
    subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-y", "-i", str(card / "The Beatles/Abbey Road/01.flac"),
                    "-map", "0:a", "-c", "copy", "-metadata", "album=Settings", "-metadata", "title=Plain Song",
                    "-metadata", "artist=Setting Artist", "-metadata", "album_artist=Setting Artist",
                    str(album / "01.flac")], check=True, capture_output=True)
    db = rig.base / "db_settings/library.db"
    rig.scan(card, db)
    out = rig.play(["go albums", "wait 500", "tapon Settings", "wait 800", "dumpall"], card=card, db=db)
    shown = dump_labels(out)
    problems = []
    if "tapon: none" in out:
        problems.append("no Settings album on Albums")
    if "Settings" not in shown:
        problems.append(f"the album page does not show exactly Settings: {shown}")
    if any(l.startswith(LEFT + pseudo("Settings")[1:4]) for l in shown):
        problems.append(f"the album's title went through tr(): {shown}")
    return problems


def main():
    args = sys.argv[1:]
    report = "--report" in args
    pages = [a for a in args if not a.startswith("--")]
    known = ui_go_pages() + EXTRA_PAGES + ["data_untouched"]
    for p in pages:
        if p not in known:
            sys.exit(f"unknown page {p}; pages: {' '.join(known)}")
    cases = not pages or "data_untouched" in pages
    pages = [p for p in pages if p != "data_untouched"] if pages else known[:-1]
    if not pages and not cases:
        sys.exit("nothing to do")
    failed = False
    with tempfile.TemporaryDirectory(prefix="r1lang-") as tmp:
        rig = Rig(tmp)
        data = {f: data_strings(rig.card, rig.db, f) for f in (False, True)}
        with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 4)) as pool:
            results = list(pool.map(lambda p: tour(p, rig, data, None), pages))
            untouched = pool.submit(data_untouched, rig) if cases else None
        for page, n, left, cut, problems in results:
            print(f"{page}: {n} labels, {len(left)} leftovers, {len(cut)} cut")
            for l in left:
                print(f"  leftover: {l}")
            for l in cut:
                print(f"  cut: {l}")
            for p in problems:
                print(f"{page}: {p}" if p.startswith("ERROR") else f"  problem: {p}")
            failed |= bool(left or problems)
        if untouched:
            problems = untouched.result()
            if problems:
                failed = True
                print("data_untouched: FAIL")
                for p in problems:
                    print(f"  {p}")
            else:
                print("data_untouched: ok")
    sys.exit(1 if failed and not report else 0)


if __name__ == "__main__":
    main()
