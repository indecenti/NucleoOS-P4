#!/usr/bin/env python3
"""nv_ota_gate - the update image, once: stops boards that download an update, restart and never install it.

Why (docs/OTA.md, "Boards that cannot install"): systems 1.2.1 to 1.2.202 read exFAT cards, the recovery they carry
does not. On an exFAT card a hands-free update is downloaded, the board restarts, recovery finds nothing, the old
system starts again and asks for the same image a few minutes later, for ever. Nothing in the static channel tells
such a board from a healthy one before its first restart; asking again for an image it already had does.

The manifest's `url` (not signed) points here. The answer is a 302 to the image on GitHub Pages, or 410 when the same
address got one too recently: every firmware since 1.2.1 follows the redirect, and on any other status reports
"Download failed" and does NOT restart. If this service is down nobody updates and nobody loops.

    GET /ota/i/nucleos-anima-<version>[-rev3].bin   302 or 410 (HEAD: 302, not counted)
    GET /ota/gate                                   200 "nv-ota-gate 1" (tools/dist.py checks it before publishing)

Standard library only, listens on 127.0.0.1 behind nginx (ota_gate.nginx.conf). Addresses never reach the disk: they
are kept in RAM as a hash salted with a value drawn at every start, and forgotten after FORGET_S.
"""
import argparse
import collections
import hashlib
import ipaddress
import os
import re
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PAGES = "https://indecenti.github.io/nucleoos-p4-store/ota/"
HEALTH = b"nv-ota-gate 1\n"
IMAGE = re.compile(r"/ota/i/(nucleos-anima-(\d{1,4}\.\d{1,4}\.\d{1,5})(-rev3)?\.bin)")

HOUR, DAY = 3600, 86400
# Seconds to wait before the 2nd, 3rd, 4th... image for the same address. A healthy board needs one image; the next
# ones serve a second board in the same home, a download that broke, or an address shared by many homes.
GAPS = (15 * 60, 1 * DAY, 7 * DAY, 30 * DAY)
FORGET_S = 60 * DAY
MAX_ENTRIES = 20000          # about 6 MB; the address unseen for longest goes first


class Gate:
    """Who may have the image now. Pure apart from the salt: the caller passes the time."""

    def __init__(self, max_entries=MAX_ENTRIES):
        self._salt = os.urandom(16)
        self._seen = collections.OrderedDict()   # key -> [version, asks, step, last_grant, last_seen]
        self._max = max_entries

    def __len__(self):
        return len(self._seen)

    def key(self, address, flavor):
        ip = ipaddress.ip_address(address)
        if ip.version == 6:
            ip = ip.ipv4_mapped or ipaddress.ip_network((ip, 64), strict=False).network_address   # a home is a /64
        return hashlib.blake2s(ip.packed + flavor.encode(), key=self._salt, digest_size=12).digest()

    def ask(self, address, version, flavor, now):
        k = self.key(address, flavor)
        e = self._seen.get(k)
        if e and now - e[4] > FORGET_S:
            e = None
        if e and e[0] != version:
            # Asked once for the previous version and never again: it was installed, start afresh. Asked again: this
            # address may hold a board that cannot install, so the new version does not restart the count.
            e = None if e[1] == 1 else [version, 0] + e[2:]
        if e is None:
            e = [version, 0, 0, None, now]
        e[1] += 1
        e[4] = now
        ok = e[3] is None or now - e[3] >= GAPS[min(e[2], len(GAPS)) - 1]
        if ok:
            e[2] += 1
            e[3] = now
        self._seen[k] = e
        self._seen.move_to_end(k)
        while len(self._seen) > self._max:
            self._seen.popitem(last=False)
        return ok


def make_handler(gate, clock=time.monotonic):
    lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        server_version = "nv-ota-gate"
        sys_version = ""
        timeout = 10

        def reply(self, status, body=b"", **headers):
            self.send_response(status)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            for k, v in headers.items():
                self.send_header(k, v)
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def handle_any(self):
            if self.path.split("?")[0] == "/ota/gate":   # dist.py adds ?nocache=
                return self.reply(200, HEALTH)
            m = IMAGE.fullmatch(self.path)
            if not m:
                return self.reply(404)
            where = PAGES + m.group(1)
            if self.command == "HEAD":
                return self.reply(302, Location=where)
            try:
                with lock:
                    ok = gate.ask(self.headers.get("X-Real-IP", ""), m.group(2), m.group(3) or "", clock())
            except ValueError:   # nginx did not say who asks: refuse, never let everyone loop
                return self.reply(503)
            return self.reply(302, Location=where) if ok else self.reply(410, b"already downloaded\n")

        do_GET = do_HEAD = handle_any

        def log_message(self, *a):   # no request log at all
            pass

    return Handler


def main():
    ap = argparse.ArgumentParser(description="hand out each update image once per address")
    ap.add_argument("--port", type=int, default=8791)
    a = ap.parse_args()
    ThreadingHTTPServer(("127.0.0.1", a.port), make_handler(Gate())).serve_forever()


if __name__ == "__main__":
    main()
