#!/usr/bin/env python3
"""conformita.py - rete.c (il porting in C di arc_rete) contro i pacchetti VERI della band di ARCADIA 32.

    python apps/arcband/test/conformita.py [--rigenera] [vettori.jsonl ...]     (di serie: test/vettori/*.jsonl)

--rigenera ricrea vettori/arc_rete_pc.jsonl compilando test/genera_vettori.cpp con l'arc_rete.cpp vero di ARCADIA 32
(tre sessioni in una rete finta: tutti i tipi di pacchetto). Le registrazioni della band vera restano accanto.

I vettori si registrano dalla band vera con lo strumento di ARCADIA 32 (ascolta soltanto, non manda niente):
    python strumenti/rete_ascolta.py 60 --registra apps/arcband/test/vettori/banda_vera.jsonl

1. LETTURA: test/conformita.c fa ricevere a rete.c ogni pacchetto registrato e dice cosa ha capito; qui ogni pacchetto si
   decodifica per conto proprio, byte per byte (RETE.md, rete_ascolta.py, arc_rete.cpp) e si confronta: testa (mittente,
   gruppo, flag), annunci (nome, capacita', vita, capo), eventi consegnati (mittente, tipo, battito, dati, con i doppioni
   scartati come in arc_rete), linea del tempo, trasporto e nomina adottati (sempre una di quelle viste in rete). Poi gli
   stessi pacchetti col canale ESP-NOW nei 4 bit alti dei flag (come li scrive rete_espnow.h): rete.c deve capire lo stesso.
2. SCRITTURA: rete.c scrive un annuncio, due eventi, una nomina e l'addio; si leggono come li legge rete_ascolta.py e con la
   decodifica completa, e devono dire esattamente quello che e' stato mandato.
3. I pacchetti del P4 VERO (l'app sulla scheda, se era nella band mentre si registrava) letti come li legge rete_ascolta.py.
Da lanciare a ogni modifica di rete.c (esce con 1 se qualcosa non torna).
"""
import glob
import json
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
IO = 0x7E57C0DE
P4_PROVA = 0x50345034


def compila(out):
    exe = os.path.join(out, "conformita" + (".exe" if os.name == "nt" else ""))
    subprocess.run(["gcc", "-O1", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-o", exe,
                    os.path.join(HERE, "conformita.c"), os.path.join(APP, "rete.c")], check=True)
    return exe


# ---- la decodifica di riferimento, indipendente da rete.c
def testa(p):
    if len(p) < 12 or p[:2] != b"AR" or p[2] != 1:
        return None
    tipo, gruppo, flag, da, seq = struct.unpack_from("<BBBIH", p, 3)
    return dict(tipo=tipo, gruppo=gruppo, flag=flag, da=da, seq=seq)


def linea(c, o):
    return list(struct.unpack_from("<IIIqq", c, o)) if len(c) >= o + 28 else None


def trasporto(c, o):
    return list(struct.unpack_from("<IIBq", c, o)) if len(c) >= o + 17 else None


def nomina(c, o):
    return list(struct.unpack_from("<IIIIB", c, o)) if len(c) >= o + 17 else None


def ascolta(p):
    """quello che ne capisce strumenti/rete_ascolta.py di ARCADIA 32 (stesse operazioni)"""
    if len(p) < 12 or p[:2] != b"AR":
        return None
    ver, tipo, gruppo, flag = p[2], p[3], p[4], p[5]
    d = dict(ver=ver, tipo=tipo, gruppo=gruppo, mittente=struct.unpack_from("<I", p, 6)[0])
    if tipo == 1 and len(p) >= 12 + 25:
        d.update(nome=p[12:28].split(b"\0")[0].decode("latin1"), cap=p[28])
    elif tipo == 6 and len(p) >= 12 + 14:
        d.update(evento=p[16])
    return d


