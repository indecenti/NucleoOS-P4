#!/usr/bin/env python3
"""prova.py - ARCADIA Band sul PC contro la regia finta, in UDP vero, e controlla cosa succede.

    python apps/arcband/test/prova.py [--out CARTELLA] [--scatti]

1. compila l'app vera (main.c + rete.c, -DNV_SIM) con test/host.c (gcc: MinGW su Windows, gcc su Linux);
2. avvia nello stesso processo la regia finta (tools/arcadia_regia_sim.py) su 127.0.0.1:8773, con un Cardputer e un
   Audio Kit finti, e l'app su 8772 (i broadcast vanno all'altra porta). Non la 8770: se in casa c'e' una band vera
   in rete, il banco la sentirebbe e la prova si mescolerebbe con lei;
3. un copione di tocchi e tasti nelle quattro viste: suona, tempo +/-, muto (attivatore e tasto), scena 5, clip lanciata,
   clip sconosciuta, stop di una traccia, fader di traccia e generale, pad trascinato e lasciato, TIENI, orologio al
   Cardputer, uscita all'Audio Kit, una sola uscita, e nei DEVICE una manopola, un interruttore e una scelta dello
   Studio e un interruttore del Cardputer (EV_CATALOGO / EV_REGOLA);
4. controlla: il P4 si annuncia (nome P4, comanda+schermo) e si aggancia all'orologio; ogni telecomando arriva una
   volta con il valore giusto; la nomina arriva con capo, uscita e modo scelti; l'app vede lo stato della regia
   (suona, bpm, muti, scena) e la sua ora di rete sta entro 3 ms da quella della regia, anche dopo il cambio di capo.
Le foto dello schermo (PNG) restano nella cartella di uscita; con --scatti la foto per lo store va in shots/1.jpg.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(APP))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import arcadia_regia_sim as sim  # noqa: E402

# il copione: (inizio ms, fine ms, cosa). cosa = "@nome" (arcband_trova in main.c), "@nome>dx,dy" (trascinato da li')
# o "x,y>x,y" (trascinamento)
TOCCHI = [
    (3000, 3080, "@play"),
    (3600, 3680, "@bpm+"),
    (4100, 4180, "@bpm+"),
    (4600, 4680, "@bpm-"),
    (5200, 5280, "@attiva:3"),               # SESSION: attivatore della traccia 3 (muto)
    (5800, 5880, "@scena:5"),                # lancia la scena 5: la regia suona il suo pattern, l'app lo impara
    (6600, 6680, "@clip:2:5"),               # la clip della scena 5 sulla traccia 2
    (6900, 6980, "@clip:2:3"),               # scena 3 mai suonata: clip sconosciuta, non deve partire niente
    (7200, 7280, "@stop:4"),                 # ferma la traccia 4
    (8400, 9400, "@fader:1>0,100"),          # MIXER (tasto M a 7800): fader della traccia 1 giu'
    (9800, 10600, "@fader:M>0,60"),          # il generale giu'
    (11200, 11280, "@vista:3"),              # MAGIA
    (11500, 12700, "40,520>700,300"),        # il pad: giu', trascinato, lasciato (si spegne)
    (13200, 13280, "@tieni"),
    (13600, 14400, "500,330>560,350"),       # con TIENI resta acceso
    (15500, 15580, "@orologio:CARDPUTER"),   # RETE (tasto R a 15000)
    (16100, 16180, "@uscita:AUDIOKIT"),
    (16700, 16780, "@modo:1"),
    (17500, 18300, "@cmd:STUDIO:Eco>0,-100"),     # DEVICE (tasto D a 17000): la manopola Eco dello Studio su
    (18600, 18680, "@cmd:STUDIO:Metro"),          # interruttore
    (19000, 19080, "@cmd:CARDPUTER:Vocoder"),     # un comando del Cardputer
    (19400, 19480, "@cmd:STUDIO:Swing"),          # scelta: la voce dopo
    (20900, 20980, "@genere:2"),                  # CREA (tasto C a 20400): trance
    (21300, 21380, "@umore:1"),                   # scuro
    (21700, 21780, "@energia:3"),                 # massima
    (22200, 22280, "@crea"),                      # CREA BRANO: EV_GENERA alla regia
    (23000, 23080, "@variante"),                  # stessi parametri, seme nuovo
]
TASTI = [(7800, 0x10), (10750, 0x21), (10900, 0x2E), (15000, 0x15), (17000, 0x07), (20400, 0x06), (23600, 0x16)]   # M 4 + R D C S
FOTO = [2500, 7500, 10700, 14600, 16900, 19800, 22600, 24000]
DURATA = 24500


def senza_ripetute(xs):
    """i valori finali (pad, volume, comandi remoti) si rimandano di proposito dopo 0,6/1,5/3 s: uguali consecutivi = uno"""
    out = []
    for x in xs:
        if not out or out[-1] != x:
            out.append(x)
    return out


def compila(out):
    exe = os.path.join(out, "arcband_host" + (".exe" if os.name == "nt" else ""))
    libs = ["-lws2_32", "-lwinmm"] if os.name == "nt" else []
    cmd = ["gcc", "-O1", "-std=gnu11", "-DNV_SIM", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror",
           "-I", os.path.join(ROOT, "sdk", "include"), "-o", exe,
           os.path.join(APP, "main.c"), os.path.join(APP, "rete.c"), os.path.join(HERE, "host.c")] + libs + ["-lm"]
    if os.environ.get("ARC_MOTORE"):
        # anche il motore (motore/am.cpp + arc_suono, arc_band, arc_rete di ARCADIA 32): la regia finta non parla la Band,
        # quindi il nodo "P4 SUONO" aspetta la regia; si prova che la colla di main.c regga (presa condivisa, registro)
        lib = os.path.join(os.environ.get("ARCADIA32") or os.path.join(os.path.expanduser("~"), "Documents", "arcadia32"), "firmware", "lib")
        cxx = [os.path.join(APP, "motore", "am.cpp"), os.path.join(lib, "arc_band", "band.cpp"), os.path.join(lib, "arc_rete", "arc_rete.cpp")]
        cxx += sorted(os.path.join(lib, "arc_suono", f) for f in os.listdir(os.path.join(lib, "arc_suono"))
                      if f.startswith("suono_") and f.endswith(".cpp") and f != "suono_dac.cpp")
        objs = []
        for f in [os.path.join(APP, "main.c"), os.path.join(APP, "rete.c"), os.path.join(HERE, "host.c")]:
            o = os.path.join(out, os.path.basename(f) + ".o")
            subprocess.run(cmd[:cmd.index("-o")] + ["-DARC_MOTORE", "-I", APP, "-c", f, "-o", o], check=True)
            objs.append(o)
        for f in cxx:
            o = os.path.join(out, os.path.basename(f) + ".o")
            subprocess.run(["g++", "-O2", "-std=gnu++17", "-w", "-DSUONO_SENZA_RESID", "-I", os.path.join(lib, "arc_rete"),
                            "-I", os.path.join(lib, "arc_suono"), "-I", os.path.join(lib, "arc_band"), "-c", f, "-o", o], check=True)
            objs.append(o)
        subprocess.run(["g++", "-o", exe] + objs + libs + ["-lm"], check=True)
        return exe
    subprocess.run(cmd, check=True)
    return exe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=None)
    ap.add_argument("--scatti", action="store_true", help="aggiorna shots/1.jpg (foto per lo store)")
    args = ap.parse_args()
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass
    out = os.path.abspath(args.out or tempfile.mkdtemp(prefix="arcband_"))
    os.makedirs(out, exist_ok=True)
    for f in os.listdir(out):
        if f.startswith(("save_", "foto_")) or f.endswith(".ppm"):
            os.remove(os.path.join(out, f))
    exe = compila(out)
    print("banco compilato:", exe)
    # prima di tutto: rete.c parla come arc_rete? (pacchetti veri della band e dell'arc_rete C++)
    if subprocess.run([sys.executable, os.path.join(HERE, "conformita.py")]).returncode != 0:
        sys.exit("rete.c non e' conforme ad arc_rete: vedi sopra")

    reg = []
    prima = {}                                          # lo stato della regia appena prima del brano nuovo (CREA)

    def su_registro(tipo, k):
        if tipo == "genera" and not prima:
            prima.update(clip=list(regia.clip), ordine=list(regia.ordine))
        reg.append((time.perf_counter(), tipo, k))
    regia = sim.Regia(porta=8773, verso=("127.0.0.1", 8772), tracce=8, scene=12, bpm=120, nodi_finti=True, quieto=True,
                      su_registro=su_registro)
    ordine0 = list(regia.ordine)
    th = threading.Thread(target=regia.corri, args=(DURATA / 1000 + 3,), daemon=True)
    th.start()
    time.sleep(0.3)
    env = dict(os.environ, ARC_APP=APP, ARC_OUT=out, ARC_DURATA=str(DURATA), ARC_BIND="8772",
               ARC_BCAST="127.0.0.1:8773", ARC_LANG="it",
               ARC_FOTO=",".join(map(str, FOTO)),
               ARC_TOCCHI=";".join(f"{a}-{b}:{c}" for a, b, c in TOCCHI),
               ARC_TASTI=";".join(f"{t}:{u}" for t, u in TASTI))
    p = subprocess.run([exe], env=env, capture_output=True, text=True, encoding="utf-8", timeout=DURATA / 1000 + 20)
    regia.fermo.set()
    th.join(5)
    log = p.stdout
    with open(os.path.join(out, "host.log"), "w", encoding="utf-8") as f:
        f.write(log + p.stderr)

    errori = []

    def controlla(ok, msg):
        print(("ok    " if ok else "ERRORE ") + msg)
        if not ok:
            errori.append(msg)

    controlla(p.returncode == 0, f"l'app finisce pulita (codice {p.returncode})")
    nodi = [k for _, t, k in reg if t == "nodo"]
    controlla(any(k["nome"] == "P4" and k["cap"] == (sim.CAP_COMANDA | sim.CAP_SCHERMO) for k in nodi),
              "il P4 si annuncia come P4, comanda+schermo")
    agg = [ts for ts, t, k in reg if t == "agganciato"]
    controlla(bool(agg), "il P4 si aggancia all'orologio della regia")

    tc = [(k["cosa"], k["valore"]) for _, t, k in reg if t == "telecomando"]
    attesi = [(sim.TC_SUONA_FERMA, 0), (sim.TC_BPM_PIU, 0), (sim.TC_BPM_PIU, 0), (sim.TC_BPM_MENO, 0),
              (sim.TC_MUTA, 2), (sim.TC_SCENA, 4), (sim.TC_CLIP, 1 | (ordine0[4] << 8)), (sim.TC_CLIP, 3 | (255 << 8)),
              (sim.TC_MUTA, 3), (sim.TC_BPM_PIU, 0)]
    altri = [x for x in tc if x[0] not in (sim.TC_PAD, sim.TC_VOLUME)]
    controlla(altri == attesi, f"telecomandi nell'ordine giusto, ognuno una volta sola (niente per la clip sconosciuta): {altri}")
    vol = [(v & 0xFF, v >> 8) for c, v in tc if c == sim.TC_VOLUME]
    v1 = senza_ripetute([x for t, x in vol if t == 0])
    vm = senza_ripetute([x for t, x in vol if t == 255])
    controlla(len(v1) >= 3 and 24 <= v1[-1] <= 34 and v1 == sorted(v1, reverse=True),
              f"il fader della traccia 1 scende a scatti e si ferma dove lascia il dito ({v1[:1]}...{v1[-1:]})")
    controlla(len(vm) >= 3 and 40 <= vm[-1] <= 50, f"il fader generale scende ({vm[:1]}...{vm[-1:]})")
    controlla(regia.vol[0] == (v1[-1] if v1 else -1) and regia.vol_gen == (vm[-1] if vm else -1),
              f"la regia ha i volumi del P4 (traccia 1 {regia.vol[0]}, generale {regia.vol_gen})")
    clip = prima.get("clip", regia.clip)
    controlla(clip[1] == ordine0[4] and clip[3] == -2,
              f"clip della regia (prima del brano nuovo): traccia 2 sul pattern {clip[1]}, traccia 4 ferma ({clip[3]})")
    gen = [k for _, t, k in reg if t == "genera"]
    controlla(len(gen) >= 2 and gen[0]["genere"] == 2 and gen[0]["umore"] == 0 and gen[0]["energia"] == 3 and gen[0]["versione"] == 3,
              f"CREA BRANO: la regia riceve EV_GENERA con trance, scuro, energia massima, versione 3 ({gen[:1]})")
    controlla(len(gen) >= 2 and gen[1]["genere"] == gen[0]["genere"] and gen[1]["energia"] == gen[0]["energia"]
              and gen[1]["seme"] != gen[0]["seme"], "Variante: stessi parametri, seme nuovo")
    controlla(len({(g["seme"], g["genere"]) for g in gen}) == len(gen) == 2, f"un brano per tocco, nessun doppione ({len(gen)})")
    pad = senza_ripetute([v for c, v in tc if c == sim.TC_PAD])
    controlla(len(pad) >= 4 and 0 in pad, f"il pad manda la posizione mentre si muove e 0 quando si lascia ({len(pad)} valori)")
    if pad:
        x0, y0 = (pad[0] & 0xFF) - 128, pad[0] >> 8
        controlla(x0 < -50 and y0 < 60, f"primo punto del pad in basso a sinistra: filtro {x0}, eco {y0}")
        acceso = [v for v in pad if v]
        xa, ya = (acceso[-1] & 0xFF) - 128, acceso[-1] >> 8
        zeri = [i for i, v in enumerate(pad) if v == 0]
        controlla(len(pad) >= 2 and pad[-2] != 0 and 0 < xa < 60 and 90 < ya < 200,
                  f"con TIENI il pad resta acceso dopo il dito: filtro {xa}, eco {ya}")
        controlla(len(zeri) == 2 and zeri[-1] == len(pad) - 1,
                  "il pad si spegne solo lasciando il dito senza TIENI e all'uscita dell'app")
    controlla(regia.pad == 0, "uscendo l'app spegne il pad (l'effetto non resta appeso sulla regia)")

    nom = [k for _, t, k in reg if t == "nomina"]
    card, kit = regia.finti[0].id, regia.finti[1].id
    controlla(bool(nom) and nom[-1]["capo"] == card and nom[-1]["uscita"] == kit and nom[-1]["modo"] == 1,
              f"nomina: orologio al Cardputer, uscita all'Audio Kit, una sola uscita ({nom[-1] if nom else 'nessuna'})")
    controlla(len(nom) == 3, f"tre nomine, una per tocco ({len(nom)})")

    stati = re.findall(r"^\[(\d+)\] app: stato: regia (\w+) vivo (\d) suona (\d) scena (\d+) riga \d+ bpm (\d+) muti (\w+) "
                       r"vol (\d+)/(\d+) clip (-?\d+) \| orologio (\d) capo (\w+) fonte \w+ giro (\d+) us salti (\d+) disp \d+ us \| rete (-?\d+) ms", log, re.M)
    controlla(len(stati) >= 6, f"l'app scrive il suo stato ({len(stati)} righe)")
    if stati:
        u = stati[-1]
        controlla(int(u[3]) == 1 and int(u[5]) == regia.bpm and int(u[6], 16) == regia.muti and int(u[4]) == regia.ord,
                  f"l'app vede lo stato della regia: suona {u[3]}, bpm {u[5]} (regia {regia.bpm}), "
                  f"muti {u[6]} (regia {regia.muti:x}), scena {u[4]} (regia {regia.ord})")
        controlla(int(u[7]) == regia.vol[0] and int(u[8]) == regia.vol_gen and int(u[9]) == regia.clip[1],
                  f"l'app vede il mixer della regia: volume 1 {u[7]}, generale {u[8]}, clip della traccia 2 {u[9]}")
        controlla(int(u[11], 16) == card, f"dopo la nomina l'app segue l'orologio del Cardputer (capo {u[11]})")
        scarti = [int(s_[14]) - (int(s_[0]) - regia.t0) / 1000 for s_ in stati if s_[10] == "1"]
        if scarti:
            peggiore = max(scarti, key=abs)
            controlla(abs(peggiore) <= 3.0, f"ora di rete dell'app entro 3 ms da quella della regia "
                                            f"(peggiore {peggiore:+.2f} ms su {len(scarti)} misure, giro {u[12]} us)")
        else:
            controlla(False, "nessuna misura dell'orologio agganciato")
    rg = [(k["nodo"], k["id"], k["valore"]) for _, t, k in reg if t == "regola"]
    studio, card_id = regia.studio.id, regia.finti[0].id
    eco = senza_ripetute([v for n, i, v in rg if n == studio and i == sim.C_ECO])
    controlla(len(eco) >= 3 and eco == sorted(eco) and 40 <= eco[-1] <= 60,
              f"la manopola Eco dello Studio gira col dito e si ferma dove lo lascia ({eco[:1]}...{eco[-1:]})")
    altri_rg = list(dict.fromkeys((n, i, v) for n, i, v in rg if not (n == studio and i == sim.C_ECO)))   # in ordine di arrivo
    controlla(altri_rg == [(studio, sim.C_METRO, 1), (card_id, 3, 1), (studio, sim.C_SWING, 1)],
              f"interruttore Metro, Vocoder del Cardputer e Swing arrivano alla scheda giusta: {altri_rg}")
    controlla("regola %x %d valore 1" % (card_id, 3) in log, "l'app registra le regolazioni mandate")
    controlla("non trovato" not in log, "ogni controllo del copione e' stato trovato")

    # foto
    try:
        from PIL import Image
        for f in sorted(os.listdir(out)):
            if f.endswith(".ppm"):
                Image.open(os.path.join(out, f)).save(os.path.join(out, f[:-4] + ".png"))
        if args.scatti:
            os.makedirs(os.path.join(APP, "shots"), exist_ok=True)
            for i, f in enumerate(["foto_07500", "foto_10700", "foto_19800", "foto_14600", "foto_22600", "foto_16900"]):
                Image.open(os.path.join(out, f + ".ppm")).convert("RGB").save(os.path.join(APP, "shots", f"{i + 1}.jpg"), quality=88)
            print("foto per lo store: shots/1..6.jpg (Session, Mixer, Device, Magia, Crea, Rete)")
    except ImportError:
        print("(Pillow assente: le foto restano in PPM)")
    print(f"\nregistro e foto in {out}")
    if errori:
        print(f"\n{len(errori)} controlli falliti")
        sys.exit(1)
    print("\ntutto bene")


if __name__ == "__main__":
    main()
