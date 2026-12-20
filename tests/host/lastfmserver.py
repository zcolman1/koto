#!/usr/bin/env python3
"""A fake Last.fm for the scrobbling host checks, as podserver.py: `auth.getMobileSession` and `track.scrobble` over
POST, in Last.fm's XML. Every call's api_sig is checked with key KEY and secret SECRET; a mismatch answers error 13 and
is recorded. Accepted plays are recorded with their times, each batch as it came. Its script:

    with LastFmServer() as srv:
        env["R1NET_LASTFM_URL"] = srv.url()
        srv.ignored["Bad Song"] = 3           # that track's ignoredMessage code
        srv.reject_batch_with["Bad Song"] = 6 # error 6 for any batch that holds it
        srv.error_next(11, 2)                 # the next 2 scrobble calls answer error 11
        srv.garbage_next(1)                   # the next scrobble call answers something that is not XML
        srv.stall_next(1, hold=2)             # the next scrobble call: no answer, the connection closes after 2 s
        srv.stall_next(1, hold=120, accept=True)  # the plays taken, then no answer
        srv.revoke("colman")                  # that user's session is no longer good: error 9
        srv.delay = 0.3                       # every scrobble call takes this long to answer

Run on its own (`python3 tests/host/lastfmserver.py`), it prints its address until interrupted.
"""
from hashlib import md5
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading
import time
import urllib.parse
from xml.sax.saxutils import escape

KEY = "KEY"
SECRET = "SECRET"
USERS = {"colman": "right-pass", "other": "other-pass", "コルマン": "p&a+s%s\"q\"パス"}
ERRORS = {4: "Authentication Failed", 6: "Invalid parameters", 9: "Invalid session key", 11: "Service Offline",
          13: "Invalid method signature supplied", 16: "Temporarily unavailable", 29: "Rate limit exceeded"}


def signature(params):
    """Last.fm's: the parameters but api_sig, format and callback, sorted by name, each name then value, then the
    secret; MD5 in hex."""
    text = "".join(k + v for k, v in sorted(params.items()) if k not in ("api_sig", "format", "callback"))
    return md5((text + SECRET).encode()).hexdigest()


def failed(code):
    return f'<?xml version="1.0" encoding="UTF-8"?>\n<lfm status="failed"><error code="{code}">' \
           f"{escape(ERRORS.get(code, 'Failed'))}</error></lfm>\n".encode()


def session_xml(name, key):
    return (f'<?xml version="1.0" encoding="UTF-8"?>\n<lfm status="ok"><session><name>{escape(name)}</name>'
            f"<key>{escape(key)}</key><subscriber>0</subscriber></session></lfm>\n").encode()


def scrobbles_xml(plays, codes):
    rows = "".join(
        f'<scrobble><track corrected="0">{escape(p["track"])}</track>'
        f'<artist corrected="0">{escape(p["artist"])}</artist>'
        f'<album corrected="0">{escape(p["album"])}</album><timestamp>{p["timestamp"]}</timestamp>'
        f'<ignoredMessage code="{c}"></ignoredMessage></scrobble>' for p, c in zip(plays, codes))
    taken = sum(1 for c in codes if c == 0)
    return (f'<?xml version="1.0" encoding="UTF-8"?>\n<lfm status="ok"><scrobbles accepted="{taken}" '
            f'ignored="{len(codes) - taken}">{rows}</scrobbles></lfm>\n').encode()


