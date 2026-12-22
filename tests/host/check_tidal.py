#!/usr/bin/env python3
"""Host check: the TIDAL page and its helper (r1tidal) against a TIDAL of this file's own.

Run from the repo root after `make host fixtures`. As check_spotify.py (whose rig it runs in), but the helper is the
real one: the R1TIDAL_* variables point it at a local server, which has the device sign-in, the account's lists, the
playback answers and the files.
"""
import base64
import copy
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
import sys
import tempfile
import threading
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_spotify import artist_links, check_home_refresh, check_np_album, FIX, REPO, WIFI, Rig, dumps, held, kbd_tap, where, HEART, listed, setting, splists, spstates, tracks  # noqa: E402

UUID = "0123abcd-0000-4000-8000-00000000000%d"
CREDS = {"refresh_token": "r1", "user_id": 7, "country": "AU", "name": "Ada"}
# id: the file and its type, or the answer that refuses it
SONGS = {101: ("album_1.flac", "audio/flac"), 102: ("album_2.flac", "audio/flac"), 103: ("album_3.flac", "audio/flac"),
         104: ("aac_44k.m4a", "audio/mp4"), 105: "encrypted", 106: ("book_1.flac", "audio/flac")}


def song(i):
    return {"type": "track", "item": {"id": i, "title": f"Song {i}", "duration": 2, "artist": {"id": 8, "name": "Ann"},
                                      "album": {"id": 9, "title": "Al", "cover": UUID % 1}, "streamReady": True}}


def mix(i, name, kind="DAILY_MIX"):
    return {"id": f"00{i}a", "title": name, "subTitle": "Ann and more", "mixType": kind,
            "images": {"SMALL": {"url": f"{{base}}/images/mix/{i}?token=secret"}}}


def listing(items):
    return {"totalNumberOfItems": len(items), "items": items}


ARTISTS = {8: {"id": 8, "name": "Ann", "picture": UUID % 1}, 10: {"id": 10, "name": "Bea", "picture": UUID % 2}}
LISTS = {
    "/v1/users/7/favorites/artists": [{"item": ARTISTS[10]}],
    "/v1/users/7/favorites/tracks": [song(106), song(105), song(104)],
    "/v1/users/7/favorites/albums": [{"item": {"id": 9, "title": "Al", "artist": {"name": "Ann"}, "cover": UUID % 1}}],
    "/v1/users/7/playlistsAndFavoritePlaylists": [
        {"playlist": {"uuid": UUID % 2, "title": "Road", "numberOfTracks": 2, "creator": {"id": 7}}}],
    f"/v1/playlists/{UUID % 2}/items": [song(101), song(104)],
    "/v1/albums/9/items": [song(101), song(102), song(103)],
    "/v1/mixes/002a/items": [song(103), song(101)],
}
MADE = [mix(1, "My Mix 1"), mix(2, "My Mix 2"), mix(3, "My Video Mix 1", "VIDEO_DAILY_MIX")]


