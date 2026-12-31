#!/usr/bin/env python3
"""companion_finto.py - un finto Bitfocus Companion per le prove: la Satellite API su WebSocket, dalla sola documentazione
pubblica (https://companion.free/for-developers/Satellite-API). Non e' Companion e non ne contiene codice.

A mano, per provare la scheda senza Companion (nell'app si scrive l'indirizzo di questo PC):

    python companion_finto.py [--porta 16623] [--api 1.18.0] [--ascolta 0.0.0.0]

Libreria standard piu' Pillow per dipingere i tasti. Le pagine sono finte: regia, luci, audio.
"""
import argparse
import base64
import hashlib
import io
import random
import socket
import struct
import threading
import time

from PIL import Image, ImageDraw, ImageFont

ROSSO, VERDE, BLU, VIOLA, GRIGIO, AMBRA = "#c8201e", "#138a4a", "#1d4f9e", "#5b3596", "#23262b", "#c47a08"
PAGINE = [
    ("CAM_1:r CAM_2 CAM_3 CAM_4 CAM_5 DRONE PGM_KEY FTB "
     "CAM_1:g CAM_2 CAM_3 CAM_4 CUT:w AUTO:a MIX_1.0s WIPE "
     "INTRO:b OSPITI TITOLI:v SOTTO_PANCIA LOGO:v PUNTI REPLAY:a REPLAY_50% "
     "REC:r LIVE:g MIC_1 MIC_2 MUSICA APPLAUSI PAUSA TIMER_12:40"),
    ("LUCI_100% LUCI_50% LUCI_0% CALDA:a FREDDA:b ROSSO:r BLU:b VERDE:g " + "- " * 24),
    ("MIC_1:g MIC_2:g MIC_3 MIC_4 PC:b TELEFONO MUSICA:v MASTER:r " + "- " * 24),
]
PAGINE_EN = PAGINE[0].replace("OSPITI", "GUESTS").replace("TITOLI", "TITLES").replace("SOTTO_PANCIA", "LOWER_THIRD") \
    .replace("PUNTI", "SCORE").replace("MUSICA", "MUSIC").replace("APPLAUSI", "APPLAUSE").replace("PAUSA", "BREAK")


def font(px):
    for p in ("/mnt/c/Windows/Fonts/arialbd.ttf", "C:/Windows/Fonts/arialbd.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"):
        try:
            return ImageFont.truetype(p, px)
        except OSError:
            pass
    return ImageFont.load_default()


def voce(pagina, i):
    v = pagina.split()
    nome, _, c = (v[i] if i < len(v) else "-").partition(":") if not (i < len(v) and v[i].startswith("TIMER")) else (v[i], "", "")
    if nome == "-":
        return "", "#000000", "#ffffff"
    fondo = {"r": ROSSO, "g": VERDE, "b": BLU, "v": VIOLA, "a": AMBRA, "w": "#e8e8e8"}.get(c, GRIGIO)
    return nome.replace("_", "\n"), fondo, "#101010" if c == "w" else "#ffffff"