def rigenera():
    """vettori/arc_rete_pc.jsonl dall'arc_rete VERO (C++) di ARCADIA 32, se il repository e' qui accanto"""
    for base in (os.environ.get("ARCADIA32", ""), os.path.join(os.path.expanduser("~"), "Documents", "arcadia32")):
        lib = os.path.join(base, "firmware", "lib", "arc_rete")
        if base and os.path.isfile(os.path.join(lib, "arc_rete.cpp")):
            out = tempfile.mkdtemp(prefix="vettori_")
            exe = os.path.join(out, "genera_vettori" + (".exe" if os.name == "nt" else ""))
            subprocess.run(["g++", "-O1", "-std=c++17", "-I", lib, os.path.join(HERE, "genera_vettori.cpp"),
                            os.path.join(lib, "arc_rete.cpp"), "-o", exe], check=True)
            with open(os.path.join(HERE, "vettori", "arc_rete_pc.jsonl"), "w", encoding="utf-8", newline="\n") as f:
                subprocess.run([exe], check=True, stdout=f)
            print("vettori rigenerati dall'arc_rete di", base)
            return
    sys.exit("arcadia32 non trovato: imposta ARCADIA32=<percorso del repository>")


def main():
    if "--rigenera" in sys.argv:
        sys.argv.remove("--rigenera")
        rigenera()
    files = sys.argv[1:] or sorted(glob.glob(os.path.join(HERE, "vettori", "*.jsonl")))
    righe = []
    for f in files:
        with open(f, encoding="utf-8") as fh:
            righe += [json.loads(r) for r in fh if r.strip()]
    if not righe:
        sys.exit("nessun vettore: registrali con strumenti/rete_ascolta.py --registra (vedi l'inizio di questo file)")
    out = tempfile.mkdtemp(prefix="conformita_")
    exe = compila(out)
    errori, contati = [], {}

    def controlla(ok, msg):
        contati[msg.split(":")[0]] = contati.get(msg.split(":")[0], 0) + 1
        if not ok and len(errori) < 30:
            errori.append(msg)
        return ok

    # ---- 1. lettura
    ingresso = os.path.join(out, "vettori.txt")
    with open(ingresso, "w") as f:
        for r in righe:
            f.write("%d %s\n" % (r["gruppo"], r["hex"]))
    capito = [json.loads(x) for x in subprocess.run([exe, "leggi", ingresso], check=True, capture_output=True, text=True).stdout.splitlines()]
    controlla(len(capito) == len(righe), f"righe: rete.c ne ha lette {len(capito)} su {len(righe)}")
    stato = {}                                          # per gruppo: nodi, linee/trasporti/nomine viste, anello dei doppioni
    for r, c in zip(righe, capito):
        p = bytes.fromhex(r["hex"])
        h = testa(p)
        g = stato.setdefault(r["gruppo"], dict(nodi={}, linee=[[0, "%08x" % IO, 120000, 0, 1]], tr=[[0, "%08x" % IO, 0, 0]],
                                                nom=[[0, "00000000", "00000000", "00000000", 0]], visti=[None] * 32, pos=0))
        if not h or h["da"] in (0, IO):
            continue
        controlla(h["da"] == int(r["mittente"], 16) and h["tipo"] == r["tipo"] and h["gruppo"] == r["gruppo"],
                  f"testa: pacchetto {c['i']} (mittente, tipo, gruppo come rete_ascolta)")
        corpo = p[12:]
        n = g["nodi"].setdefault(h["da"], dict(nome=None, cap=None, capo=None, vita=None))
        if h["tipo"] == 1 and len(corpo) >= 25:
            n.update(nome=corpo[:16][:15].split(b"\0")[0].decode("latin1"), cap=corpo[16],
                     vita=struct.unpack_from("<I", corpo, 17)[0], capo="%08x" % struct.unpack_from("<I", corpo, 21)[0])
            for nome, v in (("linee", linea(corpo, 25)), ("tr", trasporto(corpo, 53)), ("nom", nomina(corpo, 70))):
                if v:
                    g[nome].append([v[0], "%08x" % v[1]] + v[2:] if nome != "nom" else [v[0], "%08x" % v[1], "%08x" % v[2], "%08x" % v[3], v[4]])
        elif h["tipo"] == 4 and linea(corpo, 0):
            v = linea(corpo, 0); g["linee"].append([v[0], "%08x" % v[1]] + v[2:])
        elif h["tipo"] == 5 and trasporto(corpo, 0):
            v = trasporto(corpo, 0); g["tr"].append([v[0], "%08x" % v[1]] + v[2:])
        elif h["tipo"] == 10 and nomina(corpo, 0):
            v = nomina(corpo, 0); g["nom"].append([v[0], "%08x" % v[1], "%08x" % v[2], "%08x" % v[3], v[4]])
        # il nodo come lo vede rete.c (l'addio lo toglie)
        if h["tipo"] == 7:
            controlla(c["nodo"] is None, f"addio: pacchetto {c['i']}: rete.c deve togliere il nodo")
        elif n["nome"] is not None:
            nd = c["nodo"] or {}
            controlla(nd.get("nome") == n["nome"] and nd.get("cap") == n["cap"] and nd.get("capo") == n["capo"] and nd.get("vita") == n["vita"],
                      f"annuncio: pacchetto {c['i']} {r['mittente']}: atteso {n}, rete.c {nd}")
            controlla(nd.get("sincro") == (h["flag"] & 1), f"flag: pacchetto {c['i']}: agganciato {h['flag'] & 1}, rete.c {nd.get('sincro')}")
        # gli eventi consegnati: a tutti o a noi, senza doppioni (anello di 32 come arc_rete)
        attesi = []
        if h["tipo"] == 6 and len(corpo) >= 14:
            a, tipo, battito, ne = struct.unpack_from("<IBqB", corpo)
            ne = min(ne, 32)
            if len(corpo) >= 14 + ne and (a == 0 or a == IO):
                chiave = (h["da"], h["seq"])
                if chiave not in g["visti"]:
                    g["visti"][g["pos"]] = chiave; g["pos"] = (g["pos"] + 1) & 31
                    attesi.append(dict(da="%08x" % h["da"], tipo=tipo, battito=battito, dati=corpo[14:14 + ne].hex()))
        controlla(c["eventi"] == attesi, f"eventi: pacchetto {c['i']}: attesi {attesi}, rete.c {c['eventi']}")
        # linea del tempo, trasporto e nomina di rete.c: sempre una di quelle passate in rete (decodificate uguali)
        controlla(c["linea"] in g["linee"], f"linea: pacchetto {c['i']}: rete.c {c['linea']} non e' fra quelle in rete")
        controlla(c["tr"] in g["tr"], f"trasporto: pacchetto {c['i']}: rete.c {c['tr']} non e' fra quelli in rete")
        controlla(c["nom"] in g["nom"], f"nomina: pacchetto {c['i']}: rete.c {c['nom']} non e' fra quelle in rete")

    # ---- 1b. il canale ESP-NOW nei 4 bit alti dei flag (rete_espnow.h lo scrive): rete.c deve capire esattamente lo stesso
    ingresso_c = os.path.join(out, "vettori_canale.txt")
    with open(ingresso_c, "w") as f:
        for r in righe:
            b = bytearray.fromhex(r["hex"])
            if len(b) > 5:
                b[5] = (b[5] & 0x0F) | (6 << 4)
            f.write("%d %s\n" % (r["gruppo"], b.hex()))
    capito_c = [json.loads(x) for x in subprocess.run([exe, "leggi", ingresso_c], check=True, capture_output=True, text=True).stdout.splitlines()]
    diversi = [a["i"] for a, b in zip(capito, capito_c) if a != b]
    controlla(len(capito_c) == len(capito) and not diversi,
              f"canale: col canale 6 nei bit alti dei flag rete.c capisce altro in {len(diversi)} pacchetti (primo {diversi[:1]})")

    # ---- 2. scrittura: rete.c scrive, si legge come rete_ascolta e con la decodifica completa
    scritti = []
    for x in subprocess.run([exe, "scrivi"], check=True, capture_output=True, text=True).stdout.splitlines():
        ind, hx = x.split()
        scritti.append((int(ind, 16), bytes.fromhex(hx)))
    tipi = [testa(p)["tipo"] for _, p in scritti]
    controlla(tipi == [1, 2, 6, 6, 10, 10, 7, 7], f"scrittura: tipi {tipi}")
    for ind, p in scritti:
        a, h = ascolta(p), testa(p)
        controlla(a and a["ver"] == 1 and a["gruppo"] == 9 and a["mittente"] == P4_PROVA and h["flag"] == 0
                  and ind == (0x0A000002 if h["tipo"] == 2 else 0), f"scrittura: testa {p[:12].hex()} a {ind:08x}")
        corpo = p[12:]
        if h["tipo"] == 2:                              # la domanda d'ora: t1 e "a chi" (il ponte), in unicast al ponte
            controlla(len(corpo) == 12 and struct.unpack_from("<qI", corpo) == (5000000, 0x5000B0B0),
                      f"scrittura: domanda {corpo.hex()}")
        if h["tipo"] == 1:
            controlla(a.get("nome") == "P4" and a.get("cap") == 6 and len(p) == 99, f"scrittura: annuncio letto da rete_ascolta {a}, {len(p)} byte")
            # appena arrivato in una sessione agganciata il P4 adotta la sua linea (autore 0, 120 bpm) e segue il suo capo
            controlla(linea(corpo, 25)[:3] == [0, 0, 120000] and struct.unpack_from("<I", corpo, 21)[0] == 0x10000001,
                      f"scrittura: linea {linea(corpo, 25)} e capo dell'annuncio")
        elif h["tipo"] == 6:
            ev = struct.unpack_from("<IBqB", corpo)
            ok = (ev == (0, 72, -1, 3) and corpo[14:17] == bytes([5, 3, 0])) or \
                 (ev == (0, 77, 123456789, 12) and corpo[14:26] == bytes([0x78, 0x56, 0x34, 0x12, 2, 0, 3, 0, 255, 1, 3, 0]))
            controlla(ok and a.get("evento") == ev[1], f"scrittura: evento {ev} {corpo[14:].hex()}")
        elif h["tipo"] == 10:
            controlla(nomina(corpo, 0) == [1, P4_PROVA, 0x10000005, 0x10000009, 1], f"scrittura: nomina {nomina(corpo, 0)}")

    # ---- 3. il P4 vero, se c'era: i suoi pacchetti (scritti da rete.c sulla scheda) letti da rete_ascolta
    # ---- l'orologio: risposte vecchie (24 byte) e proprie si', quelle per un'altra scheda (id in coda) no
    camp = subprocess.run([exe, "risposte"], check=True, capture_output=True, text=True).stdout.split()
    controlla(camp == ["1", "1", "2"], f"risposte: campioni dopo vecchia, altrui, propria {camp}, attesi 1 1 2")

    p4 = [ascolta(bytes.fromhex(r["hex"])) for r in righe]
    p4 = [a for a in p4 if a and a.get("nome") == "P4"]
    if p4:
        controlla(all(a["cap"] == 6 and a["ver"] == 1 for a in p4), f"P4 vero: {len(p4)} annunci, capacita' {sorted({a['cap'] for a in p4})}")

    # ---- rapporto
    mittenti = {}
    for r in righe:
        a = ascolta(bytes.fromhex(r["hex"]))
        if a and a.get("nome"):
            mittenti[r["mittente"]] = a["nome"]
    tipi_ev = sorted({bytes.fromhex(r["hex"])[16] for r in righe if r["tipo"] == 6 and len(r["hex"]) >= 34})
    print(f"vettori: {len(righe)} pacchetti da {len(files)} file; schede: " + ", ".join(f"{v} ({k})" for k, v in mittenti.items()))
    print("tipi di pacchetto: " + ", ".join(f"{t}: {sum(1 for r in righe if r['tipo'] == t)}" for t in sorted({r['tipo'] for r in righe})))
    print("eventi: " + ", ".join(map(str, tipi_ev)))
    print("controlli: " + ", ".join(f"{k} {v}" for k, v in sorted(contati.items())))
    if p4:
        print(f"P4 vero nella registrazione: {len(p4)} annunci letti da rete_ascolta come 'P4', comanda+schermo")
    if errori:
        print(f"\n{len(errori)}+ differenze:")
        for e in errori:
            print("  " + e)
        sys.exit(1)
    print("\nconforme: rete.c legge e scrive i pacchetti come arc_rete")


if __name__ == "__main__":
    main()