class Tidal:
    """The server. polls_before: the sign-in's polls answered "pending" before it is confirmed (None: never)."""

    def __init__(self, polls_before=1):
        self.polls_before, self.polls, self.codes, self.qualities, self.images, self.bad = polls_before, 0, 0, [], [], []
        self.lists = copy.deepcopy(LISTS)
        self.revision = 1
        self.read_only = False
        self.reject_edit = False
        self.made = 0
        outer = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *_):
                pass

            def answer(self, status, body, kind="application/json", headers=()):
                body = body if isinstance(body, bytes) else json.dumps(body).encode()
                self.send_response(status)
                self.send_header("Content-Type", kind)
                self.send_header("Content-Length", str(len(body)))
                for h in headers:
                    self.send_header(*h)
                self.end_headers()
                try:
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass  # a response the helper left for another place in the file

            def do_POST(self):
                form = {k: v[0] for k, v in parse_qs(self.rfile.read(int(self.headers["Content-Length"])).decode()).items()}
                if self.path.startswith("/v1/"):
                    self.answer(*outer.write(self, form))
                else:
                    self.answer(*outer.post(self.path, form))

            def do_DELETE(self):
                self.answer(*outer.write(self, {}))

            def do_GET(self):
                self.answer(*outer.get(self))

        self.http = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.http.daemon_threads = True
        self.base = f"http://127.0.0.1:{self.http.server_port}"
        threading.Thread(target=self.http.serve_forever, daemon=True).start()

    def env(self):
        return {"R1_TIDAL_BIN": str(REPO / "build/host/r1tidal"), "R1TIDAL_ID": "id", "R1TIDAL_SECRET": "secret",
                "R1TIDAL_API": f"{self.base}/v1", "R1TIDAL_AUTH": f"{self.base}/auth", "R1TIDAL_IMAGES": f"{self.base}/images"}

    def post(self, path, form):
        if form.get("client_id") != "id":
            self.bad.append(f"{path}: client {form.get('client_id')}")
        if path == "/auth/device_authorization":
            self.codes += 1
            if form["scope"] != "r_usr w_usr":
                self.bad.append(f"scope {form['scope']}")
            return 200, {"deviceCode": "dev", "userCode": "ABCDE", "verificationUri": "link.tidal.com", "expiresIn": 300, "interval": 1}
        if form["grant_type"] == "refresh_token":
            return 200, {"access_token": "a1", "expires_in": 3600, "scope": "r_usr" if self.read_only else "r_usr w_usr"}
        self.polls += 1
        if self.polls_before is None or self.polls <= self.polls_before:
            return 400, {"error": "authorization_pending"}
        return 200, {"access_token": "a1", "refresh_token": "r1", "expires_in": 3600, "scope": "r_usr w_usr",
                     "user": {"userId": 7, "countryCode": "AU", "firstName": "Ada"}}

    def write(self, r, form):
        url = urlsplit(r.path)
        if r.headers.get("Authorization") != "Bearer a1" or parse_qs(url.query).get("countryCode") != ["AU"]:
            self.bad.append("write without authorization or country")
        if self.read_only:
            return 403, {"subStatus": 11004}
        artists = "/v1/users/7/favorites/artists"
        if url.path == artists and r.command == "POST":
            self.lists[artists].insert(0, {"item": ARTISTS[int(form["artistId"])]})
            return 204, b""
        if url.path.startswith(artists + "/") and r.command == "DELETE":
            self.lists[artists].remove({"item": ARTISTS[int(url.path.split("/")[-1])]})
            return 204, b""
        fav = "/v1/users/7/favorites/tracks"
        road = f"/v1/playlists/{UUID % 2}/items"
        made = "/v1/users/7/playlists"
        if url.path == made and r.command == "POST":
            # A new playlist: first in the account's list, empty, its items at revision 1 like any other.
            uuid = UUID % (4 + self.made)
            self.made += 1
            self.lists["/v1/users/7/playlistsAndFavoritePlaylists"].insert(
                0, {"playlist": {"uuid": uuid, "title": form["title"], "numberOfTracks": 0, "creator": {"id": 7}}})
            self.lists[f"/v1/playlists/{uuid}/items"] = []
            return 201, {"uuid": uuid, "title": form["title"], "creator": {"id": 7}}
        if url.path.startswith("/v1/playlists/") and url.path.endswith("/items") and url.path != road:
            if r.headers.get("If-None-Match") != f'"{self.revision}"' or r.command != "POST":
                return 412, {}
            self.lists[url.path].append(song(int(form["trackIds"])))
            self.revision += 1
            return 204, b""
        if url.path == fav and r.command == "POST":
            self.lists[fav].insert(0, song(int(form["trackId"])))
        elif url.path.startswith(fav + "/") and r.command == "DELETE":
            self.lists[fav].remove(song(int(url.path.split("/")[-1])))
        elif url.path.startswith(road):
            if self.reject_edit:
                return 412, {}
            if r.headers.get("If-None-Match") != f'"{self.revision}"':
                return 412, {}
            items = self.lists[road]
            if r.command == "POST" and int(form["toIndex"]) == len(items) and form["onDupes"] == "ADD":
                items.append(song(int(form["trackIds"])))
            elif r.command == "DELETE":
                for i in sorted(map(int, url.path.split("/")[-1].split(",")), reverse=True):
                    items.pop(i)
            else:
                return 400, {}
            self.revision += 1
            self.lists["/v1/users/7/playlistsAndFavoritePlaylists"][0]["playlist"]["numberOfTracks"] = len(items)
        else:
            return 404, {}
        return 204, b""

    def mixes(self, answer):
        return json.loads(json.dumps(answer).replace("{base}", self.base))

    def get(self, r):
        url = urlsplit(r.path)
        if url.path.startswith("/images/"):
            self.images.append(url.path)
            return 200, (FIX / "covers/c600.jpg").read_bytes(), "image/jpeg"
        if url.path.startswith("/file/"):
            data = (FIX / url.path.removeprefix("/file/")).read_bytes()
            start = int(re.match(r"bytes=(\d+)-", r.headers.get("Range") or "bytes=0-")[1])
            return 206, data[start:], "audio/flac", [("Content-Range", f"bytes {start}-{len(data) - 1}/{len(data)}")]
        query = parse_qs(url.query)
        if r.headers.get("Authorization") != "Bearer a1" or query.get("countryCode") != ["AU"]:
            self.bad.append(f"{url.path}: no token or country")
        m = re.fullmatch(r"/v1/tracks/(\d+)/playbackinfopostpaywall", url.path)
        if m:
            self.qualities.append(query["audioquality"][0])
            s = SONGS[int(m[1])]
            enc, name, mime = ("OLD_AES", "album_1.flac", "audio/flac") if s == "encrypted" else ("NONE", *s)
            manifest = {"mimeType": mime, "encryptionType": enc, "urls": [f"{self.base}/file/{name}"]}
            return 200, {"assetPresentation": "FULL", "audioQuality": "LOSSLESS" if "flac" in mime else "HIGH",
                         "manifestMimeType": "application/vnd.tidal.bts",
                         "manifest": base64.b64encode(json.dumps(manifest).encode()).decode()}
        if url.path == "/v1/pages/my_collection_my_mixes":
            return 200, self.mixes({"rows": [{"modules": [{"pagedList": {"items": MADE}}]}]})
        if url.path == "/v2/favorites/mixes":
            return 200, self.mixes({"cursor": None, "items": MADE[1:2]})
        if url.path.startswith("/v1/artists/"):
            _, _, _, artist, *part = url.path.split("/")
            if not part:
                return 200, ARTISTS[int(artist)]
            if part == ["toptracks"]:
                return 200, listing([song(i)["item"] for i in (101, 102, 103)])
            if part == ["similar"]:
                # As TIDAL: an artist without similar artists is a 404, not an empty page.
                return (200, listing([ARTISTS[10]])) if artist == "8" else (404, {"status": 404, "subStatus": 2001})
            if part == ["albums"]:
                album = dict(self.lists["/v1/users/7/favorites/albums"][0]["item"])
                album["title"] = {"EPSANDSINGLES": "Single", "COMPILATIONS": "Guests"}.get(query.get("filter", [""])[0], "Al")
                return 200, listing([album])
        if int(query["limit"][0]) > 50:
            return 400, {"subStatus": 1001, "userMessage": "Too big page, max page size is [50]"}
        items = self.lists.get(url.path)
        if items is not None and url.path.startswith("/v1/playlists/"):
            return 200, listing(items), "application/json", [("ETag", f'"{self.revision}"')]
        return (200, listing(items)) if items is not None else (404, {})