class Collegato:
    def __init__(self, srv, s):
        self.srv, self.s, self.buf = srv, s, b""
        self.lucchetto = threading.Lock()
        self.pezzi = 0          # > 0: ogni messaggio spezzato in frame di lunghezza a caso fino a tanto
        self.frammenta = False  # frame WebSocket di continuazione invece di messaggi separati
        self.a_capo = "\n"
        self.dev = {}

    def stretta(self):
        while b"\r\n\r\n" not in self.buf:
            d = self.s.recv(4096)
            if not d:
                raise OSError
            self.buf += d
        t, self.buf = self.buf.split(b"\r\n\r\n", 1)
        k = [r.split(b":", 1)[1].strip() for r in t.split(b"\r\n") if r.lower().startswith(b"sec-websocket-key")][0]
        a = base64.b64encode(hashlib.sha1(k + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())
        self.s.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + a + b"\r\n\r\n")

    def frame(self, d, op=1, fine=True):
        n = len(d)
        t = bytes([(0x80 if fine else 0) | op]) + (bytes([n]) if n < 126 else b"\x7e" + struct.pack(">H", n) if n < 65536 else b"\x7f" + struct.pack(">Q", n))
        self.s.sendall(t + d)

    def manda(self, riga):
        d = (riga + self.a_capo).encode() if isinstance(riga, str) else riga
        with self.lucchetto:
            try:
                pezzi = self.pezzi
                if not pezzi:
                    return self.frame(d)
                primo = True
                while d:
                    k = random.randint(1, pezzi)
                    p, d = d[:k], d[k:]
                    self.frame(p, 1 if primo or not self.frammenta else 0, not self.frammenta or not d)
                    primo = False
            except OSError:                          # chi se n'e' andato puo' aver lasciato righe ancora da leggere
                pass

    def leggi(self, n):
        while len(self.buf) < n:
            d = self.s.recv(65536)
            if not d:
                raise OSError
            self.buf += d
        r, self.buf = self.buf[:n], self.buf[n:]
        return r

    def messaggio(self):
        a, b = self.leggi(2)
        n = b & 127
        if n == 126:
            n = struct.unpack(">H", self.leggi(2))[0]
        k = self.leggi(4)
        return a & 15, bytes(c ^ k[i & 3] for i, c in enumerate(self.leggi(n)))

    def tasto(self, i, premuto=False, bitmap=None, testo=None, fondo=None, extra=""):
        d = self.dev
        t, f, c = voce(self.srv.pagina_testo(), i)
        t, f = t if testo is None else testo, f if fondo is None else fondo
        px = int(d.get("BITMAPS", 72))
        r = f"KEY-STATE DEVICEID={d['DEVICEID']} KEY={i} TYPE=BUTTON PRESSED={int(premuto)}"
        if self.srv.api >= (1, 10):
            r += f' LOCATION="{self.srv.pagina + 1}/{i // int(d["KEYS_PER_ROW"])}/{i % int(d["KEYS_PER_ROW"])}"'
        if px:
            if bitmap is None:
                im = dipingi(px, t, f, c, premuto)
                if d.get("BITMAP_FORMAT") == "png":
                    b = io.BytesIO()
                    im.save(b, "PNG")
                    bitmap = "data:image/png;base64," + base64.b64encode(b.getvalue()).decode()
                else:
                    bitmap = base64.b64encode(im.tobytes()).decode()
            r += f" BITMAP={bitmap}"
        r += f' COLOR={f} TEXTCOLOR={c} TEXT="{base64.b64encode(t.encode()).decode()}" FONT_SIZE="auto"{extra}'
        self.manda(r)

    def tutti(self):
        for i in range(int(self.dev["KEYS_TOTAL"])):
            self.tasto(i)


_disegni = {}


