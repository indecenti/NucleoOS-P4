#!/usr/bin/env python3
"""arcadia_regia_sim.py - una regia di ARCADIA 32 finta, in UDP, per provare l'app ARCADIA Band (apps/arcband) senza schede.

Parla il protocollo arc_rete di ARCADIA 32 (firmware/lib/arc_rete/RETE.md la') come lo Studio sulla VGA32 in "Band in rete":
  - annunci ogni 0,5 s come capo dell'orologio (CAP_SUONA | CAP_SCHERMO | CAP_GUIDA | CAP_PSRAM, nome "STUDIO");
  - risponde alle DOMANDE dell'orologio (t1, t2, t3 come Sessione::ricevi);
  - linea del tempo e trasporto (la partenza cade sulla battuta, come avviaTrasporto);
  - EV_STATO 4 volte al secondo (28 byte: suona, ordine, riga, pattern, bpm, cpu, tracce, ram, muti, altrove, 15 livelli)
    e insieme EV_MIXER (ordine, solo, volume generale, clip[14], volumi[14]); EV_VOLUMI quando cambiano e ogni 2 s;
  - un brano finto con l'ordine delle scene (scena -> pattern) e le clip per traccia come lo Studio (lanciaClip/fermaClip);
  - esegue e stampa i telecomandi (EV_TELECOMANDO: suona/ferma, bpm +-5, muto, scena, clip, volume, pad, tracce) e la nomina;
  - pubblica i comandi remoti (EV_CATALOGO, un comando ogni 60 ms, il giro ogni 3 s) dello Studio (gli 8 di
    ui_dispositivi.cpp) e, con --nodi, del Cardputer (volume, muto, vocoder...), ed esegue le EV_REGOLA;
  - manda il quadro della band ogni secondo (EV_QUADRO) e le risorse (EV_RISORSE: motori e kit);
  - su EV_GENERA (pagina CREA) "crea" un brano nuovo: altre scene, altro tempo secondo il genere.
I numeri del protocollo vengono da apps/arcband/protocollo.json (copia di quello generato da ARCADIA 32).
Il GRUPPO 0 e' quello della band vera: la regia finta di serie usa il 9 e rifiuta lo 0 senza --gruppo-vero (sulla rete di
casa il ponte ESP-NOW <-> UDP porterebbe i suoi pacchetti dentro la band vera).
  - con --nodi aggiunge due schede finte (un Cardputer che puo' guidare e un Audio Kit che suona) per la pagina Band.
Solo libreria standard. Ctrl+C per smettere.

Con il P4 sulla rete di casa (la stessa porta 8770 da entrambe le parti, broadcast), nel gruppo 9 (sul P4: RETE > Gruppo 9):
    python tools/arcadia_regia_sim.py --verso 192.168.0.255:8770
Sullo stesso PC dell'app di prova (apps/arcband/test): porte diverse, niente broadcast:
    python tools/arcadia_regia_sim.py --porta 8771 --verso 127.0.0.1:8770
"""
import argparse
import json
import math
import os
import random
import socket
import struct
import sys
import threading
import time

# i numeri del protocollo: dalla copia di protocollo.json di ARCADIA 32 (apps/arcband/art/gen_protocollo.py la aggiorna)
_P = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "apps", "arcband", "protocollo.json"), encoding="utf-8"))
for _sez in ("messaggi", "capacita", "eventi_band", "telecomandi", "comandi_remoti", "risorse", "qualita_uscita"):
    globals().update(_P[_sez])
PORTA = _P["porta_udp"]
MICRO = 1_000_000
VERSIONE = _P["versione"]
TC_NOMI = {v: k[3:] for k, v in _P["telecomandi"].items()}
C_VOLUME, C_TEMPO, C_SWING, C_FILTRO, C_ECO, C_PAD, C_SUONA, C_METRO = range(1, 9)   # gli id dello Studio (ui_dispositivi.cpp)
RU_REGIA, RU_MASTER, RU_TEMPO, RU_PONTE, RU_CALCOLO = 1, 2, 4, 8, 16                  # band.h: ruoli nel quadro
GENERI = ["house", "techno", "trance", "synthwave", "chiptune", "hip hop", "lo-fi", "ballata"]
MARGINE_AVVIO_US = 150_000