class _Server(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        pass  # r1net killed mid-answer (a cancel, a quit): its connection resets


class LastFmServer:
    def __init__(self):
        self.lock = threading.Lock()
        self.sessions = {}  # user -> the key that is good now
        self.minted = 0
        self.ignored = {}  # track -> ignoredMessage code
        self.reject_batch_with = {}  # track -> the error code of a batch that holds it
        self.errors = []  # the error codes (or "garbage") of the next scrobble calls
        self.stalls = []  # the next scrobble calls' (hold seconds, accept first)
        self.delay = 0.0
        self.requests = []  # each scrobble call as it came: a list of plays (dicts), its session in each
        self.accepted = []  # the plays answered with code 0, in order; "sk" the session they came with
        self.bad_sigs = []  # the methods of calls whose api_sig was wrong
        self.signins = []  # the usernames tried
        self.signin_holds = []  # the next sign-ins' hold seconds: no answer, then the connection goes
        handler = type("Handler", (_Handler,), {"srv": self})
        self.httpd = _Server(("127.0.0.1", 0), handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *exc):
        self.httpd.shutdown()
        self.httpd.server_close()

    def url(self):
        return f"http://127.0.0.1:{self.port}/2.0/"

    def session(self, user):
        """The good session of user, one made if there is none (a sign-in done before the check's run)."""
        with self.lock:
            if user not in self.sessions:
                self.minted += 1
                self.sessions[user] = f"SK{self.minted:04d}xyzzy"
            return self.sessions[user]

    def revoke(self, user):
        with self.lock:
            self.sessions.pop(user, None)

    def error_next(self, code, count=1):
        with self.lock:
            self.errors += [code] * count

    def garbage_next(self, count=1):
        with self.lock:
            self.errors += ["garbage"] * count

    def stall_next(self, count=1, hold=120, accept=False):
        with self.lock:
            self.stalls += [(hold, accept)] * count

    def titles(self):
        """The accepted plays' tracks, in order."""
        with self.lock:
            return [p["track"] for p in self.accepted]

    def batches(self):
        """The tracks of each scrobble call as it came."""
        with self.lock:
            return [[p["track"] for p in r] for r in self.requests]

    def scrobble(self, params):
        """track.scrobble: (status, body), or (None, hold) for a stall that sends nothing."""
        plays = []
        while f"track[{len(plays)}]" in params:
            i = len(plays)
            plays.append({"artist": params.get(f"artist[{i}]", ""), "track": params[f"track[{i}]"],
                          "album": params.get(f"album[{i}]", ""), "timestamp": int(params[f"timestamp[{i}]"]),
                          "duration": int(params.get(f"duration[{i}]", "0")), "sk": params.get("sk", "")})
        with self.lock:
            self.requests.append(plays)
            stall = self.stalls.pop(0) if self.stalls else None
            error = None
            if not stall and self.errors:
                error = self.errors.pop(0)
            good = params.get("sk") in self.sessions.values()
            if error is None and not stall:
                for p in plays:
                    if p["track"] in self.reject_batch_with:
                        error = self.reject_batch_with[p["track"]]
                        break
            if error == "garbage":
                return 200, b"<html>not an answer"
            if error is not None:
                return 400, failed(error)
            if not good:
                return 403, failed(9)
            codes = [self.ignored.get(p["track"], 0) for p in plays]
            if stall and not stall[1]:
                return None, stall[0]
            self.accepted += [p for p, c in zip(plays, codes) if c == 0]
            if stall:
                return None, stall[0]
            return 200, scrobbles_xml(plays, codes)

    def signin(self, params):
        user, password = params.get("username", ""), params.get("password", "")
        with self.lock:
            self.signins.append(user)
        if USERS.get(user) != password:
            return 403, failed(4)
        self.revoke(user)  # a new key each time, as for a new device
        return 200, session_xml(user, self.session(user))


class _Handler(BaseHTTPRequestHandler):
    srv = None
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_POST(self):
        srv = self.srv
        length = int(self.headers.get("Content-Length") or 0)
        params = dict(urllib.parse.parse_qsl(self.rfile.read(length).decode(), keep_blank_values=True))
        method = params.get("method", "")
        if params.get("api_key") != KEY:
            return self.answer(403, failed(10))
        if params.get("api_sig") != signature(params):
            with srv.lock:
                srv.bad_sigs.append(method)
            return self.answer(403, failed(13))
        if method == "auth.getMobileSession":
            with srv.lock:
                hold = srv.signin_holds.pop(0) if srv.signin_holds else None
            if hold is not None:
                time.sleep(hold)
                self.close_connection = True
                return None
            return self.answer(*srv.signin(params))
        if method == "track.scrobble":
            status, body = srv.scrobble(params)
            if status is None:  # a stall: nothing comes, then the connection goes
                time.sleep(body)
                self.close_connection = True
                return None
            time.sleep(srv.delay)
            return self.answer(status, body)
        return self.answer(400, failed(3))

    def answer(self, status, body):
        self.send_response(status)
        self.send_header("Content-Type", "text/xml; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def main():
    with LastFmServer() as srv:
        print(f"lastfmserver: {srv.url()} (R1NET_LASTFM_URL), key {KEY}, secret {SECRET}", flush=True)
        try:
            while True:
                time.sleep(3600)
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
