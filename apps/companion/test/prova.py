#!/usr/bin/env python3
"""prova.py - il pannello vero, compilato per il PC, contro il finto Companion. Gira su Linux o in WSL:

    wsl -d Ubuntu-24.04 -- python3 apps/companion/test/prova.py [--foto CARTELLA] [--solo nome,nome]

Compila l'app e le prove di unita' con AddressSanitizer e UBSan, poi lancia gli scenari insieme (ognuno con la sua porta e il
suo processo): una scrittura fuori posto in uno qualsiasi li fa fallire. Con --foto salva anche le schermate in PNG.
"""
import argparse
import base64
import concurrent.futures as cf
import hashlib
import io
import os
import queue
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import traceback

from PIL import Image

QUI = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(QUI)
REPO = os.path.dirname(os.path.dirname(APP))
sys.path.insert(0, QUI)
from companion_finto import Finto, argomenti  # noqa: E402

FOTO = None
LAV = None
processi = []
INGRANAGGIO, PAG_GIU, PAG_SU, RIPROVA, CIFRA = 100, 101, 102, 103, 104
CAMPO, COLLEGA, TROVATO, GRIGLIA, LETTERA = 121, 122, 124, 130, 150
INVIO, ESC, TAB, SPAZIO, DESTRA, SINISTRA, GIU, SU, PGGIU = 0x28, 0x29, 0x2B, 0x2C, 0x4F, 0x50, 0x51, 0x52, 0x4E


def aspetta(c, sec=8, cosa=""):
    t = time.monotonic()
    while time.monotonic() - t < sec:
        v = c()
        if v:
            return v
        time.sleep(0.01)
    raise AssertionError("scaduto: " + (cosa or "condizione"))


class App:
    def __init__(self, nome, indirizzo="", griglia=4, testo=0, lingua="it", mdns="", tieni=None):
        self.nome, self.dir = nome, tieni or tempfile.mkdtemp(dir=LAV)
        if indirizzo and not tieni:
            with open(os.path.join(self.dir, "pannello"), "wb") as f:
                f.write(struct.pack("<I72sBB2s12s", 0x31504E43, indirizzo.encode(), griglia, testo, b"", b"0A1B2C3D"))
        env = dict(os.environ, CMP_LINGUA=lingua, CMP_MDNS=mdns, ASAN_OPTIONS="detect_leaks=0")
        self.p = subprocess.Popen([os.path.join(LAV, "app"), self.dir], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, env=env, bufsize=1)
        processi.append(self.p)
        self.righe, self.risposte, self.err = [], queue.Queue(), []
        threading.Thread(target=self._out, daemon=True).start()
        threading.Thread(target=lambda: self.err.extend(self.p.stderr), daemon=True).start()

    def _out(self):
        for r in self.p.stdout:
            r, t = r.strip(), time.monotonic()
            if r.startswith("app ") and " @" in r:
                r, us = r.rsplit(" @", 1)                 # l'ora dell'app (stesso orologio): a PC carico la lettura arriva tardi
                t = int(us) / 1e6
            self.righe.append((t, r))
            if r.split(" ")[0] in ("pixel", "trova", "foto", "conta"):
                self.risposte.put(r)

    def di(self, *a):
        self.p.stdin.write(" ".join(map(str, a)) + "\n")
        self.p.stdin.flush()

    def chiedi(self, *a):
        self.di(*a)
        return self.risposte.get(timeout=10)

    def visto(self, testo):
        return [t for t, r in self.righe if r.startswith(testo)]

    def dove(self, i):
        _, ok, x, y = self.chiedi("trova", i).split()
        assert ok == "1", f"comando {i} non c'e'"
        return int(x), int(y)

    def pixel(self, i, dx=0, dy=0):
        x, y = self.dove(i)
        return tuple(map(int, self.chiedi("pixel", x + dx, y + dy).split()[1:]))

    def giu(self, i, dito=0):
        self.di("giu", dito, *self.dove(i))

    def su(self, dito=0):
        self.di("su", dito)

    def tocca(self, i):
        self.giu(i)
        time.sleep(0.05)
        self.su()
        self.chiedi("conta")

    def tasto(self, u, mod=0):
        self.di("mod", mod)
        self.di("tasto", u, 1)
        self.di("tasto", u, 0)
        self.di("mod", 0)
        self.chiedi("conta")

    def foto(self, nome):
        if FOTO:
            time.sleep(0.15)
            p = os.path.join(LAV, nome + ".ppm")
            self.chiedi("foto", p)
            Image.open(p).save(os.path.join(FOTO, nome + ".png"))

    def vivo(self, n=1, sec=12):
        aspetta(lambda: len(self.visto("app vivo")) >= n, sec, "collegamento vivo")

    def chiudi(self):
        if self.p.poll() is None:
            try:
                self.di("esci")
            except OSError:
                pass
        rc = self.p.wait(10)
        time.sleep(0.05)
        assert rc == 0 and not self.err, f"l'app e' caduta ({rc}): " + "".join(self.err)[:1500]


