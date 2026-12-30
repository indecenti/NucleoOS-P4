#!/usr/bin/env python3
"""gen_font.py - caratteri e icone del pannello come copertura a 4 bit per pixel, dentro il programma (font.c).

L'app compone da se' ogni tessera in memoria e la copia sullo schermo: cosi' il testo ha i bordi morbidi su qualunque
colore scelto in Companion, cosa che gli atlanti a colore chiave delle altre app non sanno fare.

Montserrat Medium e Bold (SIL Open Font License 1.1) e Material Design Icons (Apache 2.0) stanno nel checkout principale
del repository (managed_components e system/icons/mdi): i worktree non li hanno, si cercano risalendo. Dalla radice:

    python apps/companion/art/gen_font.py
"""
import os

import fitz
import numpy as np
from PIL import Image, ImageDraw, ImageFont

APP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LV = "managed_components/lvgl__lvgl/"
MEDIUM = LV + "scripts/built_in_font/Montserrat-Medium.ttf"
BOLD = LV + "tests/src/test_files/fonts/Montserrat-Bold.ttf"
MDI = "system/icons/mdi/svg"
ASCII = [chr(c) for c in range(32, 127)]
TUTTI = ASCII + [chr(c) for c in range(0xA0, 0x100)] + list("…’–•→")
FONT = [("F_M17", MEDIUM, 17, TUTTI), ("F_M20", MEDIUM, 20, TUTTI), ("F_B20", BOLD, 20, TUTTI), ("F_B28", BOLD, 28, TUTTI),
        ("F_B40", BOLD, 40, ASCII)]
ICONE = [("I_INGRANAGGIO", "cog", 26), ("I_SINISTRA", "chevron-left", 30), ("I_DESTRA", "chevron-right", 30),
         ("I_INDIETRO", "arrow-left", 28), ("I_CERCA", "refresh", 24), ("I_CANCELLA", "backspace-outline", 28),
         ("I_LUCCHETTO", "lock", 40), ("I_IMMAGINE", "image-outline", 28), ("I_TESTO", "format-text", 28),
         ("I_STACCATO", "lan-disconnect", 72), ("I_SPUNTA", "check", 24), ("I_TASTIERA_GIU", "keyboard-close", 28)]


def trova(rel):
    d = APP
    for _ in range(8):
        p = os.path.join(d, rel)
        if os.path.exists(p):
            return p
        d = os.path.dirname(d)
    raise SystemExit(rel + " non trovato risalendo da " + APP)


def quattro(a):
    """copertura 0..1 (H x W) -> nibble, due pixel per byte, ogni riga parte da un byte nuovo"""
    q = np.clip(np.rint(a * 15), 0, 15).astype(np.uint8)
    if q.shape[1] & 1:
        q = np.pad(q, ((0, 0), (0, 1)))
    return (q[:, ::2] << 4 | q[:, 1::2]).tobytes()


def main():
    dati, righe = bytearray(), []
    for nome, ttf, px, car in FONT:
        f = ImageFont.truetype(trova(ttf), px)
        asc, desc = f.getmetrics()
        righe.append("static const Glifo k_%s[] = {" % nome.lower())
        for c in car:
            l, t, r, b = f.getbbox(c) if c.strip() and c != "\xa0" else (0, 0, 0, 0)
            w, h = r - l, b - t
            if w and h:
                m = Image.new("L", (w, h), 0)
                ImageDraw.Draw(m).text((-l, -t), c, font=f, fill=255)
                cov = np.asarray(m, np.float32) / 255
            righe.append("{%d,%d,%d,%d,%d,%d}," % (len(dati), w, h, l, t, round(f.getlength(c) * 4)))
            if w and h:
                dati += quattro(cov)
        righe.append("};")
        righe.append("#define %s_RIGA %d" % (nome, asc + desc))
        righe.append("#define %s_N %d" % (nome, len(car)))
    righe.append("static const Glifo k_icone[] = {")
    for _, svg, px in ICONE:
        pag = fitz.open(os.path.join(trova(MDI), svg + ".svg"))[0]
        z = px * 4 / max(pag.rect.width, pag.rect.height)
        pix = pag.get_pixmap(matrix=fitz.Matrix(z, z), alpha=True)
        a = np.frombuffer(pix.samples, np.uint8).reshape(pix.height, pix.width, pix.n)[..., -1]
        a = np.asarray(Image.fromarray(a).resize((px, px), Image.BOX), np.float32) / 255
        righe.append("{%d,%d,%d,0,0,0}," % (len(dati), px, px))
        dati += quattro(a)
    righe.append("};")
    with open(os.path.join(APP, "font.h"), "w", newline="\n") as f:
        f.write("// font.h - generato da art/gen_font.py: non modificare.\n"
                "// Montserrat Medium/Bold (The Montserrat Project Authors, SIL OFL 1.1); Material Design Icons (Apache 2.0).\n"
                "#pragma once\n#include <stdint.h>\n"
                "typedef struct { uint32_t da; uint8_t w, h; int8_t ox, oy; uint8_t avanza; } Glifo;   // avanza in quarti di pixel\n"
                "enum { " + ", ".join(n for n, *_ in FONT) + ", F_N };\n"
                "enum { " + ", ".join(n for n, *_ in ICONE) + " };\n"
                "extern const uint8_t k_copertura[];\n")
        f.write("\n".join(righe) + "\n")
        f.write("static const Glifo *const k_font[F_N] = { " + ", ".join("k_" + n.lower() for n, *_ in FONT) + " };\n")
        f.write("static const uint8_t k_font_riga[F_N] = { " + ", ".join(n + "_RIGA" for n, *_ in FONT) + " };\n")
        f.write("static const uint8_t k_font_n[F_N] = { " + ", ".join(n + "_N" for n, *_ in FONT) + " };\n")
    with open(os.path.join(APP, "font.c"), "w", newline="\n") as f:
        f.write("// font.c - generato da art/gen_font.py: non modificare.\n#include <stdint.h>\nextern const uint8_t k_copertura[];\n"
                "const uint8_t k_copertura[%d] = {\n" % len(dati))
        for i in range(0, len(dati), 32):
            f.write(",".join(map(str, dati[i:i + 32])) + ",\n")
        f.write("};\n")
    print("copertura", len(dati), "byte")


if __name__ == "__main__":
    main()