def div_giu(a, b):
    return a // b                      # Python arrotonda gia' verso il basso


def prossima_battuta(b, quanto, margine):
    x = b + margine
    if quanto <= 0:
        return x
    q = quanto * MICRO
    return (div_giu(x - 1, q) + 1) * q


def capacita_testo(c):
    parole = [n for bit, n in ((CAP_SUONA, "suona"), (CAP_COMANDA, "comanda"), (CAP_SCHERMO, "schermo"),
                               (CAP_GUIDA, "guida"), (CAP_CALCOLA, "calcola"), (CAP_PSRAM, "psram")) if c & bit]
    return "+".join(parole) or "-"


class Nodo:
    """Una scheda della sessione simulata (la regia, o una finta che si annuncia e pubblica i suoi comandi)."""
    def __init__(self, id_, nome, cap):
        self.id, self.nome, self.cap, self.seq = id_, nome, cap, 0
        self.comandi = []                              # [id, tipo, voci, valore, massimo, nome]
        self.idx_cat, self.prossimo_cat = 0, 0


class Regia:
    def __init__(self, porta=PORTA, verso=None, gruppo=0, tracce=8, scene=12, bpm=120, nodi_finti=False, quieto=False,
                 su_registro=None):
        self.gruppo = gruppo
        self.quieto = quieto
        self.su_registro = su_registro                  # funzione(tipo, dict): le prove raccolgono qui quello che succede
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.sock.bind(("0.0.0.0", porta))
        self.sock.settimeout(0.005)
        self.verso = verso or ("255.255.255.255", PORTA)
        self.t0 = time.perf_counter_ns() // 1000       # perf_counter: lo stesso orologio dell'host di prova (QPC / CLOCK_MONOTONIC)
        self.studio = Nodo(0x1000_0001, "STUDIO", CAP_SUONA | CAP_SCHERMO | CAP_GUIDA | CAP_PSRAM)
        self.finti = [Nodo(0x1000_0005, "CARDPUTER", CAP_COMANDA | CAP_SCHERMO | CAP_GUIDA),
                      Nodo(0x1000_0009, "AUDIOKIT", CAP_SUONA | CAP_GUIDA | CAP_PSRAM)] if nodi_finti else []
        self.nostri = {n.id: n for n in [self.studio] + self.finti}
        self.studio.comandi = [[C_VOLUME, CM_MANOPOLA, 0, 56, 64, "Volume"], [C_TEMPO, CM_MANOPOLA, 0, bpm, 250, "Tempo"],
                               [C_SWING, CM_SCELTA, 4, 0, 3, "Swing"], [C_FILTRO, CM_MANOPOLA, 0, 100, 200, "Filtro"],
                               [C_ECO, CM_MANOPOLA, 0, 0, 100, "Eco"], [C_PAD, CM_INTERRUTTORE, 0, 0, 1, "Pad vivo"],
                               [C_SUONA, CM_INTERRUTTORE, 0, 0, 1, "Suona"], [C_METRO, CM_INTERRUTTORE, 0, 0, 1, "Metro"]]
        if self.finti:
            self.finti[0].comandi = [[1, CM_MANOPOLA, 0, 3, 4, "Vol. CARD"], [2, CM_INTERRUTTORE, 0, 0, 1, "Muto CARD"],
                                     [3, CM_INTERRUTTORE, 0, 0, 1, "Vocoder"], [4, CM_SCELTA, 2, 1, 1, "Portante"],
                                     [5, CM_MANOPOLA, 0, 80, 100, "Voce"]]
        self.regolazioni = []                          # (nodo, id, valore) ricevuti
        self.generati = []                             # i ParamGenera ricevuti (pagina CREA)
        self.prossimo_quadro = self.prossime_risorse = 0
        self.storia_cpu = 30
        self.risorse = [(1, RS_MOTORE, 12, "FM 4 op"), (2, RS_MOTORE, 8, "Wavetable"), (3, RS_MOTORE, 3, "Rumore"),
                        (10, RS_KIT, 0, "808"), (11, RS_KIT, 0, "Acustico")]
        # sessione: la regia e' il capo, l'ora di rete e' la sua
        self.linea = dict(gen=1, autore=self.studio.id, milli_bpm=bpm * 1000, battito_rif=0, tempo_rif=self.ora())
        self.tr = dict(gen=1, autore=self.studio.id, suona=0, battito=0)
        self.nom = dict(gen=0, autore=0, capo=0, uscita=0, modo=0)
        # lo Studio
        self.tracce, self.scene, self.bpm = tracce, scene, bpm
        self.suona, self.ord, self.muti, self.altrove = False, 0, 0, (0b11 << 5) if nodi_finti else 0
        self.riga0 = 0                                  # battito (milionesimi) in cui e' partita la scena corrente
        self.pad = 0
        self.ordine = [0, 1, 2, 1, 3, 4, 2, 5, 6, 7, 8, 9, 3, 10, 11, 0][:scene] + list(range(scene - 16)) if scene > 16 else \
            [0, 1, 2, 1, 3, 4, 2, 5, 6, 7, 8, 9, 3, 10, 11, 0][:scene]
        self.clip = [-1] * 16                          # -1 segue l'ordine, -2 ferma, >= 0 pattern lanciato
        self.vol = [48, 52, 44, 56, 40, 50, 46, 54, 50, 50, 50, 50, 50, 50, 50, 50]
        self.vol_gen = 56
        self.vol_cambiati = True
        self.prossimi_volumi = 0
        self.altri = {}                                 # id -> dict(nome, cap, sincro, ip, visto)
        self.visti = set()
        self.stat = dict(domande=0, telecomandi=0, stati=0)
        self.prossimo_annuncio = self.prossimo_stato = 0
        self.fermo = threading.Event()

    # ---- tempo e linea
    def ora(self):
        return time.perf_counter_ns() // 1000 - getattr(self, "t0", 0)

    def battito(self, t=None):
        t = self.ora() if t is None else t
        l = self.linea
        return l["battito_rif"] + div_giu((t - l["tempo_rif"]) * l["milli_bpm"], 60000)

    def imposta_bpm(self, bpm):
        bpm = max(40, min(250, bpm))
        b = self.battito()
        self.bpm = bpm
        self.linea = dict(gen=self.linea["gen"] + 1, autore=self.studio.id, milli_bpm=bpm * 1000, battito_rif=b, tempo_rif=self.ora())
        self.manda_linea()

    # ---- pacchetti
    def log(self, *a):
        if not self.quieto:
            print(time.strftime("%H:%M:%S"), *a, flush=True)

    def registra(self, tipo, **k):
        if self.su_registro:
            self.su_registro(tipo, k)

    def invia(self, nodo, tipo, corpo=b"", a=None):
        nodo.seq = (nodo.seq + 1) & 0xFFFF
        testa = struct.pack("<2sBBBBIH", b"AR", VERSIONE, tipo, self.gruppo, 1, nodo.id, nodo.seq)
        self.sock.sendto(testa + corpo, a or self.verso)

    @staticmethod
    def p_linea(l):
        return struct.pack("<IIIqq", l["gen"], l["autore"], l["milli_bpm"], l["battito_rif"], l["tempo_rif"])

    @staticmethod
    def p_tr(t):
        return struct.pack("<IIBq", t["gen"], t["autore"], t["suona"], t["battito"])

    @staticmethod
    def p_nom(n):
        return struct.pack("<IIIIB", n["gen"], n["autore"], n["capo"], n["uscita"], n["modo"])

    def annuncia(self):
        vita = self.ora() // 1000
        for n in [self.studio] + self.finti:
            nome = n.nome.encode()[:15].ljust(16, b"\0")
            capo = self.capo_attuale()
            corpo = nome + struct.pack("<BII", n.cap, max(0, vita - (0 if n is self.studio else 1000)), capo)
            corpo += self.p_linea(self.linea) + self.p_tr(self.tr) + self.p_nom(self.nom)
            self.invia(n, M_ANNUNCIO, corpo)

    def capo_attuale(self):
        c = self.nom["capo"]
        return c if c in self.nostri and self.nostri[c].cap & CAP_GUIDA else self.studio.id

    def manda_linea(self):
        for _ in range(2):
            self.invia(self.studio, M_LINEA, self.p_linea(self.linea))

    def manda_tr(self):
        for _ in range(2):
            self.invia(self.studio, M_TRASPORTO, self.p_tr(self.tr))

    def manda_evento(self, tipo, dati, a=0, battito=-1, copie=1, nodo=None):
        nodo = nodo or self.studio
        corpo = struct.pack("<IBqB", a, tipo, battito, len(dati)) + dati
        nodo.seq = (nodo.seq + 1) & 0xFFFF
        s = nodo.seq
        for _ in range(copie):
            nodo.seq = s - 1
            self.invia(nodo, M_EVENTO, corpo)

    def comandi_rinfresca(self):                       # i valori dei comandi dello Studio dal suo stato
        v = {C_VOLUME: self.vol_gen, C_TEMPO: self.bpm, C_SUONA: int(self.suona), C_PAD: int(self.pad != 0)}
        for c in self.studio.comandi:
            if c[0] in v:
                c[3] = v[c[0]]

    def catalogo(self, t):                             # come Band::passoCatalogo: un comando per evento
        for n in [self.studio] + self.finti:
            if not n.comandi or t < n.prossimo_cat:
                continue
            if n.idx_cat >= len(n.comandi):
                n.idx_cat = 0
            c = n.comandi[n.idx_cat]
            d = bytes([n.idx_cat, len(n.comandi)]) + struct.pack("<BBBBHH14s", c[0], c[1], 0, c[2], c[3], c[4], c[5].encode()[:13])
            self.manda_evento(EV_CATALOGO, d, nodo=n)
            n.idx_cat += 1
            n.prossimo_cat = t + (3_000_000 if n.idx_cat >= len(n.comandi) else 60_000)

    def manda_quadro(self):                            # come Band::mandaQuadro: fino a 2 SchedaBand (14 byte) per evento
        self.storia_cpu = max(5, min(95, self.storia_cpu + random.randint(-6, 6)))
        mie = 0xFFFF & ~self.altrove
        schede = [(self.studio.id, mie & ((1 << self.tracce) - 1), self.storia_cpu, QU_JACK_8BIT, 208, random.randint(-3, 3),
                   RU_REGIA | RU_TEMPO | (RU_MASTER if not self.nom["uscita"] else 0))]
        if self.finti:
            schede.append((self.finti[0].id, 0, 12, QU_ALTOPARLANTE, 180, random.randint(-15, 15), 0))
            schede.append((self.finti[1].id, self.altrove, 41 + random.randint(-5, 5), QU_JACK_16BIT, 3900, random.randint(-60, 60),
                           RU_CALCOLO | (RU_MASTER if self.nom["uscita"] == self.finti[1].id else 0)))
        for i in range(0, len(schede), 2):
            d = bytes([i, len(schede)]) + b"".join(struct.pack("<IHBBHhBB", *x, 0) for x in schede[i:i + 2])
            self.manda_evento(EV_QUADRO, d)

    def genera(self, d, da):                           # EV_GENERA: suono::ParamGenera da 12 byte
        seme, genere, umore, energia, bpm, tonica, durata, versione = struct.unpack("<IBBBBBBH", d[:12])
        fasce = [(120, 128), (126, 140), (132, 140), (84, 118), (120, 150), (80, 96), (70, 90), (60, 80)]
        lo, hi = fasce[genere % 8]
        self.generati.append(dict(seme=seme, genere=genere, umore=umore, energia=energia, versione=versione))
        self.registra("genera", seme=seme, genere=genere, umore=umore, energia=energia, versione=versione)   # prima di cambiare
        r = random.Random(seme)
        self.scene = r.randint(6, 16)
        self.ordine = [r.randint(0, 11) for _ in range(self.scene)]
        self.ord, self.riga0, self.clip = 0, self.battito(), [-1] * 16
        self.imposta_bpm(bpm or r.randint(lo, hi))
        chi = self.altri.get(da, {}).get("nome", hex(da))
        self.log(f"GENERA da {chi}: {GENERI[genere % 8]}, umore {umore}, energia {energia}, seme {seme}, versione {versione} "
                 f"-> {self.scene} scene, {self.bpm} bpm")

    def regola(self, nodo, id_, v, da):
        c = next((c for c in nodo.comandi if c[0] == id_), None)
        if not c:
            return
        c[3] = v
        if nodo is self.studio:                        # come ui::regolaStudio
            if id_ == C_VOLUME:
                self.vol_gen, self.vol_cambiati = min(64, v), True
            elif id_ == C_TEMPO:
                self.imposta_bpm(v)
            elif id_ == C_SUONA and bool(v) != self.suona:
                self.telecomando(da, TC_SUONA_FERMA, 0)
        nodo.idx_cat, nodo.prossimo_cat = nodo.comandi.index(c), 0   # si ripubblica subito il valore nuovo
        chi = self.altri.get(da, {}).get("nome", hex(da))
        self.log(f"REGOLA da {chi}: {nodo.nome} \"{c[5]}\" -> {v}")
        self.regolazioni.append((nodo.id, id_, v))
        self.registra("regola", nodo=nodo.id, id=id_, valore=v)

    def manda_stato(self):
        b = self.battito()
        if self.suona:
            righe = max(0, (b - self.riga0) * 4 // MICRO)          # 4 righe per battito
            riga, pat = righe % 64, self.ord % 8
        else:
            riga, pat = 0, self.ord % 8
        cpu = 34 + int(10 * math.sin(time.time() / 3)) + (12 if self.suona else 0)
        liv = []
        for t in range(15):
            if not self.suona or t >= self.tracce or (self.muti >> t) & 1:
                liv.append(0)
                continue
            fase = (b / MICRO) * (1 + t % 3) + t * 0.37
            if self.clip[t] == -2:
                liv.append(0)
                continue
            lv = (150 + 100 * math.sin(fase * math.pi) * math.exp(-((b / MICRO) % 1) * 2)) * self.vol[t] / 64 * self.vol_gen / 64
            liv.append(max(0, min(255, int(lv))))
        pat = self.ordine[self.ord] if self.ord < len(self.ordine) else 0
        d = struct.pack("<BBBBBBBHHH", 1 if self.suona else 0, self.ord, riga, pat, self.bpm, max(0, min(100, cpu)),
                        self.tracce, 208, self.muti, self.altrove) + bytes(liv)
        assert len(d) == 28
        self.manda_evento(EV_STATO, d)
        x = struct.pack("<BBB", self.ord, 0, self.vol_gen) + struct.pack("<14b", *self.clip[:14]) + bytes(self.vol[:14])
        assert len(x) == 31
        self.manda_evento(EV_MIXER, x)
        self.stat["stati"] += 1

    # ---- telecomandi dal P4 (come Band::evento in regia)
    def telecomando(self, da, cosa, v):
        self.stat["telecomandi"] += 1
        chi = self.altri.get(da, {}).get("nome", hex(da))
        nome = TC_NOMI.get(cosa, str(cosa))
        dettaglio = ""
        if cosa == TC_SUONA_FERMA:
            if self.suona:
                self.suona = False
                self.tr = dict(gen=self.tr["gen"] + 1, autore=self.studio.id, suona=0, battito=self.battito())
            else:
                margine = MARGINE_AVVIO_US * self.linea["milli_bpm"] // 60000
                partenza = prossima_battuta(self.battito(), 4, margine)
                self.suona, self.riga0 = True, partenza
                self.tr = dict(gen=self.tr["gen"] + 1, autore=self.studio.id, suona=1, battito=partenza)
            self.manda_tr()
            dettaglio = "-> suona" if self.suona else "-> fermo"
        elif cosa in (TC_BPM_PIU, TC_BPM_MENO):
            self.imposta_bpm(self.bpm + (5 if cosa == TC_BPM_PIU else -5))
            dettaglio = f"-> {self.bpm} bpm"
        elif cosa == TC_MUTA:
            if v < 16:
                self.muti ^= 1 << v
            dettaglio = f"traccia {v + 1} -> {'muta' if (self.muti >> v) & 1 else 'suona'} (muti {self.muti:#06x})"
        elif cosa == TC_SCENA:
            if v < self.scene:
                self.ord, self.riga0 = v, self.battito()
                self.clip = [-1] * 16                  # la scena intera: ogni traccia torna a seguire l'ordine
                dettaglio = f"-> scena {v + 1}"
            else:
                dettaglio = f"scena {v + 1} non c'e' (il brano ne ha {self.scene})"
        elif cosa == TC_CLIP:
            t, pt = v & 0xFF, v >> 8
            if t < 16:
                self.clip[t] = -2 if pt == 255 else pt
            dettaglio = f"traccia {t + 1} -> " + ("ferma" if pt == 255 else f"pattern {pt}")
        elif cosa == TC_VOLUME:
            t, vol = v & 0xFF, min(64, v >> 8)
            if t == 255:
                self.vol_gen = vol
            elif t < 16:
                self.vol[t] = vol
            self.vol_cambiati = True
            dettaglio = ("generale" if t == 255 else f"traccia {t + 1}") + f" -> {vol}"
        elif cosa == TC_PAD:
            self.pad = v
            dettaglio = "spento" if not v else f"filtro {(v & 0xFF) - 128:+d}  eco {(v >> 8) * 100 // 255}%"
        elif cosa == TC_TRACCE:
            dettaglio = f"tracce {v:#06x}"
        self.log(f"TELECOMANDO da {chi}: {nome} {v} {dettaglio}")
        self.registra("telecomando", da=da, cosa=cosa, valore=v, nome=nome)

    # ---- ricezione
    def ricevi(self, p, ind, arrivo):
        if len(p) < 12 or p[:2] != b"AR" or p[2] != VERSIONE:
            return
        tipo, gruppo, flag, da, seq = struct.unpack_from("<BBBIH", p, 3)
        if gruppo != self.gruppo or da in self.nostri or not da:
            return
        a = self.altri.setdefault(da, dict(nome="?", cap=0, sincro=0, ip=ind, visto=0, annunci=0))
        a["ip"], a["visto"] = ind, time.monotonic()
        sincro = flag & 1
        if sincro and not a["sincro"]:
            self.log(f"{a['nome']} ({da:#010x}) si e' agganciato all'orologio")
            self.registra("agganciato", da=da)
        a["sincro"] = sincro
        corpo = p[12:]
        if tipo == M_ANNUNCIO and len(corpo) >= 87:
            nome = corpo[:16].split(b"\0")[0].decode(errors="replace")
            cap, vita, capo = struct.unpack_from("<BII", corpo, 16)
            nuovo = a["annunci"] == 0
            a.update(nome=nome, cap=cap, annunci=a["annunci"] + 1)
            if nuovo:
                self.log(f"nuovo nodo {nome} ({da:#010x}) da {ind[0]}:{ind[1]}, capacita' {capacita_testo(cap)}, segue il capo {capo:#010x}")
                self.registra("nodo", da=da, nome=nome, cap=cap)
            n = struct.unpack_from("<IIIIB", corpo, 70)
            self.adotta_nomina(dict(gen=n[0], autore=n[1], capo=n[2], uscita=n[3], modo=n[4]), da)
        elif tipo == M_DOMANDA and len(corpo) >= 8:
            (t1,) = struct.unpack_from("<q", corpo)
            t2, t3 = arrivo, self.ora()
            capo = self.nostri.get(self.capo_attuale(), self.studio)
            # in coda l'id di chi ha chiesto: chi sente la risposta di un altro (ponte, ESP-NOW) la scarta
            self.invia(capo, M_RISPOSTA, struct.pack("<qqqI", t1, t2, t3, da), a=ind)
            self.stat["domande"] += 1
        elif tipo == M_NOMINA and len(corpo) >= 17:
            n = struct.unpack_from("<IIIIB", corpo)
            self.adotta_nomina(dict(gen=n[0], autore=n[1], capo=n[2], uscita=n[3], modo=n[4]), da)
        elif tipo == M_EVENTO and len(corpo) >= 14:
            a_chi, ev, battito, n = struct.unpack_from("<IBqB", corpo)
            dati = corpo[14:14 + n]
            if a_chi and a_chi not in self.nostri:
                return
            if (da, seq) in self.visti:                 # le copie dello stesso evento
                return
            self.visti.add((da, seq))
            if len(self.visti) > 512:
                self.visti = set(list(self.visti)[-256:])
            if ev == EV_TELECOMANDO and n >= 3:
                cosa, v = dati[0], struct.unpack_from("<H", dati, 1)[0]
                self.telecomando(da, cosa, v)
            elif ev == EV_GENERA and n >= 12:
                self.genera(dati, da)
            elif ev == EV_REGOLA and n >= 3:
                self.regola(self.nostri.get(a_chi, self.studio), dati[0], struct.unpack_from("<H", dati, 1)[0], da)
            elif ev == EV_TASTO and n >= 4:
                self.log(f"TASTO da {a['nome']}: {struct.unpack_from('<hBB', dati)}")
        elif tipo == M_ADDIO:
            if a["annunci"]:                            # arriva due volte
                self.log(f"{a['nome']} ({da:#010x}) saluta")
                self.registra("addio", da=da)
            a["annunci"] = 0

    def adotta_nomina(self, n, da):
        if n["gen"] > self.nom["gen"] or (n["gen"] == self.nom["gen"] and n["gen"] and n["autore"] < self.nom["autore"]):
            self.nom = n
            nomi = {self.studio.id: "STUDIO", **{x.id: x.nome for x in self.finti}, **{k: v["nome"] for k, v in self.altri.items()}}
            capo = nomi.get(n["capo"], f"{n['capo']:#010x}") if n["capo"] else "automatico"
            uscita = nomi.get(n["uscita"], f"{n['uscita']:#010x}") if n["uscita"] else "nessuna"
            modo = "una sola uscita" if n["modo"] else "ogni scheda le sue tracce"
            self.log(f"NOMINA (gen {n['gen']}, da {nomi.get(da, hex(da))}): orologio {capo}, uscita {uscita}, modo {modo}")
            self.registra("nomina", **n)

    # ---- ciclo
    def passo(self):
        t = self.ora()
        if t >= self.prossimo_annuncio:
            self.annuncia()
            self.prossimo_annuncio = t + 500_000 + random.randint(0, 50_000)
        if t >= self.prossimo_stato:
            self.manda_stato()
            self.prossimo_stato = t + 250_000
        self.comandi_rinfresca()
        self.catalogo(t)
        if t >= self.prossimo_quadro:
            self.prossimo_quadro = t + 1_000_000
            self.manda_quadro()
        if t >= self.prossime_risorse:
            self.prossime_risorse = t + 6_000_000
            for i, (rid, tipo, costo, nome) in enumerate(self.risorse):
                d = bytes([i, len(self.risorse)]) + struct.pack("<HBBH14s", rid, tipo, costo, 0 if tipo == RS_MOTORE else 900, nome.encode()[:13])
                self.manda_evento(EV_RISORSE, d)
        if self.vol_cambiati or t >= self.prossimi_volumi:
            self.manda_evento(EV_VOLUMI, bytes([self.vol_gen] + self.vol), copie=2 if self.vol_cambiati else 1)
            self.vol_cambiati, self.prossimi_volumi = False, t + 2_000_000
        for da, a in list(self.altri.items()):
            if a["annunci"] and time.monotonic() - a["visto"] > 2.5:
                self.log(f"{a['nome']} ({da:#010x}) e' sparito")
                self.registra("perso", da=da)
                a["annunci"] = 0

    def corri(self, durata=None):
        fine = time.monotonic() + durata if durata else None
        self.log(f"regia finta in ascolto sulla porta {self.sock.getsockname()[1]}, manda a {self.verso[0]}:{self.verso[1]}, "
                 f"gruppo {self.gruppo}, {self.tracce} tracce, {self.scene} scene, {self.bpm} bpm")
        while not self.fermo.is_set() and (fine is None or time.monotonic() < fine):
            self.passo()
            try:
                while True:
                    p, ind = self.sock.recvfrom(2048)
                    self.ricevi(p, ind, self.ora())
            except (socket.timeout, BlockingIOError):
                pass
            except ConnectionResetError:                # Windows: ICMP "porta chiusa" di un invio precedente
                pass
        for n in [self.studio] + self.finti:
            for _ in range(2):
                self.invia(n, M_ADDIO)
        self.sock.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--porta", type=int, default=PORTA, help="porta UDP locale (8770)")
    ap.add_argument("--verso", default=f"255.255.255.255:{PORTA}", help="dove vanno i broadcast (IP:porta)")
    ap.add_argument("--gruppo", type=int, default=9, help="gruppo della sessione (di serie 9; lo 0 e' la band vera)")
    ap.add_argument("--gruppo-vero", action="store_true", help="permette il gruppo 0, quello della band vera: solo se sai cosa fai")
    ap.add_argument("--tracce", type=int, default=8)
    ap.add_argument("--scene", type=int, default=12)
    ap.add_argument("--bpm", type=int, default=120)
    ap.add_argument("--nodi", action="store_true", help="anche un Cardputer e un Audio Kit finti")
    ap.add_argument("--suona", action="store_true", help="parte gia' suonando")
    ap.add_argument("--durata", type=float, default=None, help="secondi, poi esce")
    args = ap.parse_args()
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass
    if args.gruppo == 0 and not args.gruppo_vero:
        sys.exit("gruppo 0 = la band vera (il ponte porta questi pacchetti dentro le schede): usa --gruppo 9, "
                 "oppure --gruppo-vero se vuoi davvero entrare nella band vera")
    host, porta = args.verso.rsplit(":", 1)
    r = Regia(args.porta, (host, int(porta)), args.gruppo, args.tracce, args.scene, args.bpm, args.nodi)
    if args.suona:
        r.telecomando(0, TC_SUONA_FERMA, 0)
    try:
        r.corri(args.durata)
    except KeyboardInterrupt:
        r.fermo.set()
    print(f"fine: {r.stat['domande']} domande all'orologio, {r.stat['stati']} EV_STATO mandati, {r.stat['telecomandi']} telecomandi ricevuti")


if __name__ == "__main__":
    main()
