#!/usr/bin/env python3
"""prova.py - ARCADIA Band sul PC contro la regia finta, in UDP vero, e controlla cosa succede.

    python apps/arcband/test/prova.py [--out CARTELLA] [--scatti]

1. compila l'app vera (main.c + rete.c, -DNV_SIM) con test/host.c (gcc: MinGW su Windows, gcc su Linux);
2. avvia nello stesso processo la regia finta (tools/arcadia_regia_sim.py) su 127.0.0.1:8771, con un Cardputer e un
   Audio Kit finti, e l'app su 8770 (i broadcast vanno all'altra porta: sullo stesso PC non servono);
3. un copione di tocchi e tasti: suona, tempo +/-, muto della traccia 3 (tocco) e della 4 (tasto), scena 5, pad
   trascinato e lasciato, TIENI, pagina Band (tasto B e tocco), orologio al Cardputer, uscita all'Audio Kit, una
   sola uscita, chiudi;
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

# il copione: (inizio ms, fine ms, cosa). cosa = "@nome" (arcband_trova in main.c) o "x,y>x,y" (trascinamento)
TOCCHI = [
    (3000, 3080, "@play"),
    (4000, 4080, "@bpm+"),
    (4600, 4680, "@bpm+"),
    (5200, 5280, "@bpm-"),
    (5800, 5880, "@traccia:3"),
    (6400, 6480, "@scena:5"),
    (7200, 8400, "40,575>700,410"),        # il pad: giu', trascinato, lasciato (si spegne)
    (9000, 9080, "@tieni"),
    (9500, 10300, "500,430>540,450"),      # con TIENI resta acceso
    (12400, 12480, "@orologio:CARDPUTER"),  # pagina Band aperta col tasto B a 12000
    (13000, 13080, "@uscita:AUDIOKIT"),
    (13600, 13680, "@modo:1"),
    (17000, 17080, "@chiudi"),
]
TASTI = [(11000, 0x21), (11500, 0x2E), (12000, 0x05)]   # 4 (muto della traccia 4), + (bpm), B (pagina Band)
FOTO = [2500, 6900, 10500, 14500, 17800]
DURATA = 19000


def compila(out):
    exe = os.path.join(out, "arcband_host" + (".exe" if os.name == "nt" else ""))
    libs = ["-lws2_32", "-lwinmm"] if os.name == "nt" else []
    cmd = ["gcc", "-O1", "-std=gnu11", "-DNV_SIM", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror",
           "-I", os.path.join(ROOT, "sdk", "include"), "-o", exe,
           os.path.join(APP, "main.c"), os.path.join(APP, "rete.c"), os.path.join(HERE, "host.c")] + libs + ["-lm"]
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

    reg = []
    regia = sim.Regia(porta=8771, verso=("127.0.0.1", 8770), tracce=8, scene=12, bpm=120, nodi_finti=True, quieto=True,
                      su_registro=lambda tipo, k: reg.append((time.perf_counter(), tipo, k)))
    th = threading.Thread(target=regia.corri, args=(DURATA / 1000 + 3,), daemon=True)
    th.start()
    time.sleep(0.3)
    env = dict(os.environ, ARC_APP=APP, ARC_OUT=out, ARC_DURATA=str(DURATA), ARC_BIND="8770",
               ARC_BCAST="127.0.0.1:8771", ARC_LANG="it",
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
              (sim.TC_MUTA, 2), (sim.TC_SCENA, 4), (sim.TC_MUTA, 3), (sim.TC_BPM_PIU, 0)]
    senza_pad = [x for x in tc if x[0] != sim.TC_PAD]
    controlla(senza_pad == attesi, f"telecomandi nell'ordine giusto, ognuno una volta sola: {senza_pad}")
    pad = [v for c, v in tc if c == sim.TC_PAD]
    controlla(len(pad) >= 4 and 0 in pad, f"il pad manda la posizione mentre si muove e 0 quando si lascia ({len(pad)} valori)")
    if pad:
        x0, y0 = (pad[0] & 0xFF) - 128, pad[0] >> 8
        controlla(x0 < -50 and y0 < 60, f"primo punto del pad in basso a sinistra: filtro {x0}, eco {y0}")
        acceso = [v for v in pad if v]
        xa, ya = (acceso[-1] & 0xFF) - 128, acceso[-1] >> 8
        zeri = [i for i, v in enumerate(pad) if v == 0]
        controlla(len(pad) >= 2 and pad[-2] != 0 and 0 < xa < 60 and 120 < ya < 200,
                  f"con TIENI il pad resta acceso dopo il dito: filtro {xa}, eco {ya}")
        controlla(len(zeri) == 2 and zeri[-1] == len(pad) - 1,
                  "il pad si spegne solo lasciando il dito senza TIENI e all'uscita dell'app")
    controlla(regia.pad == 0, "uscendo l'app spegne il pad (l'effetto non resta appeso sulla regia)")

    nom = [k for _, t, k in reg if t == "nomina"]
    card, kit = regia.finti[0].id, regia.finti[1].id
    controlla(bool(nom) and nom[-1]["capo"] == card and nom[-1]["uscita"] == kit and nom[-1]["modo"] == 1,
              f"nomina: orologio al Cardputer, uscita all'Audio Kit, una sola uscita ({nom[-1] if nom else 'nessuna'})")
    controlla(len(nom) == 3, f"tre nomine, una per tocco ({len(nom)})")

    stati = re.findall(r"^\[(\d+)\] app: stato: regia (\w+) vivo (\d) suona (\d) scena (\d+) riga \d+ bpm (\d+) muti (\w+) \| "
                       r"orologio (\d) capo (\w+) giro (\d+) us salti (\d+) \| rete (-?\d+) ms", log, re.M)
    controlla(len(stati) >= 6, f"l'app scrive il suo stato ({len(stati)} righe)")
    if stati:
        ult = stati[-1]
        controlla(int(ult[3]) == 1 and int(ult[5]) == regia.bpm and int(ult[6], 16) == regia.muti and int(ult[4]) == regia.ord,
                  f"l'app vede lo stato della regia: suona {ult[3]}, bpm {ult[5]} (regia {regia.bpm}), "
                  f"muti {ult[6]} (regia {regia.muti:x}), scena {ult[4]} (regia {regia.ord})")
        controlla(int(ult[8], 16) == card, f"dopo la nomina l'app segue l'orologio del Cardputer (capo {ult[8]})")
        # l'ora di rete dell'app contro quella della regia nello stesso istante (stesso orologio del PC)
        scarti = []
        for s in stati:
            if s[7] != "1":
                continue
            us, rete_ms = int(s[0]), int(s[11])
            scarti.append(rete_ms - (us - regia.t0) / 1000)
        if scarti:
            peggiore = max(scarti, key=abs)
            controlla(abs(peggiore) <= 3.0, f"ora di rete dell'app entro 3 ms da quella della regia "
                                            f"(peggiore {peggiore:+.2f} ms su {len(scarti)} misure, giro {stati[-1][9]} us)")
        else:
            controlla(False, "nessuna misura dell'orologio agganciato")
    controlla("toast" not in log or "Mandato alla band" in log, "nessun avviso inatteso")
    controlla("non trovato" not in log, "ogni controllo del copione e' stato trovato")

    # foto
    try:
        from PIL import Image
        for f in sorted(os.listdir(out)):
            if f.endswith(".ppm"):
                Image.open(os.path.join(out, f)).save(os.path.join(out, f[:-4] + ".png"))
        if args.scatti:
            os.makedirs(os.path.join(APP, "shots"), exist_ok=True)
            Image.open(os.path.join(out, "foto_10500.ppm")).convert("RGB").save(os.path.join(APP, "shots", "1.jpg"), quality=88)
            Image.open(os.path.join(out, "foto_14500.ppm")).convert("RGB").save(os.path.join(APP, "shots", "2.jpg"), quality=88)
            print("foto per lo store: shots/1.jpg, shots/2.jpg")
    except ImportError:
        print("(Pillow assente: le foto restano in PPM)")
    print(f"\nregistro e foto in {out}")
    if errori:
        print(f"\n{len(errori)} controlli falliti")
        sys.exit(1)
    print("\ntutto bene")


if __name__ == "__main__":
    main()
