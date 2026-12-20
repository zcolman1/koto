#!/usr/bin/env python3
"""A local Icecast-like server for the radio host checks, with a fake Radio Browser on the same port.

Each stream path loops a fixture from build/fixtures at 8 times its real rate, with ICY titles (icy-metaint 8192, to a
client that asks with Icy-MetaData: 1) taken from a list in turn, the next every 64 KiB of audio. Per path, settable
at any time (the next connection takes them): status ("HTTP/1.0" or "ICY"), drop_after (audio bytes, then the
connection closes), stall_after (audio bytes, then nothing more, the connection held), code (an HTTP error status in
place of the stream, from the connection code_after on: 0, the first), html (a page in place of audio: a wrong
format) and pls (a .pls playlist pointing at another path). `connects` counts each path's requests. The directory answers /json/stations/search (name= matches a part of the name, tag= a whole tag, both
recorded in `queries`; `search_delay` seconds late) from the stations added, and /json/url/<uuid> (recorded in `clicks`).

    with RadioServer() as srv:
        srv.stream("/s/one", "radio.mp3", "audio/mpeg", kbps=128)
        srv.station("uuid-1", "One FM", "/s/one", "MP3", 128, tags=["jazz"])
        env["R1NET_RADIO_URL"] = srv.url("")
"""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import socket
import threading
import time
import urllib.parse

REPO = Path(__file__).resolve().parents[2]
FIX = REPO / "build/fixtures"
METAINT = 8192
TITLE_EVERY = 64 * 1024
SPEED = 8
# The fixtures' lengths in seconds (radio_chained.ogg's two links together), for the rate.
SECONDS = {"radio.mp3": 20.04, "radio.aac": 20.4, "radio_he.aac": 2.14, "radio.ogg": 4.0, "radio_chained.ogg": 7.0,
           "radio.opus": 4.0}


def strip_id3(data):
    """An MP3 without its leading ID3v2 tag (so a loop has no tag mid-stream)."""
    if data[:3] != b"ID3" or len(data) < 10:
        return data
    size = (data[6] << 21) | (data[7] << 14) | (data[8] << 7) | data[9]
    return data[10 + size + (10 if data[5] & 0x10 else 0):]


