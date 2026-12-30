#!/usr/bin/env python3
"""icona.py - l'icona del pannello: un banco di regia con sei tasti LCD, uno in onda (rosso), uno pronto (verde), uno
premuto. Scrive icon.png e icon.z (80x80 BGRA, deflate grezzo: quello che leggono Store e Home). Dalla radice:

    python apps/companion/art/icona.py [--grande file.png]
"""
import os
import sys
import zlib

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

APP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
L, S = 80, 8


def sfuma(w, h, a, b):
    t = np.linspace(0, 1, h)[:, None, None]
    return Image.fromarray(np.broadcast_to(np.array(a) * (1 - t) + np.array(b) * t, (h, w, 3)).astype(np.uint8), "RGB")


def tessera(im, x, y, w, h, r, a, b):
    m = Image.new("L", im.size, 0)
    ImageDraw.Draw(m).rounded_rectangle([v * S for v in (x, y, x + w, y + h)], radius=r * S, fill=255)
    strato = Image.new("RGB", im.size)
    strato.paste(sfuma(im.size[0], int(h * S), a, b), (0, int(y * S)))
    im.paste(strato, (0, 0), m)


def main():
    im = Image.new("RGBA", (L * S, L * S), (0, 0, 0, 0))
    corpo = im.convert("RGB")
    tessera(corpo, 3, 3, 74, 74, 17, (74, 80, 91), (30, 33, 39))           # filo di luce in alto
    tessera(corpo, 4.2, 4.6, 71.6, 71.2, 16, (44, 48, 56), (20, 22, 27))
    tasti = [((232, 62, 54), (170, 24, 24)), ((58, 64, 75), (42, 47, 56)), ((48, 190, 112), (20, 128, 70)),
             ((58, 64, 75), (42, 47, 56)), ((255, 190, 74), (214, 134, 24)), ((58, 64, 75), (42, 47, 56))]
    p, g, x0, y0 = 19, 4, 7.5, 24
    for i, (a, b) in enumerate(tasti):
        x, y = x0 + i % 3 * (p + g), y0 + i // 3 * (p + g)
        tessera(corpo, x - 1.2, y - 1.2, p + 2.4, p + 2.4, 5.4, (8, 9, 11), (14, 15, 18))
        tessera(corpo, x, y, p, p, 4.4, a, b)
    d = ImageDraw.Draw(corpo)

    def seg(*q, c, w):
        d.line([v * S for v in q], fill=c, width=int(w * S))
    # segni nei tasti: registra, audio, avvia, testo, aggiungi, obiettivo
    cx = [x0 + k * (p + g) + p / 2 for k in range(3)]
    r1, r2 = y0 + p / 2, y0 + p + g + p / 2
    d.ellipse([(cx[0] - 4) * S, (r1 - 4) * S, (cx[0] + 4) * S, (r1 + 4) * S], fill=(255, 255, 255))
    d.polygon([((cx[2] - 3) * S, (r1 - 5) * S), ((cx[2] - 3) * S, (r1 + 5) * S), ((cx[2] + 5) * S, r1 * S)], fill=(255, 255, 255))
    for k, h in enumerate((5, 9, 6)):
        seg(cx[1] - 4 + k * 4, r1 + h / 2, cx[1] - 4 + k * 4, r1 - h / 2, c=(190, 197, 208), w=2.2)
    seg(cx[0] - 5, r2 - 2.5, cx[0] + 5, r2 - 2.5, c=(190, 197, 208), w=2)
    seg(cx[0] - 5, r2 + 2.5, cx[0] + 2, r2 + 2.5, c=(190, 197, 208), w=2)
    seg(cx[1] - 4.5, r2, cx[1] + 4.5, r2, c=(60, 34, 0), w=2.4)
    seg(cx[1], r2 - 4.5, cx[1], r2 + 4.5, c=(60, 34, 0), w=2.4)
    d.ellipse([(cx[2] - 4) * S, (r2 - 4) * S, (cx[2] + 4) * S, (r2 + 4) * S], outline=(190, 197, 208), width=int(2 * S))
    # la barra dello stato, con la spia in diretta
    d.ellipse([9.5 * S, 12.4 * S, 14.3 * S, 17.2 * S], fill=(56, 203, 124))
    seg(18, 14.8, 36, 14.8, c=(120, 128, 140), w=2)
    m = Image.new("L", im.size, 0)
    ImageDraw.Draw(m).rounded_rectangle([3 * S, 3 * S, 77 * S, 77 * S], radius=17 * S, fill=255)
    im.paste(corpo, (0, 0), m)
    if "--grande" in sys.argv:
        im.save(sys.argv[sys.argv.index("--grande") + 1])
    icon = im.resize((L, L), Image.LANCZOS).filter(ImageFilter.UnsharpMask(0.6, 60, 2))
    icon.save(os.path.join(APP, "icon.png"))
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    z = c.compress(icon.tobytes("raw", "BGRA")) + c.flush()
    with open(os.path.join(APP, "icon.z"), "wb") as f:
        f.write(z)
    print("icon.png + icon.z", len(z), "byte")


if __name__ == "__main__":
    main()
