#!/usr/bin/env python3
"""gen_assets.py - ARCADIA Band: le scritte come atlanti RGB565 per nv_gfx_sprite (ABI 15).

Il font 5x7 di sistema non ha minuscole ne' accenti: l'app disegna Montserrat Bold (SIL Open Font
License, quella che LVGL porta in managed_components) da atlanti, come apps/casa.

Gli sprite hanno il colore chiave magenta e niente alfa, quindi l'antialiasing e' cotto in due
famiglie e la tinta dello sprite fa il resto:
  chiara (*l.565): bianco su nero, copertura a -> grigio a. Tinta = colore del testo: giusta sui
                   pannelli quasi neri dell'app.
  scura  (*d.565): nero su bianco, copertura a -> grigio 1-a. Tinta = colore del pannello: testo
                   scuro su un pulsante arancio acceso.
I pixel sotto il 20% di copertura sono chiave (trasparenti).

Scrive img/f{s,m}{l,d}.565, img/fll.565, img/fxl.565 e band_assets.h. Si lancia dalla radice del repository:

    python apps/arcband/art/gen_assets.py
"""
import os
import struct

import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(APP))
FONT_REL = os.path.join("managed_components", "lvgl__lvgl", "tests", "src", "test_files", "fonts", "Montserrat-Bold.ttf")


def font_path():
    # managed_components sta nella radice del checkout principale (i worktree non ce l'hanno)
    d = ROOT
    for _ in range(6):
        p = os.path.join(d, FONT_REL)
        if os.path.isfile(p):
            return p
        d = os.path.dirname(d)
    raise SystemExit("Montserrat-Bold.ttf non trovato (managed_components): fai prima idf.py reconfigure")


# nome, pixel, famiglie, solo questi caratteri (None = tutti)
LATIN = set(chr(c) for c in range(32, 127)) | set("àèéìòùÀÈÉÌÒÙáíóúäöüÄÖÜßñçâêô·…–’←→↑↓↔↕▶■")
SIZES = [("fs", 18, "ld", None), ("fm", 24, "ld", None), ("fl", 36, "l", LATIN),
         ("fx", 64, "l", set("0123456789 -.:%"))]
EXTRA = "←→↑↓↔↕…–’▶■"
CHARS = [chr(c) for c in range(32, 127)] + [chr(c) for c in range(0xA0, 0x100)] + list(EXTRA)
KEY = 0xF81F
CUT = 0.20


def to565(g):
    g = g.astype(np.uint16)
    return ((g & 0xF8) << 8) | ((g & 0xFC) << 3) | (g >> 3)


def write(name, cov, fams):
    h, w = cov.shape
    for fam in fams:
        grey = cov * 255.0 if fam == "l" else (1.0 - cov) * 255.0
        px = to565(np.clip(np.rint(grey), 0, 255))
        px[cov < CUT] = KEY
        with open(os.path.join(APP, "img", name + fam + ".565"), "wb") as f:
            f.write(struct.pack("<HH", w, h))
            f.write(px.astype("<u2").tobytes())


def glyph(font, ch):
    if not ch.strip():
        return np.zeros((1, 1), np.float32), 0, 0, font.getlength(ch)
    l, t, r, b = font.getbbox(ch)
    l, t = l - 1, t - 1
    w, h = max(1, r - l + 1), max(1, b - t + 1)
    m = Image.new("L", (w, h), 0)
    ImageDraw.Draw(m).text((-l, -t), ch, font=font, fill=255)
    return np.asarray(m, dtype=np.float32) / 255.0, l, t, font.getlength(ch)


def main():
    path = font_path()
    os.makedirs(os.path.join(APP, "img"), exist_ok=True)
    out = ["// band_assets.h - generato da art/gen_assets.py: non modificare.",
           "// Atlanti Montserrat Bold (OFL) f<taglia><l|d>: l = testo chiaro (tinta = colore del testo),",
           "// d = testo scuro (tinta = colore del pannello). fx ha solo cifre e pochi segni.",
           "// Glyph: x, y, w, h nell'atlante, scarto dalla penna (x) e dalla cima della riga (y), avanzamento in 1/4 px.",
           "typedef struct { short x, y; unsigned char w, h; signed char ox, oy; unsigned short adv; } Glyph;",
           "// Indice: ASCII c - 32; Latin-1 95 + (c - 0xA0); poi " + " ".join("U+%04X" % ord(c) for c in EXTRA) + ".",
           "#define FONT_GLYPHS %d" % len(CHARS),
           "#define GLYPH_EXTRA 191",
           "static const unsigned short k_extra[%d] = { %s };" % (len(EXTRA), ", ".join("0x%04X" % ord(c) for c in EXTRA))]
    for name, px, fams, only in SIZES:
        font = ImageFont.truetype(path, px)
        cells = [glyph(font, c if only is None or c in only else " ") for c in CHARS]
        W, x, y, rowh, place = 512, 0, 0, 0, []
        for cov, *_ in cells:
            if x + cov.shape[1] > W:
                x, y, rowh = 0, y + rowh + 1, 0
            place.append((x, y))
            x += cov.shape[1] + 1
            rowh = max(rowh, cov.shape[0])
        atlas = np.zeros((y + rowh, W), np.float32)
        for (cov, *_), (ax, ay) in zip(cells, place):
            atlas[ay:ay + cov.shape[0], ax:ax + cov.shape[1]] = cov
        write(name, atlas, fams)
        asc, desc = font.getmetrics()
        # la cima delle maiuscole (per centrare in verticale): bbox di "H"
        cap_top, cap_bot = font.getbbox("H")[1], font.getbbox("H")[3]
        out.append("static const Glyph k_%s[FONT_GLYPHS] = {" % name)
        rows = ["{%d,%d,%d,%d,%d,%d,%d}" % (ax, ay, cov.shape[1], cov.shape[0], l, t, round(adv * 4))
                for (cov, l, t, adv), (ax, ay) in zip(cells, place)]
        for i in range(0, len(rows), 8):
            out.append("    " + ", ".join(rows[i:i + 8]) + ",")
        out.append("};")
        out.append("#define %s_LINE %d" % (name.upper(), asc + desc))
        out.append("#define %s_CAPTOP %d" % (name.upper(), cap_top))
        out.append("#define %s_CAPH %d" % (name.upper(), cap_bot - cap_top))
        print(name, W, "x", atlas.shape[0])
    with open(os.path.join(APP, "band_assets.h"), "w", newline="\n", encoding="utf-8") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