def save_account(d):
    (d / "tidal").mkdir()
    (d / "tidal/credentials.json").write_text(json.dumps(CREDS))


PAGE_LISTS = {"Mixes & Radio", "Playlists", "Albums", "Artists", "Tracks", "Liked Songs"}
TIDAL_PAGE = [*WIFI, "spservice tidal", "go tidal"]


def check_signin(rig):
    """The card's code, the confirmed account's rows, the Online page's line, signing out."""
    server = Tidal()
    out, d = rig.play("signin", ["pageslide 1", *WIFI, "spservice tidal", "go streaming", "wait 900", "tapon TIDAL", "wait 900", "dump", "wait 2500", "spstate", "dump", "drag 230 610 230 235 450", "wait 800", "dump", "go streaming", "wait 600",
                                 "dump", "spservice spotify", "spstate", "spservice tidal", "spsignout", "wait 500", "spstate"], env=server.env())
    card, rows, account, online = dumps(out)
    assert "ABCDE" in card and any("link.tidal.com" in t for t in card), f"sign-in: the card {card}\n{out}"
    assert server.codes == 1, f"sign-in: {server.codes} codes asked for one visit\n{out}"
    s = spstates(out)
    assert s[0]["account"] == "signed_in" and s[0]["user"] == "Ada" and s[0]["quality"] == "1411", f"sign-in: {s}\n{out}"
    assert "ABCDE" not in rows and ["Mixes & Radio", "Playlists", "Albums", "Tracks", "Artists"] == [t for t in rows if t in PAGE_LISTS] and "Ada" in account, f"sign-in: the rows {rows}\n{out}"
    assert len(s) == 3 and s[1]["helper"] == "0", f"sign-in: Spotify started unexpectedly {s}\n{out}"
    assert "TIDAL" in online and "Ada" in online and "tester" not in online, f"sign-in: Online {online}\n{out}"
    assert s[-1]["account"] == "signed_out" and not (d / "tidal/credentials.json").exists(), f"sign-out: {s[-1]}\n{out}"
    assert setting(d, "tidal.display_name") == ""
    assert "ABCDE" not in re.sub(r"^(dump|spcode): .*$", "", out, flags=re.M), f"sign-in: the code was logged\n{out}"
    assert not server.bad, server.bad
    return "the code and its address show, the confirmed account's rows follow, Sign out forgets it"


