#!/usr/bin/env python3
"""icon.py - l'icona di ARCADIA Band: una tessera grigia con quattro colonne traccia (intestazione colorata, meter,
attivatore), lo stesso motivo dell'app. Scrive icon.png (anteprima) e icon.z (80x80 BGRA, deflate grezzo: quello che
leggono store e launcher, come tools/make_mdi_icon.py). Dalla radice del repository:

    python apps/arcband/art/icon.py
"""
import os
import zlib

from PIL import Image, ImageDraw

APP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIZE, S = 80, 4
TINTE = [(255, 148, 52), (226, 222, 92), (92, 198, 112), (98, 148, 236)]
LIVELLI = [0.75, 0.45, 0.9, 0.6]


def main():
    im = Image.new("RGBA", (SIZE * S, SIZE * S), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((2 * S, 2 * S, (SIZE - 2) * S, (SIZE - 2) * S), radius=18 * S, fill=(44, 44, 44, 255))
    x0, cw, gap, top, bot = 13, 12, 2.5, 15, 66
    for i, (tinta, lv) in enumerate(zip(TINTE, LIVELLI)):
        x = x0 + i * (cw + gap)
        d.rectangle((x * S, top * S, (x + cw) * S, bot * S), fill=(64, 64, 64, 255))
        d.rectangle((x * S, top * S, (x + cw) * S, (top + 6) * S), fill=tinta + (255,))
        # meter a segmenti
        m0, m1 = top + 9, bot - 13
        n = 9
        acc = round(lv * n)
        for k in range(n):
            y1 = m1 - k * (m1 - m0) / n
            y0 = y1 - (m1 - m0) / n + 1
            c = (36, 36, 36) if k >= acc else ((238, 78, 62) if k >= 8 else (234, 216, 72) if k >= 6 else (112, 222, 96))
            d.rectangle(((x + 3) * S, y0 * S, (x + cw - 3) * S, y1 * S), fill=c + (255,))
        # attivatore
        d.rounded_rectangle(((x + 1.5) * S, (bot - 10) * S, (x + cw - 1.5) * S, (bot - 2) * S), radius=1.5 * S,
                            fill=(255, 186, 56, 255) if i != 1 else (90, 90, 90, 255))
    icon = im.resize((SIZE, SIZE), Image.LANCZOS)
    icon.save(os.path.join(APP, "icon.png"))
    co = zlib.compressobj(9, zlib.DEFLATED, -15)
    data = co.compress(icon.tobytes("raw", "BGRA")) + co.flush()
    with open(os.path.join(APP, "icon.z"), "wb") as f:
        f.write(data)
    print("icon.png + icon.z (%d byte)" % len(data))


if __name__ == "__main__":
    main()
