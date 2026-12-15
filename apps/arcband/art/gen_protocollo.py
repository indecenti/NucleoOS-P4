#!/usr/bin/env python3
"""gen_protocollo.py - i numeri del protocollo della band, dalla fonte unica di ARCADIA 32.

ARCADIA 32 genera `firmware/lib/arc_band/protocollo.json` dai suoi sorgenti C++ (strumenti/protocollo_band.py). Questo
script ne tiene una copia in apps/arcband/protocollo.json (la legge anche tools/arcadia_regia_sim.py) e scrive
apps/arcband/protocollo.h per l'app: nessun numero del protocollo scritto a mano.

    python apps/arcband/art/gen_protocollo.py [percorso di protocollo.json]

Senza percorso usa la copia gia' nel repository (per rigenerare l'header dopo averla aggiornata).
"""
import json
import os
import sys

APP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COPIA = os.path.join(APP, "protocollo.json")
SEZIONI = ["messaggi", "capacita", "eventi_rete", "eventi_band", "telecomandi", "comandi_remoti", "risorse", "qualita_uscita"]
# i nomi che rete.h definisce gia' con il prefisso RT_: qui non si ripetono (ma si controllano, vedi sotto)
GIA_IN_RETE = {"messaggi", "capacita"}


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else COPIA
    with open(src, encoding="utf-8") as f:
        p = json.load(f)
    if os.path.abspath(src) != os.path.abspath(COPIA):
        with open(COPIA, "w", encoding="utf-8", newline="\n") as f:
            json.dump(p, f, ensure_ascii=False, indent=2)
            f.write("\n")
    out = ["// protocollo.h - generato da art/gen_protocollo.py da protocollo.json (ARCADIA 32): non modificare a mano.",
           "#pragma once",
           "#define PROTOCOLLO_VERSIONE %d" % p["versione"]]
    for sez in SEZIONI:
        if sez in GIA_IN_RETE:
            continue
        out.append("// %s" % sez)
        out.append("enum {")
        for nome, v in p[sez].items():
            out.append("    %s = %d," % (nome, v))
        out.append("};")
    # rete.h deve dire gli stessi numeri: lo controlla il compilatore
    for nome, v in p["messaggi"].items():
        out.append('_Static_assert(RT_%s == %d, "rete.h: %s");' % (nome, v, nome))
    for nome, v in p["capacita"].items():
        out.append('_Static_assert(RT_%s == %d, "rete.h: %s");' % (nome, v, nome))
    out.append('_Static_assert(RT_PORTA == %d && RT_PACCHETTO == %d && RT_DATI_EVENTO == %d, "rete.h: porta e misure");'
               % (p["porta_udp"], p["pacchetto_max"], p["dati_evento"]))
    with open(os.path.join(APP, "protocollo.h"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out) + "\n")
    print("protocollo.h e protocollo.json aggiornati (versione %d, %d eventi della band)" % (p["versione"], len(p["eventi_band"])))


if __name__ == "__main__":
    main()