def check_lists_and_play(rig):
    server = Tidal()
    out, _ = rig.play("play", [*TIDAL_PAGE, "wait 600", *listed("tidal:playlists"), "splist tidal:playlists",
                               *listed("tidal:albums"), "splist tidal:albums", *listed("tidal:album:9"),
                               "splist tidal:album:9", "spplay tidal:album:9 0", "await playing 1 5000", "np", "wait 400",
                               "dump", "await playing 0 30000", "queue"], settings="ui.np=blur\n", env=server.env(), setup=save_account)
    ls = splists(out)
    assert [t for _, t, _ in ls[1][2]] == ["Road"] and [t for _, t, _ in ls[3][2]] == ["Al"], f"lists: {ls}\n{out}"
    assert [i for i, _, _ in ls[5][2]] == ["101", "102", "103"], f"lists: the album {ls[5]}\n{out}"
    assert tracks(out) == [0, 1, 2], f"play: the tracks in order {tracks(out)}\n{out}"
    assert len(re.findall(r"^alsa: \S+ \d+ Hz", out, re.M)) == 1, f"play: not gapless\n{out}"
    assert {"Song 101", "Ann", "FLAC"} <= set(dumps(out)[0]), f"play: Now Playing {dumps(out)[0]}\n{out}"
    assert "nowplaying: blur background" in out, f"play: Now Playing has no background\n{out}"
    assert "queued: 0 tidal:track:101" in out, f"play: the queue\n{out}"
    assert set(server.qualities) == {"LOSSLESS"} and not server.bad, (server.qualities, server.bad)
    return "lists load; an album's FLAC files play in order on one output open"


def check_refresh(rig):
    server = Tidal()
    return check_home_refresh(rig, TIDAL_PAGE, "tidal", UUID % 2, env=server.env(), setup=save_account)


def check_artist_links(rig):
    server = Tidal()
    return artist_links(rig, TIDAL_PAGE, f"tidal:playlist:{UUID % 2}", "tidal:album:9 Al", "Song 101", "Ann",
                        env=server.env(), setup=save_account)