def dipingi(px, t, f, c, premuto):
    k = (px, t, f, c, premuto)
    if k not in _disegni:
        im = Image.new("RGB", (px, px), f)
        d = ImageDraw.Draw(im)
        if t:
            q = int(px * 0.3)
            while q > 8:
                fo = font(q)
                b = d.multiline_textbbox((0, 0), t, font=fo, align="center", spacing=px * 0.02)
                if b[2] - b[0] < px * 0.86:
                    break
                q -= 1
            d.multiline_text(((px - b[2] - b[0]) / 2, (px - b[3] - b[1]) / 2), t, font=fo, fill=c, align="center", spacing=px * 0.02)
        if premuto:
            d.rectangle((0, 0, px - 1, px - 1), outline="#ffd040", width=max(2, px // 24))
        _disegni[k] = im
    return _disegni[k]


class Finto:
    """scena(collegato, riga) -> True se ha gestito lei la riga."""

    def __init__(self, porta=0, api="1.18.0", ascolta="127.0.0.1", scena=None, begin=None, caps=None, inglese=False, stampa=False):
        self.api_testo, self.api = api, tuple(int(x) for x in api.split(".")[:2])
        self.pagina, self.eventi, self.righe, self.connessi, self.stampa = 0, [], [], [], stampa
        self.scena, self.begin, self.inglese, self.muto = scena, begin, inglese, False
        self.caps = caps if caps is not None else "CAPS SUBSCRIPTIONS=1" + (" BITMAP_FORMATS=rgb,png,webp" if self.api >= (1, 12) else "")
        self.s = socket.socket()
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.bind((ascolta, porta))
        self.s.listen()
        self.porta = self.s.getsockname()[1]
        self.arrivi = []
        threading.Thread(target=self.accetta, daemon=True).start()

    def pagina_testo(self):
        return PAGINE_EN if self.inglese and self.pagina % 3 == 0 else PAGINE[self.pagina % 3]

    def accetta(self):
        while True:
            try:
                s, _ = self.s.accept()
            except OSError:
                return
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.arrivi.append(time.monotonic())
            threading.Thread(target=self.serve, args=(Collegato(self, s),), daemon=True).start()

    def spegni(self):
        try:
            self.s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.s.close()
        self.stacca()

    def stacca(self):
        for c in self.connessi:
            try:
                c.s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            c.s.close()
        self.connessi = []

    def serve(self, c):
        try:
            c.stretta()
            self.connessi.append(c)
            if self.scena:
                self.scena(c, None)
            c.manda(self.begin or f"BEGIN CompanionVersion=finto ApiVersion={self.api_testo}")
            if self.api >= (1, 10) and self.caps:
                c.manda(self.caps)
            while True:
                op, d = c.messaggio()
                if op == 8:
                    break
                for r in d.decode(errors="replace").splitlines():
                    self.righe.append(r)
                    if self.stampa and not r.startswith("PING"):
                        print("<", r, flush=True)
                    if self.muto or (self.scena and self.scena(c, r)):
                        continue
                    self.normale(c, r)
        except (OSError, IndexError):
            pass
        if c in self.connessi:
            self.connessi.remove(c)

    def normale(self, c, r):
        cmd, _, resto = r.partition(" ")
        a = argomenti(resto)
        if cmd == "PING":
            c.manda("PONG " + resto)
        elif cmd == "CLIENT-INFO":
            c.manda("CLIENT-INFO OK")
        elif cmd == "ADD-DEVICE":
            c.dev = a
            c.manda(f"ADD-DEVICE OK DEVICEID={a['DEVICEID']}")
            c.manda(f"BRIGHTNESS DEVICEID={a['DEVICEID']} VALUE=100")
            c.tutti()
        elif cmd == "KEY-PRESS":
            i, giu = int(a["KEY"]), a["PRESSED"] == "true"
            self.eventi.append((i, giu))
            c.tasto(i, giu)
        elif cmd == "CHANGE-PAGE":
            self.eventi.append(("pagina", a["DIRECTION"]))
            self.pagina = (self.pagina + (1 if a["DIRECTION"] == "1" else -1)) % 3
            c.manda("CHANGE-PAGE OK")
            c.tutti()
        elif cmd == "PINCODE-KEY":
            self.eventi.append(("pin", a["KEY"]))
        elif cmd == "QUIT":
            self.eventi.append("quit")
            c.s.close()


def argomenti(s):
    o, i = {}, 0
    while i < len(s):
        if s[i] == " ":
            i += 1
            continue
        e = s.find("=", i)
        if e < 0:
            break
        k = s[i:e]
        if s[e + 1:e + 2] == '"':
            f = s.find('"', e + 2)
            o[k], i = s[e + 2:f], f + 1
        else:
            f = s.find(" ", e)
            f = len(s) if f < 0 else f
            o[k], i = s[e + 1:f], f
    return o


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--porta", type=int, default=16623)
    p.add_argument("--api", default="1.18.0")
    p.add_argument("--ascolta", default="0.0.0.0")
    p.add_argument("--inglese", action="store_true")
    a = p.parse_args()
    f = Finto(a.porta, a.api, a.ascolta, inglese=a.inglese, stampa=True)
    print("finto Companion sulla porta", f.porta, "API", a.api)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass
