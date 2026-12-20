"""HTTPS for the host checks' servers, with the certificates of spotify/tests/net/tls (its make.py): ok.pem, valid
2000-2199, and future.pem, not valid before 2199 (as every certificate looks to an R1 whose clock the network has not
set yet). r1net trusts their CA when R1NET_TEST_ROOTS names CA (host builds only).

    srv = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    tls = Tls(srv)        # srv now answers HTTPS
    tls.future = 1        # the next handshake offers future.pem (r1net refuses it: "clock"), then ok.pem again
    tls.offered           # the certificates offered so far, in order: "future" or "ok"
"""
from pathlib import Path
import ssl
import threading

TLS = Path(__file__).resolve().parents[2] / "spotify/tests/net/tls"
CA = TLS / "ca.pem"


def _context(cert):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(TLS / cert, TLS / "leaf.key")
    return ctx


class Tls:
    def __init__(self, httpd):
        self.contexts = {"ok": _context("ok.pem"), "future": _context("future.pem")}
        self.future = 0
        self.offered = []
        self.lock = threading.Lock()
        accept = httpd.get_request

        def get_request():
            sock, addr = accept()
            with self.lock:
                which = "future" if self.future > 0 else "ok"
                self.future -= which == "future"
                self.offered.append(which)
            sock.settimeout(10)
            try:
                tls = self.contexts[which].wrap_socket(sock, server_side=True)  # the handshake: a refusal raises
            except OSError:
                sock.close()
                raise
            tls.settimeout(None)
            return tls, addr

        httpd.get_request = get_request