def check_artist(rig):
    """TIDAL favourite artists and the three release filters; an artist without similar artists (a 404) still opens."""
    server = Tidal()
    out, _ = rig.play("artist", [*TIDAL_PAGE, "wait 800", "tapon Artists", "wait 800", "tapon Bea", "wait 850",
                                 "dump", "tapon Following", "wait 750", "splist tidal:artists", "tapon Follow",
                                 "wait 750", "splist tidal:artists", "dumpall"], env=server.env(), setup=save_account)
    assert "Following" in dumps(out)[0] and [n for _, n, _ in splists(out)] == [0, 1] and not server.bad, out
    assert all(h in out for h in ("Popular", "Albums", "Singles & EPs", "Appears on", "Guests")), out
    assert "Compilations" not in out and "Fans also like" not in out, out
    return "TIDAL Artists, Follow and artists' releases"


def check_mixes(rig):
    """Mixes & Radio: the saved mixes, then TIDAL's own, each once and none of videos; one opens, plays and has its
    picture."""
    server = Tidal()
    out, _ = rig.play("mixes", [*TIDAL_PAGE, "wait 600", "tapon Mixes & Radio", "wait 1500", "dump", "tapon My Mix 2", "wait 1200",
                                "dump", "tapon Play", "await playing 1 5000", "queue"], env=server.env(), setup=save_account)
    page, one = dumps(out)[:2]
    assert [t for t in page if t.startswith("My ")] == ["My Mix 2", "My Mix 1"] and "Ann and more" in page, f"mixes: {page}\n{out}"
    assert "My Mix 2" in one and "2 songs" in one and "Song 103" in one, f"mixes: the opened one {one}\n{out}"
    assert "queued: 0 tidal:track:103" in out, f"mixes: the queue\n{out}"
    assert {"/images/mix/1", "/images/mix/2"} <= set(server.images) and "token=" not in out, f"mixes: {server.images}\n{out}"
    assert not server.bad, server.bad
    return "Mixes & Radio has the saved mixes and TIDAL's own, with pictures; one opens and plays"


def check_quality_and_encrypted(rig):
    """High asks for AAC, which plays; an encrypted file is never played, and is passed over."""
    server = Tidal()
    out, d = rig.play("quality", [*TIDAL_PAGE, "wait 600", "spquality 320", *listed("tidal:liked"), "spplay tidal:liked 1",
                                  "await playing 1 5000", "await playing 0 20000", "spstate"], env=server.env(), setup=save_account)
    assert setting(d, "tidal.quality") == "320" and setting(d, "spotify.quality") != "320", f"quality: the pref\n{out}"
    assert set(server.qualities) == {"HIGH"}, f"quality: asked for {server.qualities}\n{out}"
    assert 2 in tracks(out) and 1 not in tracks(out)[1:], f"quality: the AAC song after the encrypted one {tracks(out)}\n{out}"
    assert "encrypted" in out, f"quality: the encrypted file\n{out}"
    return "High plays AAC; an encrypted file is not played"


def check_queue(rig):
    """A TIDAL song's hold puts it after the song playing."""
    server = Tidal()
    kw = dict(paced=True, env=server.env(), setup=save_account)
    album = [*TIDAL_PAGE, "wait 800", "splistopen tidal:album:9 Al", "wait 800"]
    hold = held(where(rig, "queue", album, "Song 102", **kw), str(rig.base / "queue.png"))
    road = f"tidal:playlist:{UUID % 2}"
    out, _ = rig.play("queue", [*album, *listed(road), f"spplay {road} 0", "await playing 1 5000", "key play down", "key play up",
                                hold, "wait 400", "sheettap Play next", "wait 400", "queue"], **kw)
    assert re.findall(r"^queued: \d+ tidal:track:(\d+)", out, re.M) == ["101", "102", "104"], out
    return "a held TIDAL song goes next"


def check_now_playing_album(rig):
    server = Tidal()
    return check_np_album(rig, TIDAL_PAGE, f"tidal:playlist:{UUID % 2}", 0, "Song 101", "Al", "Song 103",
                          env=server.env(), setup=save_account)


