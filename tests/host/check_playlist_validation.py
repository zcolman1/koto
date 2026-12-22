#!/usr/bin/env python3
"""Playlist interactions while the card is slow, and removing the last Favourite with a cover."""
from pathlib import Path
import re
import shutil
import sqlite3
import tempfile

from check_long_playlist import HEART, Rig, dumps, songs


def slow_card(rig):
    # Enough missing entries to be sure some are still on screen at the press. Two copies of the same
    # song around the selected one make both the order and the start position observable.
    file = rig.lib / "Playlists/Long.m3u8"
    original = "".join(f"../absent/{i}.flac\n" for i in range(96)) + "../m/00000.flac\n../m/00001.flac\n../m/00000.flac\n"
    file.write_text(original)
    rig.env["R1_PLAYLIST_STAT_MS"] = "5"
    page = ["go playlists", "wait 400", "tapon Long", "wait 100"]
    out = rig.run(*page, "finger 175 455", "wait 100", "dump", "depth", "wait 850", "dump", "depth",
                  "finger up", "wait 2500", "dump", "depth")
    first, held, last = dumps(out)
    # A 60 ms opening budget can start at most 12 five-ms stats, even though the batch is 32.
    checked = int(re.search(r"playlist: Long: .*?, (\d+) looked up", out)[1])
    assert checked <= 12, checked

    def missing(d):
        return [t for _, t in d if t.endswith(".flac")]

    assert missing(first) and missing(held) == missing(first), (first, held)
    assert "Remove from playlist" not in out and file.read_text() == original, last
    assert songs(last) == [0, 1, 0], last
    print("ok: slow card yields within the first batch, holding a missing row never targets its neighbour")

    out = rig.run(*page, "tap 175 455", "wait 2500", "dump", "depth")
    assert "play: " not in out and songs(dumps(out)[0]) == [0, 1, 0], out[-1500:]
    print("ok: tapping a missing row does not play another track")

    out = rig.run(*page, "tap 448 85", "wait 260", "tapon Add to queue", "queue", "depth", "wait 2500", "queue")
    assert re.findall(r"^queue: n=(\d+)", out, re.M) == ["0", "3"], out[-1500:]
    print("ok: Add to queue waits for validation without blocking")

    for tap, at in (("Play", 0), ("Song 00001", 1), ("Edit", None)):
        # Reveal separately so the time spent walking the scroller does not consume the simulated tap.
        out = rig.run(*page, f"reveal {tap}", "wait 60", f"tapon {tap}", "wait 80", "dump", "depth",
                      "wait 2500", "dump", "depth", "queue")
        before, after = dumps(out)
        assert "Edit" in [t for _, t in before] and "play: " not in out.split("depth:")[0], before
        assert songs(after) == [0, 1, 0], after
        if at is None:
            assert "Done" in [t for _, t in after], after
        else:
            assert f"play: 3 files from {at}\n" in out, out[-1500:]
            assert [int(x) for x in re.findall(r"^queued: \d+ .*m/(\d+)\.flac$", out, re.M)] == [0, 1, 0]
        print(f"ok: {tap} returns to the event loop and uses the validated list")

    out = rig.run(*page, "tapon Play", "go library", "wait 2500", "dump")
    assert "play: " not in out, out[-1500:]
    print("ok: leaving the page cancels deferred playback")

    # The last two rows stay visible while checks remove the ones above. Hold the second copy of song 0.
    out = rig.run(*page, "reveal Song 00001", "wait 120", "finger 175 650", "wait 850", "finger up",
                  "wait 2500", "dump", "depth", "tapon Remove from playlist", "wait 300")
    sheet = [t for _, t in dumps(out)[0]]
    assert sheet[-5:] == ["Play next", "Add to queue", "Add to playlist…", "Remove from Favourites", "Remove from playlist"], sheet
    assert not {"Go to artist", "Go to album", "Cancel"}.intersection(sheet), sheet
    assert rig.entries() == [0, 1], out[-1500:]
    assert file.read_text().count("absent/") == 96
    del rig.env["R1_PLAYLIST_STAT_MS"]
    print("ok: removing the selected duplicate after compaction preserves the other copy and missing entries")


def last_favourite(rig):
    with sqlite3.connect(rig.db) as db:
        db.execute("UPDATE albums SET cover_state=1, cover_src='0123456789abcdef'")
    with sqlite3.connect(rig.db.parent / "user.db") as db:
        db.execute("DELETE FROM favourites WHERE path != 'm/00000.flac'")
    # The old header passed uninitialised stack bytes to LVGL. Memcheck catches this even if they look empty.
    runner = ["valgrind", "--quiet", "--error-exitcode=77", "--leak-check=no"] if shutil.which("valgrind") else []
    # Use explicit press/release events. Memcheck can spend a whole 80 ms simulated tap drawing a frame.
    with (rig.base / "state/settings.ini").open("a") as settings:
        settings.write("\nnav.page_slide=0\n")
    out = rig.run("go library", "wait 900", "finger 372 155", "wait 200", "finger up", "wait 700",
                  "finger 220 289", "wait 200", "finger up", "wait 900", "dump", "depth",
                  "finger 160 526", "wait 950", "finger up", "wait 700", "dump", "depth",
                  "finger 239 691", "wait 200", "finger up", "wait 800", "dump", "depth", runner=runner)
    page, sheet, empty = dumps(out)
    assert songs(page) == [0] and "Remove from Favourites" in [t for _, t in sheet], (page, sheet)
    labels = [t for _, t in empty]
    assert "Long-press a track to add it here" in labels and not {"Play", "Shuffle"} & set(labels), labels
    print("ok: last favourite with a cover removed", "(Memcheck)" if runner else "(UI only)")
    out = rig.run("go library", "wait 400", HEART, "wait 400", "dump")
    assert "Favourite tracks" in out and "library: count:" not in out, out[-1500:]
    print("ok: no database error logged for empty Favourites")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="r1checkpl-") as tmp:
        slow_card(Rig(Path(tmp)))
    with tempfile.TemporaryDirectory(prefix="r1lastfav-") as tmp:
        last_favourite(Rig(Path(tmp)))