def vicino(a, b, d=10):
    if isinstance(b, str):
        b = tuple(int(b[i:i + 2], 16) for i in (1, 3, 5))
    return all(abs(x - y) <= d for x, y in zip(a, b))


def colore_tasto(app, i, c, sec=20, dy=44):
    try:
        aspetta(lambda: app.chiedi("trova", 1 + i).split()[1] == "1" and vicino(app.pixel(1 + i, 0, dy), c), sec)
    except AssertionError:
        raise AssertionError(f"tasto {i}: {app.pixel(1 + i, 0, dy)} invece di {c}; ultime righe {[r for _, r in app.righe if r[:5] != 'pixel' and r[:5] != 'trova'][-8:]}")


# ---- scenari -------------------------------------------------------------------------------------
def base():
    f = Finto(inglese=True)
    a = App("base", f"127.0.0.1:{f.porta}", lingua="en")
    a.vivo()
    colore_tasto(a, 31, "#23262b")
    colore_tasto(a, 0, "#c8201e")
    d = f.connessi[0].dev
    assert d["KEYS_TOTAL"] == "32" and d["KEYS_PER_ROW"] == "8" and d["BITMAPS"] == "119" and d["BITMAP_FORMAT"] == "png", d
    assert f.righe[0].startswith("CLIENT-INFO") and d["DEVICEID"] == "0A1B2C3D"
    a.foto("pannello")
    # un dito, e il tempo dalla pressione alla riga
    t = time.monotonic()
    a.giu(8)
    aspetta(lambda: f.eventi == [(7, True)])
    ms = (time.monotonic() - t) * 1000
    a.su()
    aspetta(lambda: f.eventi == [(7, True), (7, False)])
    # tre dita su tasti diversi, due dita sullo stesso, una che striscia via: un solo giu' e un solo su per tasto
    f.eventi.clear()
    for k, i in enumerate((1, 4, 27)):
        a.giu(i, k)
    aspetta(lambda: len(f.eventi) == 3)
    a.foto("premuti")
    x, y = a.dove(1)
    a.di("giu", 0, x + 90, y)
    a.chiedi("conta")
    a.giu(27, 4)
    a.su(2)
    a.chiedi("conta")
    assert len(f.eventi) == 3, f.eventi
    for k in (0, 1, 4):
        a.su(k)
    aspetta(lambda: len(f.eventi) == 6)
    assert sorted(f.eventi[3:]) == [(0, False), (3, False), (26, False)], f.eventi
    # aggiornamento di un tasto solo: si ridisegna solo quello
    time.sleep(0.4)
    a.chiedi("conta")
    f.connessi[0].tasto(12, testo="ON AIR", fondo="#e01010")
    colore_tasto(a, 12, "#e01010")
    n = int(a.chiedi("conta").split()[1])
    assert n <= 2 * 127 * 127, f"ridisegnati {n} pixel per un tasto"
    # pagina, luce
    f.eventi.clear()
    a.tocca(PAG_SU)
    aspetta(lambda: ("pagina", "1") in f.eventi)
    colore_tasto(a, 3, "#c47a08")
    f.connessi[0].manda("BRIGHTNESS DEVICEID=0A1B2C3D VALUE=40")
    aspetta(lambda: a.visto("luce 40"))
    f.connessi[0].manda("BRIGHTNESS DEVICEID=0A1B2C3D VALUE=0")
    aspetta(lambda: a.visto("luce 10"))
    # PIN
    c = f.connessi[0]
    f.eventi.clear()
    a.giu(4)
    aspetta(lambda: f.eventi == [(3, True)])
    c.manda("LOCKED-STATE DEVICEID=0A1B2C3D LOCKED=true CHARACTER_COUNT=0")
    aspetta(lambda: f.eventi == [(3, True), (3, False)], cosa="il blocco rilascia il tasto tenuto")
    a.su()
    aspetta(lambda: a.chiedi("trova", CIFRA + 5).split()[1] == "1")
    f.eventi.clear()
    a.tocca(CIFRA + 5)
    a.tasto(0x27)
    aspetta(lambda: f.eventi == [("pin", "5"), ("pin", "0")])
    c.manda("LOCKED-STATE DEVICEID=0A1B2C3D LOCKED=1 CHARACTER_COUNT=2")
    a.foto("bloccato")
    c.manda("LOCKED-STATE DEVICEID=0A1B2C3D LOCKED=0 CHARACTER_COUNT=0")
    colore_tasto(a, 3, "#c47a08")
    # cancella tutto
    c.manda("KEYS-CLEAR DEVICEID=0A1B2C3D")
    colore_tasto(a, 3, "#0f1114")
    # uscita in due tempi, con un tasto ancora giu': parte il rilascio, poi il saluto
    f.eventi.clear()
    a.giu(1)
    aspetta(lambda: f.eventi == [(0, True)])
    a.di("indietro")
    a.chiedi("conta")
    assert a.p.poll() is None
    a.foto("uscita")
    a.di("indietro")
    a.p.wait(5)
    aspetta(lambda: f.eventi == [(0, True), (0, False), "quit"])
    a.chiudi()
    return f"pressione consegnata in {ms:.0f} ms"