def check_go_album(rig):
    """A TIDAL song in Tracks opens its album, whose menu queues all the songs."""
    server = Tidal()
    kw = dict(paced=True, env=server.env(), setup=save_account)
    tracks = [*TIDAL_PAGE, "wait 800", "splistopen tidal:liked Tracks", "wait 800"]
    hold = held(where(rig, "go_album", tracks, "Song 104", **kw), str(rig.base / "go_album.png"))
    out, _ = rig.play("go_album", [*tracks, hold, "wait 400", "sheettap Go to album", "wait 800", "dump",
                                   "tap 444 86", "wait 400", "sheettap Add to queue", "wait 500", "queue"], **kw)
    assert "Song 103" in dumps(out)[0], out
    assert re.findall(r"^queued: \d+ tidal:track:(\d+)", out, re.M) == ["101", "102", "103"], out
    return "Go to album and queue the whole TIDAL album"


def check_album_artists(rig):
    """An album's header names the artist of most of its songs, whoever has the first, and a row only someone else; a
    compilation's names no one, and each of its rows its own."""
    def by(i, artist, name):
        track = song(i)
        track["item"]["artist"] = {"id": artist, "name": name}
        return track

    def shown(name, tracks):
        server = Tidal()
        server.lists["/v1/albums/9/items"] = tracks
        out, _ = rig.play(name, [*TIDAL_PAGE, "wait 800", "splistopen tidal:album:9 Al", "wait 800", "dump"],
                          env=server.env(), setup=save_account)
        return [t for t in dumps(out)[0] if t in ("Ann", "Bea", "Cy") or t.startswith("Song ")]
    guest = shown("guest_first", [by(101, 10, "Bea"), by(102, 8, "Ann"), by(103, 8, "Ann")])
    assert guest == ["Ann", "Song 101", "Bea", "Song 102", "Song 103"], guest
    various = shown("various", [by(101, 10, "Bea"), by(102, 8, "Ann"), by(103, 12, "Cy")])
    assert various == ["Song 101", "Bea", "Song 102", "Ann", "Song 103", "Cy"], various
    return "an album's artist is most of its songs'; a compilation's rows each name their own"


def check_likes(rig):
    server = Tidal()
    kw = dict(paced=True, env=server.env(), setup=save_account)
    album = [*TIDAL_PAGE, "wait 800", "splistopen tidal:album:9 Al", "wait 800"]
    hold = held(where(rig, "likes", album, "Song 101", **kw), str(rig.base / "likes.png"))
    read = [*listed("tidal:liked"), "splist tidal:liked"]
    out, _ = rig.play("likes", [*album, hold, "wait 400", "dump", "sheettap Add to Tracks", "wait 600", *read,
                                hold, "wait 400", "sheettap Remove from Tracks", "wait 600", *read], **kw)
    assert "Go to song radio" not in dumps(out)[0], out
    added, removed = splists(out)[1::2]
    assert added[2][0][0] == "101" and removed[1] == 3 and not server.bad, out
    server.read_only = True
    out, _ = rig.play("scope", [*album, "tapon Play", "await playing 1 5000", "np", "wait 500",
                                HEART, "wait 350", "dump", HEART, "wait 350"], **kw)
    assert "Sign in to TIDAL again to make changes" in dumps(out)[0] and out.count("tidal: LIKE") == 2, out
    return "Tracks follows likes and unlikes, and an old sign-in rolls back the heart with a toast"


def check_playlist_edits(rig):
    server = Tidal()
    server.lists["/v1/users/7/playlistsAndFavoritePlaylists"].append(
        {"playlist": {"uuid": UUID % 3, "title": "Shared", "creator": {"id": 8}}})
    kw = dict(paced=True, env=server.env(), setup=save_account)
    key = f"tidal:playlist:{UUID % 2}"
    album = [*TIDAL_PAGE, "wait 800", "splistopen tidal:album:9 Al", "wait 800"]
    hold = held(where(rig, "add", album, "Song 102", **kw), str(rig.base / "add.png"))
    add = ["wait 400", "sheettap Add to playlist", "wait 800", "dump", "tapon Road", "wait 600", "dump"]
    out, _ = rig.play("add", [*album, hold, *add, hold, *add, *listed(key), f"splist {key}"], **kw)
    picker, added, _, again = dumps(out)[:4]
    assert "Road" in picker and "Shared" not in picker, out
    assert "Added to Road" in added and "Added to Road again" in again, out  # a song twice, as on Spotify
    assert [i for i, _, _ in splists(out)[-1][2]][-2:] == ["102", "102"], out
    road = [*TIDAL_PAGE, "wait 800", f"splistopen {key} Road", "wait 800"]
    hold = held(where(rig, "remove", road, "Song 101", **kw), str(rig.base / "remove.png"))
    out, _ = rig.play("remove", [*road, hold, "wait 400", "dump", "sheettap Remove from this playlist", "wait 800",
                                 f"splist {key}"], **kw)
    sheet = dumps(out)[0]
    assert sheet[-5:] == ["Play next", "Add to queue", "Add to playlist", "Add to Tracks", "Remove from this playlist"], sheet
    assert not {"Go to artist", "Go to album", "Go to song radio", "Cancel"}.intersection(sheet), sheet
    assert [i for i, _, _ in splists(out)[-1][2]] == ["104", "102", "102"] and server.revision == 4 and not server.bad, out
    server.reject_edit = True
    out, _ = rig.play("rollback", [*road, hold, "wait 400", "sheettap Remove from this playlist", "wait 500",
                                   "dump", f"splist {key}"], **kw)
    assert "Couldn't remove from Road" in dumps(out)[0] and splists(out)[-1][1] == 3, out
    return "the picker filters playlists, appends (a song twice too) and removes with the current revision"


def check_playlist_create(rig):
    """New playlist... makes a TIDAL playlist holding the song, named on the keyboard."""
    server = Tidal()
    kw = dict(paced=True, env=server.env(), setup=save_account)
    album = [*TIDAL_PAGE, "wait 800", "splistopen tidal:album:9 Al", "wait 800"]
    hold = held(where(rig, "create", album, "Song 102", **kw), str(rig.base / "create.png"))
    out, _ = rig.play("create", [*album, hold, "wait 400", "sheettap Add to playlist", "wait 800", "dump",
                                 "tapon New playlist\u2026", "wait 600", *[kbd_tap(c) for c in "trip"],
                                 kbd_tap("action"), "wait 800", "dump", *listed("tidal:playlists"),
                                 "splist tidal:playlists", *listed(f"tidal:playlist:{UUID % 4}"),
                                 f"splist tidal:playlist:{UUID % 4}"], **kw)
    picker, back = dumps(out)[0], dumps(out)[1]
    assert "New playlist\u2026" in picker and "Road" in picker, f"create: the picker {picker}\n{out}"
    assert "Added to trip" in back and "Al" in back, f"create: not back with the word {back}\n{out}"
    lists = splists(out)[1::2]
    assert [t for _, t, _ in lists[0][2]][:2] == ["trip", "Road"], f"create: the playlists {lists[0]}\n{out}"
    assert [i for i, _, _ in lists[1][2]] == ["102"] and not server.bad, f"create: its songs {lists[1]} {server.bad}\n{out}"
    return "New playlist... makes a TIDAL playlist holding the song"


def main():
    with tempfile.TemporaryDirectory(prefix="r1tidal-") as tmp:
        rig = Rig(Path(tmp))
        failed = 0
        for case in [check_artist, check_artist_links, check_album_artists, check_refresh, check_queue, check_go_album, check_now_playing_album, check_likes, check_playlist_edits, check_playlist_create, check_signin, check_lists_and_play, check_mixes, check_quality_and_encrypted]:
            if sys.argv[1:] and case.__name__ not in sys.argv[1:]:
                continue
            try:
                print(f"ok: {case(rig)}")
            except AssertionError as e:
                failed += 1
                print(f"FAIL: {case.__name__}: {e}")
        if failed:
            return 1
    print("ok: check_tidal")
    return 0


if __name__ == "__main__":
    sys.exit(main())
