#!/usr/bin/env python3
"""A local HTTP server for the podcast host checks: RSS feeds made from a table the check can change (a second
version of a feed), Apple's search answer for R1NET_SEARCH_URL (its shows whose titles hold the words), small MP3s
and a cover from build/fixtures, with Range requests answered as 206. A path can be made to fail (any status), to
stall (headers, then nothing) or to come slowly (bytes a second: audio and feeds).

    with PodServer() as srv:
        srv.show("fork", "Fork Talk", "Jo Cook", [srv.episode("e1", "First", 1700000000)])
        env["R1NET_SEARCH_URL"] = srv.url("/search")
        srv.feed_url("fork")  # http://127.0.0.1:<port>/feed/fork.xml

PodServer(tls=True) answers HTTPS instead (tlsserve.py: srv.tls.future, srv.tls.offered).

Run on its own (`python3 tests/host/podserver.py`), it serves two shows and prints its address until interrupted.
"""
from email.utils import formatdate
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
import threading
import time
import urllib.parse
from xml.sax.saxutils import escape, quoteattr

from tlsserve import Tls

REPO = Path(__file__).resolve().parents[2]
FIX = REPO / "build/fixtures"
COVER = FIX / "covers/c600.jpg"


class _Server(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        pass  # r1net killed mid-answer (a cancel, a stop): its connection resets


class PodServer:
    def __init__(self, tls=False):
        self.shows = {}  # name -> {"title", "author", "art", "episodes": [dict]}
        self.fails = {}  # path -> status
        self.stalls = set()
        self.slow = {}  # path -> bytes a second
        self.art_files = {}  # path -> the file a show's cover is
        self.requests = []  # (method, path, Range header or None)
        self.lock = threading.Lock()
        handler = type("Handler", (_Handler,), {"srv": self})
        self.httpd = _Server(("127.0.0.1", 0), handler)
        self.port = self.httpd.server_address[1]
        self.tls = Tls(self.httpd) if tls else None
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *exc):
        self.httpd.shutdown()
        self.httpd.server_close()

    def url(self, path):
        return f"{'https' if self.tls else 'http'}://127.0.0.1:{self.port}{path}"

    def feed_url(self, name):
        return self.url(f"/feed/{name}.xml")

    def episode(self, guid, title, published, audio="tone.mp3", length=None, duration="0:30", kind="audio/mpeg",
                path=None):
        """An episode whose enclosure is /audio/<audio> (or path); length None: the file's size."""
        if length is None:
            length = (FIX / audio).stat().st_size
        return {"guid": guid, "title": title, "published": published, "path": path or f"/audio/{audio}",
                "length": length, "duration": duration, "type": kind}

    def show(self, name, title, author, episodes, art=True, art_file=None):
        """Sets (or replaces) a show; its cover is /art/<name>.jpg when art: covers/c600.jpg, or art_file (under
        build/fixtures). Apple's answer gives /art/<name>-100.jpg, always c600.jpg."""
        with self.lock:
            self.shows[name] = {"title": title, "author": author, "art": f"/art/{name}.jpg" if art else None,
                                "episodes": list(episodes)}
            self.art_files[f"/art/{name}.jpg"] = FIX / art_file if art_file else COVER

    def fail(self, path, status=500):
        self.fails[path] = status

    def stall(self, path):
        self.stalls.add(path)

    def throttle(self, path, rate):
        self.slow[path] = rate

    def count(self, prefix):
        """How many requests so far had paths starting with prefix."""
        with self.lock:
            return sum(1 for _, p, _ in self.requests if p.startswith(prefix))

    def ranges(self, path):
        """The Range headers of the requests for path, in order (None: none)."""
        with self.lock:
            return [r for m, p, r in self.requests if p == path]

    def rss(self, name):
        s = self.shows[name]
        items = []
        for e in s["episodes"]:
            items.append(
                "<item><title>{}</title><guid isPermaLink=\"false\">{}</guid><pubDate>{}</pubDate>"
                "<itunes:duration>{}</itunes:duration><enclosure url={} length=\"{}\" type=\"{}\"/></item>".format(
                    escape(e["title"]), escape(e["guid"]), formatdate(e["published"], usegmt=True),
                    e["duration"], quoteattr(self.url(e["path"])), e["length"], e["type"]))
        art = f"<itunes:image href={quoteattr(self.url(s['art']))}/>" if s["art"] else ""
        return ("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<rss version=\"2.0\" xmlns:itunes=\"http://www.itunes.com/dtds/podcast-1.0.dtd\"><channel>"
                f"<title>{escape(s['title'])}</title><itunes:author>{escape(s['author'])}</itunes:author>{art}"
                + "".join(items) + "</channel></rss>\n").encode()

    def search(self, term):
        words = term.lower().split()
        results = []
        with self.lock:
            for name, s in self.shows.items():
                if words and all(w in s["title"].lower() for w in words):
                    r = {"wrapperType": "track", "kind": "podcast", "collectionName": s["title"],
                         "artistName": s["author"], "feedUrl": self.feed_url(name)}
                    if s["art"]:
                        r["artworkUrl100"] = self.url(f"/art/{name}-100.jpg")
                    results.append(r)
        return json.dumps({"resultCount": len(results), "results": results}).encode()