class _Server(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        pass  # r1net killed mid-stream: its connection resets


class RadioServer:
    def __init__(self):
        self.paths = {}  # path -> its settings
        self.stations = []  # the directory's, as Radio Browser gives them
        self.queries = []  # ("name" | "tag", text)
        self.clicks = []  # uuids
        self.connects = {}  # path -> streams begun
        self.search_delay = 0  # seconds the directory takes over each search's answer
        self.lock = threading.Lock()
        self.closing = threading.Event()
        handler = type("Handler", (_Handler,), {"srv": self})
        self.httpd = _Server(("127.0.0.1", 0), handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *exc):
        self.closing.set()
        self.httpd.shutdown()
        self.httpd.server_close()

    def url(self, path):
        return f"http://127.0.0.1:{self.port}{path}"

    def stream(self, path, fixture, kind, kbps=0, titles=("Artist A - Song One", "Artist B - Song Two"), **settings):
        """A stream at path: the fixture looped, as Content-Type kind (icy-br kbps when not 0)."""
        data = (FIX / fixture).read_bytes()
        rate = int(len(data) / SECONDS[fixture] * SPEED)
        loop = strip_id3(data) if fixture.endswith(".mp3") else data
        with self.lock:
            self.paths[path] = dict(first=data, loop=loop, kind=kind, kbps=kbps, rate=rate, titles=list(titles),
                                    status="HTTP/1.0", drop_after=None, stall_after=None, code=None, code_after=0,
                                    html=False, pls=None)
            self.paths[path].update(settings)

    def set(self, path, **settings):
        with self.lock:
            self.paths[path].update(settings)

    def station(self, uuid, name, path, codec, bitrate, country="", favicon="", tags=(), clicks=0, hls=0, homepage=""):
        """A station in the directory, its stream at path on this server (or an address of its own)."""
        url = path if path.startswith("http") else self.url(path)
        with self.lock:
            self.stations.append(dict(stationuuid=uuid, name=name, url_resolved=url, codec=codec, bitrate=bitrate,
                                      hls=hls, country=country, favicon=favicon, tags=",".join(tags),
                                      clickcount=clicks, homepage=homepage))

    def search(self, field, text):
        with self.lock:
            self.queries.append((field, text))
            if field == "name":
                found = [s for s in self.stations if text.lower() in s["name"].lower()]
            else:
                found = [s for s in self.stations if text.lower() in s["tags"].lower().split(",")]
        return json.dumps(found).encode()


class _Handler(BaseHTTPRequestHandler):
    srv = None
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_GET(self):
        srv = self.srv
        parsed = urllib.parse.urlsplit(self.path)
        path = parsed.path
        query = urllib.parse.parse_qs(parsed.query)
        if path == "/json/stations/search":
            field = "name" if "name" in query else "tag"
            time.sleep(srv.search_delay)
            return self.answer(200, srv.search(field, query.get(field, [""])[0]), "application/json")
        if path.startswith("/json/url/"):
            with srv.lock:
                srv.clicks.append(path[len("/json/url/"):])
            return self.answer(200, b'{"ok":true}', "application/json")
        if path in ("/logo.png", "/apple-touch-icon.png"):  # a favicon; a website's touch icon
            return self.answer(200, (FIX / "covers/alpha.png").read_bytes(), "image/png")
        if path == "/page.html":  # a favicon address that answers a web page, as many in the directory do
            return self.answer(200, b"<!doctype html><title>not a logo</title>", "text/html")
        with srv.lock:
            p = dict(srv.paths[path]) if path in srv.paths else None
            n = srv.connects.get(path, 0)
            srv.connects[path] = n + 1
        if not p:
            return self.answer(404, b"not found\n", "text/plain")
        if p["code"] and n >= p["code_after"]:
            return self.answer(p["code"], b"no\n", "text/plain")
        if p["html"]:
            return self.answer(200, b"<html><body>Not a stream</body></html>\n", "text/html")
        if p["pls"]:
            body = f"[playlist]\nNumberOfEntries=1\nFile1={srv.url(p['pls'])}\nTitle1=Stream\n".encode()
            return self.answer(200, body, "audio/x-scpls")
        self.stream(p, self.headers.get("Icy-MetaData") == "1")

    def answer(self, status, body, kind):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def stream(self, p, meta):
        """The fixture in a loop at its rate, with a title block every METAINT bytes when meta, until the client
        goes, drop_after (the connection closed) or stall_after (held, with nothing more)."""
        status = "ICY 200 OK" if p["status"] == "ICY" else "HTTP/1.0 200 OK"
        head = [status, f"Content-Type: {p['kind']}", "icy-name: Test", "Cache-Control: no-cache"]
        if p["kbps"]:
            head.append(f"icy-br: {p['kbps']}")
        if meta:
            head.append(f"icy-metaint: {METAINT}")
        self.close_connection = True
        try:
            self.wfile.write(("\r\n".join(head) + "\r\n\r\n").encode())
            self.wfile.flush()
            data, sent, since_meta, at = p["first"], 0, 0, 0
            t0 = time.monotonic()
            while not self.srv.closing.is_set():
                limit = p["drop_after"] if p["drop_after"] is not None else p["stall_after"]
                if limit is not None and sent >= limit:
                    if p["drop_after"] is not None:
                        self.connection.shutdown(socket.SHUT_RDWR)
                        return
                    while not self.srv.closing.is_set():  # stalled: the client gives up
                        time.sleep(0.2)
                    return
                if at >= len(data):
                    data, at = p["loop"], 0
                n = min(4096, len(data) - at, METAINT - since_meta if meta else 4096)
                if limit is not None:
                    n = min(n, limit - sent)
                chunk = data[at:at + n]
                at += n
                sent += n
                since_meta += n
                if meta and since_meta == METAINT:
                    title = p["titles"][(sent // TITLE_EVERY) % len(p["titles"])]
                    text = f"StreamTitle='{title}';".encode()
                    blocks = (len(text) + 15) // 16
                    chunk += bytes([blocks]) + text.ljust(blocks * 16, b"\0")
                    since_meta = 0
                self.wfile.write(chunk)
                self.wfile.flush()
                due = t0 + sent / p["rate"]
                wait = due - time.monotonic()
                if wait > 0:
                    time.sleep(wait)
        except (BrokenPipeError, ConnectionResetError, OSError):
            pass


if __name__ == "__main__":
    with RadioServer() as s:
        s.stream("/s/mp3", "radio.mp3", "audio/mpeg", kbps=128)
        s.station("u-mp3", "MP3 FM", "/s/mp3", "MP3", 128, country="Netherlands", tags=["jazz"])
        print(f"serving on {s.url('')}; R1NET_RADIO_URL={s.url('')}")
        try:
            while True:
                time.sleep(1)
        except KeyboardInterrupt:
            pass