def vecchio():
    """Companion 4.0 (API 1.8): RGB grezzo, niente CAPS, niente cambio pagina."""
    f = Finto(api="1.8.0")
    a = App("vecchio", f"127.0.0.1:{f.porta}")
    a.vivo()
    t = time.monotonic()
    colore_tasto(a, 31, "#23262b", 15)
    t = time.monotonic() - t
    colore_tasto(a, 0, "#c8201e")
    d = f.connessi[0].dev
    assert d["BITMAPS"] == "96" and "BITMAP_FORMAT" not in d and "SERIAL" not in d and d["PINCODE_LOCK"] == "FULL", d
    assert not a.visto("ws perso"), "messaggi persi"
    assert a.chiedi("trova", PAG_SU).split()[1] == "0"
    a.chiudi()
    return f"pagina intera in RGB grezzo in {t:.1f} s"


def griglie():
    f = Finto()
    for g, (c, r, px) in enumerate([(4, 2, 246), (5, 3, 173), (6, 3, 161), (6, 4, 129), (8, 4, 119), (10, 5, 93)]):
        a = App("g", f"127.0.0.1:{f.porta}", griglia=g)
        a.vivo()
        d = f.connessi[-1].dev
        assert d["KEYS_TOTAL"] == str(c * r) and d["KEYS_PER_ROW"] == str(c), d
        colore_tasto(a, 0, "#c8201e", dy=px * 37 // 100)       # sotto le scritte, qualunque sia la misura del tasto
        colore_tasto(a, c * r - 1, {8: "#23262b", 50: "#000000"}.get(c * r, "#23262b"), dy=px * 37 // 100)
        assert abs(int(d["BITMAPS"]) - px) <= 1, d
        if g in (1, 5):
            a.foto(f"griglia_{c}x{r}")
        a.chiudi()


def solo_testo():
    f = Finto(inglese=True)
    a = App("testo", f"127.0.0.1:{f.porta}", testo=1, lingua="en")
    a.vivo()
    colore_tasto(a, 0, "#c8201e")
    assert f.connessi[0].dev["BITMAPS"] == "0"
    colore_tasto(a, 31, "#23262b")
    a.foto("solo_testo_en")
    f.connessi[0].tasto(5, testo="Città è già\\nlunghissima perché sì incredibilissimamente", fondo="#1d4f9e")
    colore_tasto(a, 5, "#1d4f9e")
    a.foto("solo_testo")
    a.chiudi()


def spezzati():
    """righe tagliate a caso, frame di continuazione, piu' righe insieme, niente a capo"""
    for modo in range(4):
        def scena(c, r, modo=modo):
            if r is None:
                c.pezzi, c.frammenta = (0 if modo == 3 else 900), modo == 1
                if modo == 3:
                    c.a_capo = ""
            return False
        f = Finto(scena=scena)
        a = App("sp", f"127.0.0.1:{f.porta}")
        a.vivo()
        colore_tasto(a, 0, "#c8201e", 15)
        c = f.connessi[0]
        colore_tasto(a, 31, "#23262b", 15)            # la pagina e' arrivata tutta
        if modo == 2:
            c.pezzi = 0
            c.manda("\n".join(f"KEY-STATE DEVICEID=0A1B2C3D KEY={i} COLOR=#10c040 BITMAP=x" for i in range(32)))
        else:
            c.tasto(9, testo="X", fondo="#10c040")
        colore_tasto(a, 9, "#10c040")
        a.chiudi()


def ostile():
    f = Finto()
    a = App("os", f"127.0.0.1:{f.porta}")
    a.vivo()
    colore_tasto(a, 0, "#c8201e")
    c = f.connessi[0]
    random.seed(7)
    k = "KEY-STATE DEVICEID=0A1B2C3D KEY="

    def png(w, h, dati):
        import zlib
        def p(t, d):
            return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
        return base64.b64encode(b"\x89PNG\r\n\x1a\n" + p(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + p(b"IDAT", zlib.compress(dati)) + p(b"IEND", b"")).decode()

    buono = io.BytesIO()
    Image.new("RGB", (119, 119), "#4060ff").save(buono, "PNG")
    buono = base64.b64encode(buono.getvalue()).decode()
    cattive = [
        k + "0 BITMAP=" + "A" * 60000, k + "0 BITMAP=" + "A" * 90000, k + "0 BITMAP=" + "A" * 200000,
        k + "1 COLOR=#c8201e BITMAP=data:image/png;base64,@@@@", k + "1 BITMAP=data:image/png;base64," + buono[:200],
        k + "1 BITMAP=data:image/png;base64," + png(100000, 100000, b"\0" * 1000),
        k + "1 BITMAP=data:image/png;base64," + png(10, 10, b"\0" * 20_000_000),       # bomba: 20 MB in 20 KB
        k + "1 BITMAP=data:image/webp;base64,AAAA", k + "1 BITMAP=data:", k + "1 BITMAP=", k + "50 BITMAP=AAAA", k + "-3", k + "9/9", k + "4294967296",
        k + '2 TEXT="' + "/" * 5000 + '"', k + '2 TEXT="QQ==', k + "2 COLOR=#zzzzzz TEXTCOLOR=rgb(999,1)", k + "2 LOCATION=99999999999/1/1",
        "KEY-STATE", "KEY-STATE DEVICEID=ALTRO KEY=1 COLOR=#ffffff", "BRIGHTNESS DEVICEID=0A1B2C3D VALUE=9999", "PING " + "z" * 5000, "\0\0\0", "=" * 3000,
        "LOCKED-STATE DEVICEID=0A1B2C3D LOCKED=false CHARACTER_COUNT=-1", "BEGIN ApiVersion=0.1", "CAPS " + "X=1 " * 4000, " " * 40000,
    ]
    for r in cattive:
        c.manda(r)
    for _ in range(300):
        c.manda(bytes(random.randrange(256) for _ in range(random.randrange(1, 400))))
    c.manda("")                                       # chiude la riga sporca
    for _ in range(20):
        c.manda(b"KEY-STATE DEVICEID=0A1B2C3D " + b"Q" * 60000)       # 1,2 MB senza un a capo
        time.sleep(0.05)
    c.manda("")
    for i in range(120):                              # raffica sullo stesso tasto: deve vincere l'ultima
        c.manda(k + f"4 COLOR=#{i:02x}0000 BITMAP=data:image/png;base64," + (buono if i == 119 else buono[:400]))
    aspetta(lambda: vicino(a.pixel(5, 0, 44), "#4060ff"), 8, "dopo tutto, l'immagine buona")
    c.tasto(1, testo="OK", fondo="#138a4a")
    colore_tasto(a, 1, "#138a4a")
    f.eventi.clear()
    a.tocca(4)
    aspetta(lambda: f.eventi == [(3, True), (3, False)])
    assert len(f.arrivi) == 1, "il collegamento doveva reggere"
    a.chiudi()


def caduta():
    """server spento all'inizio, attese crescenti, caduta a meta' riga con un tasto premuto, ritorno"""
    f = Finto()
    porta = f.porta
    f.spegni()
    a = App("ca", f"127.0.0.1:{porta}", lingua="en")
    aspetta(lambda: len(a.visto("app apre")) >= 4, 14, "quattro tentativi")
    t = a.visto("app apre")
    passi = [round(t[i + 1] - t[i], 1) for i in range(3)]
    for p, v in zip(passi, (1, 2, 4)):
        assert v * 0.95 <= p <= v * 1.15 + 0.3, passi
    aspetta(lambda: len(a.visto("app pausa")) >= 4)
    a.foto("riprova")
    f = Finto(porta, inglese=True)
    a.tocca(RIPROVA)
    a.vivo(1, 3)
    colore_tasto(a, 0, "#c8201e")
    f.eventi.clear()
    a.giu(6)
    aspetta(lambda: f.eventi == [(5, True)])
    f.connessi[0].manda(b"KEY-STATE DEVICEID=0A1B2C3D KEY=2 BITMAP=AAAA")
    f.stacca()
    aspetta(lambda: len(a.visto("app pausa")) >= 5)
    spento = a.pixel(1, 0, 44)
    aspetta(lambda: max(a.pixel(1, 0, 44)) < 110, 3, "tasti spenti")
    a.foto("caduto")
    f.eventi.clear()
    a.vivo(2, 6)
    colore_tasto(a, 0, "#c8201e")
    a.su()
    time.sleep(0.2)
    assert not f.eventi, f"dopo il ritorno niente pressioni vecchie: {f.eventi} {spento}"
    a.tocca(6)
    aspetta(lambda: f.eventi == [(5, True), (5, False)])
    a.chiudi()
    return f"attese {passi} s"


def silenzio():
    f = Finto()
    a = App("si", f"127.0.0.1:{f.porta}")
    a.vivo()
    t = time.monotonic()
    f.muto = True
    aspetta(lambda: a.visto("app pausa"), 12, "silenzio riconosciuto")
    t = time.monotonic() - t
    f.muto = False
    a.vivo(2, 6)
    a.chiudi()
    return f"silenzio riconosciuto in {t:.1f} s"


def rifiuti():
    casi = [("cifrato", lambda c, r: r and r.startswith("ADD-DEVICE") and (c.manda('ERROR MESSAGE="This Companion requires an encrypted connection. Please update your Satellite client."'), 1), None),
            ("bloccato", lambda c, r: r and (c.manda('ERROR MESSAGE="This satellite is blocked in Companion"'), 1), None),
            ("rifiuto", lambda c, r: r and r.startswith("ADD-DEVICE") and (c.manda('ADD-DEVICE ERROR DEVICEID=0A1B2C3D MESSAGE="%s"' % ("No room %s%n " * 20)), 1), None),
            ("vecchia", None, "BEGIN CompanionVersion=3.0 ApiVersion=1.4.0"), ("altro", None, "HELLO I am a printer\nfoo\nbar\nbaz")]
    for nome, scena, begin in casi:
        f = Finto(scena=scena, begin=begin)
        a = App("ri", f"127.0.0.1:{f.porta}")
        aspetta(lambda: a.visto("app pausa"), 8, nome)
        fisso = nome != "altro"
        assert [r for _, r in a.righe if r.startswith("app pausa")][0] == f"app pausa {30 if fisso else 1}", (nome, a.righe)
        if nome == "cifrato":
            a.foto("cifrato")
        a.chiudi()
    # in attesa del si': il canale resta aperto, quando Companion lo chiude si torna e si entra
    ok = [False]
    f = Finto(scena=lambda c, r: r and r.startswith("ADD-DEVICE") and not ok[0] and (c.manda('ADD-DEVICE ERROR DEVICEID=0A1B2C3D MESSAGE="Waiting for approval in Companion"'), 1))
    a = App("at", f"127.0.0.1:{f.porta}")
    aspetta(lambda: any(r.startswith("PING") for r in f.righe), 6)
    assert not a.visto("app pausa")
    ok[0] = True
    f.stacca()
    a.vivo()
    a.chiudi()


def tastiera():
    """tutto senza toccare lo schermo: scrive l'indirizzo, collega, gira la griglia, preme, cambia pagina, esce"""
    f = Finto()
    a = App("ta", lingua="de")
    time.sleep(0.5)
    a.tasto(INVIO)                                    # indirizzo vuoto: errore, non parte
    assert not a.visto("app apre")
    usage = {**{c: 0x04 + i for i, c in enumerate("abcdefghijklmnopqrstuvwxyz")}, **{c: 0x1E + i for i, c in enumerate("1234567890")}, ".": 0x37}
    for c in f"127.0.0.1:{f.porta}":
        a.tasto(0x37 if c == ":" else usage[c], 2 if c == ":" else 0)
    a.tasto(INVIO)
    a.vivo()
    colore_tasto(a, 0, "#c8201e")
    a.tasto(DESTRA)                                   # il fuoco si vede gia': la tastiera e' in uso
    a.tasto(GIU)
    a.di("tasto", SPAZIO, 1)
    aspetta(lambda: f.eventi == [(9, True)])
    a.di("tasto", SPAZIO, 0)
    aspetta(lambda: f.eventi == [(9, True), (9, False)])
    a.foto("fuoco")
    a.tasto(PGGIU)
    aspetta(lambda: ("pagina", "1") in f.eventi)
    a.tasto(TAB)
    a.tasto(TAB)
    a.tasto(INVIO)                                    # < pagina, > pagina
    aspetta(lambda: f.eventi.count(("pagina", "1")) == 2)
    a.tasto(TAB)
    a.tasto(INVIO)                                    # ingranaggio
    aspetta(lambda: a.chiedi("trova", CAMPO).split()[1] == "1")
    ordine = []
    for u in (TAB, TAB):                              # campo -> salva -> cerca
        a.tasto(u)
    a.tasto(TAB)
    a.tasto(DESTRA)
    a.tasto(INVIO)                                    # una griglia
    a.foto("impostazioni_de")
    a.tasto(ESC)
    aspetta(lambda: a.chiedi("trova", 1).split()[1] == "1")
    a.tasto(ESC)
    time.sleep(0.5)
    a.di("tasto", ESC, 1)                             # si chiude: non rispondera' piu'
    a.p.wait(5)
    a.chiudi()
    # l'indirizzo e l'identita' restano
    b = App("ta2", tieni=a.dir)
    b.vivo()
    assert f.connessi[-1].dev["DEVICEID"] == argomenti([r for r in f.righe if r.startswith("ADD-DEVICE")][0][11:])["DEVICEID"]
    b.chiudi()
    return ordine or None


def primo_avvio():
    """mDNS, tastiera a schermo, scelta della griglia, le cinque lingue"""
    f = Finto()
    m = f"Studio A|studio-a|127.0.0.1|{f.porta}|publicKey=00\nRegia mobile con un nome davvero molto lungo|x|192.168.1.44|16623|\ncattivo|x|999.1.1.1|16623|\n|||\nz|z|1.2.3.4|99999|\n"
    for l in ("en", "es", "fr", "it"):
        a = App("p" + l, lingua=l, mdns=m)
        aspetta(lambda: a.chiedi("trova", TROVATO + 1).split()[1] == "1")
        assert a.chiedi("trova", TROVATO + 2).split()[1] == "0", "voce mDNS cattiva accettata"
        a.foto("impostazioni_" + l)
        if l == "it":
            break
        a.chiudi()
    a.tocca(CAMPO)
    for c in "1.2..3":
        a.tocca(LETTERA + "1234567890qwertyuiopasdfghjkl-zxcvbnm.:\b".index(c))
    a.foto("tastiera_schermo")
    a.tocca(COLLEGA)
    assert not a.visto("app apre")
    a.foto("errore_indirizzo")
    a.tocca(TROVATO)
    a.tocca(GRIGLIA + 1)
    a.tocca(COLLEGA)
    a.vivo()
    assert f.connessi[-1].dev["KEYS_TOTAL"] == "15"
    colore_tasto(a, 14, "#23262b")
    a.tocca(INGRANAGGIO)
    a.tocca(GRIGLIA + 4)
    a.tocca(COLLEGA)
    a.vivo(2)
    aspetta(lambda: f.connessi and f.connessi[-1].dev.get("KEYS_TOTAL") == "32")
    aspetta(lambda: "quit" in f.eventi, cosa="saluto")
    a.chiudi()


def unita():
    d = tempfile.mkdtemp(dir=LAV)
    rnd = random.Random(3)
    im = Image.effect_noise((119, 119), 60).convert("RGB")
    liscia = Image.linear_gradient("L").resize((96, 96)).convert("RGB")
    def salva(n, i, **k):
        i.save(os.path.join(d, n + ".png"), **k)
        atteso = Image.new("RGB", i.size, 0)
        r = i.convert("RGBA")
        px = [tuple(c * p[3] // 255 for c in p[:3]) for p in r.getdata()]
        atteso.putdata(px)
        open(os.path.join(d, n + ".rgb"), "wb").write(atteso.tobytes())
    salva("rumore", im)
    salva("liscia", liscia, optimize=True)
    salva("non_compressa", liscia, compress_level=0)
    salva("tavolozza", liscia.quantize(200))
    salva("tavolozza4", liscia.quantize(4), bits=2)
    salva("grigia", liscia.convert("L"))
    salva("bianconera", liscia.convert("1"))
    rgba = liscia.convert("RGBA")
    rgba.putalpha(Image.radial_gradient("L").resize((96, 96)))
    salva("trasparente", rgba)
    salva("grande", Image.effect_noise((256, 256), 20).convert("RGB"))
    Image.new("RGB", (257, 20)).save(os.path.join(d, "troppo_larga.png"))
    open(os.path.join(d, "finta.png"), "wb").write(bytes(rnd.randrange(256) for _ in range(500)))
    r = subprocess.run([os.path.join(LAV, "unita"), d], capture_output=True, text=True, timeout=120)
    assert r.returncode == 0, r.stdout + r.stderr[:2000]
    return r.stdout.strip()


SCENARI = [base, vecchio, griglie, solo_testo, spezzati, ostile, caduta, silenzio, rifiuti, tastiera, primo_avvio, unita]


def compila(tieni):
    """Un file alla volta; gli oggetti restano in `tieni` e si rifanno solo quando cambia un sorgente."""
    ogg = tieni or os.path.join(LAV, "ogg")
    os.makedirs(ogg, exist_ok=True)
    inc = os.path.join(REPO, "sdk", "include")
    cc = ["gcc", "-std=gnu11", "-O1", "-g1", "-DNV_SIM", "-Wall", "-Wextra", "-I" + inc]
    san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    testate = b"".join(open(os.path.join(d, x), "rb").read() for d in (APP, inc) for x in sorted(os.listdir(d)) if x.endswith(".h"))

    def o(x):
        src = os.path.join(APP, x)
        h = hashlib.sha256(repr(cc + san).encode() + testate + open(src, "rb").read()).hexdigest()[:16]
        out = os.path.join(ogg, f"{os.path.basename(x)}.{h}.o")
        if not os.path.exists(out):
            if subprocess.run(cc + ([] if x == "font.c" else san) + ["-c", src, "-o", out + ".tmp"]).returncode:
                sys.exit("non compila: " + x)
            os.replace(out + ".tmp", out)
        return out
    comuni = [o("sat.c"), o("img.c")]
    for nome, altri in (("app", ("main.c", "disegno.c", "font.c", "test/host.c")), ("unita", ("test/unita.c",))):
        if subprocess.run(["gcc"] + san + comuni + [o(x) for x in altri] + ["-o", os.path.join(LAV, nome), "-lpthread", "-lm"]).returncode:
            sys.exit("non si collega: " + nome)


def main():
    global FOTO, LAV
    p = argparse.ArgumentParser()
    p.add_argument("--foto")
    p.add_argument("--solo", help="nomi separati da virgola; 'niente' compila soltanto")
    p.add_argument("--oggetti", help="cartella dove tenere gli oggetti compilati fra un giro e l'altro")
    a = p.parse_args()
    LAV = tempfile.mkdtemp(prefix="pannello_")
    if a.foto:
        FOTO = os.path.abspath(a.foto)
        os.makedirs(FOTO, exist_ok=True)
    male = 0
    try:
        compila(a.oggetti)
        scelti = [s for s in SCENARI if not a.solo or s.__name__ in a.solo.split(",")]
        male = 0
        t0 = time.monotonic()
        with cf.ThreadPoolExecutor(2) as ex:
            fut = {ex.submit(s): s.__name__ for s in scelti}
            for x in cf.as_completed(fut):
                try:
                    r = x.result()
                    print(f"ok      {fut[x]}" + (f": {r}" if r else ""), flush=True)
                except Exception:
                    male += 1
                    print(f"FALLITO {fut[x]}\n{traceback.format_exc()}", flush=True)
        print(f"{len(scelti) - male}/{len(scelti)} scenari passati in {time.monotonic() - t0:.0f} s")
        sys.stdout.flush()
    finally:
        for x in processi:
            if x.poll() is None:
                x.kill()
        shutil.rmtree(LAV, ignore_errors=True)
    sys.exit(1 if male else 0)


if __name__ == "__main__":
    main()