class _Handler(BaseHTTPRequestHandler):
    srv = None
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_GET(self):
        srv = self.srv
        parsed = urllib.parse.urlsplit(self.path)
        path = parsed.path
        with srv.lock:
            srv.requests.append(("GET", path, self.headers.get("Range")))
        if path in srv.fails:
            return self.answer(srv.fails[path], b"no\n", "text/plain")
        if path in srv.stalls:
            self.send_response(200)
            self.send_header("Content-Type", "audio/mpeg")
            self.send_header("Content-Length", "1000000")
            self.end_headers()
            self.wfile.flush()
            time.sleep(120)
            return
        if path == "/search":
            term = urllib.parse.parse_qs(parsed.query).get("term", [""])[0]
            return self.answer(200, srv.search(term), "application/json")
        m = re.fullmatch(r"/feed/([\w-]+)\.xml", path)
        if m and m.group(1) in srv.shows:
            with srv.lock:
                body = srv.rss(m.group(1))
            return self.answer(200, body, "application/rss+xml", srv.slow.get(path))
        if re.fullmatch(r"/art/[\w-]+\.jpg", path):
            return self.answer(200, srv.art_files.get(path, COVER).read_bytes(), "image/jpeg")
        m = re.fullmatch(r"/audio/([\w.-]+)", path)
        if m and (FIX / m.group(1)).is_file():
            return self.file(path, (FIX / m.group(1)).read_bytes())
        return self.answer(404, b"not found\n", "text/plain")

    def answer(self, status, body, kind, rate=None):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.send_body(body, rate)

    def send_body(self, data, rate):
        """data at once, or rate bytes a second (a tenth each tenth of a second)."""
        try:
            if not rate:
                self.wfile.write(data)
                return
            step = max(1, rate // 10)
            for at in range(0, len(data), step):
                self.wfile.write(data[at:at + step])
                self.wfile.flush()
                time.sleep(0.1)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def file(self, path, data):
        start = 0
        rng = re.fullmatch(r"bytes=(\d+)-", self.headers.get("Range") or "")
        if rng and int(rng.group(1)) < len(data):
            start = int(rng.group(1))
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {start}-{len(data) - 1}/{len(data)}")
        else:
            self.send_response(200)
        self.send_header("Content-Type", "audio/mpeg")
        self.send_header("Content-Length", str(len(data) - start))
        self.send_header("Accept-Ranges", "bytes")
        self.end_headers()
        self.send_body(data[start:], self.srv.slow.get(path))


def main():
    with PodServer() as srv:
        srv.show("fork", "Fork Talk", "Jo Cook", [srv.episode("f1", "Knives Out", 1700000000),
                                                  srv.episode("f2", "Spoons In", 1700086400, "tone_long.mp3")])
        srv.show("forest", "Forest Fork", "Ann Oak", [srv.episode("o1", "Trees", 1690000000)])
        print(f"podserver: {srv.url('/')} (R1NET_SEARCH_URL={srv.url('/search')})", flush=True)
        try:
            while True:
                time.sleep(3600)
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
