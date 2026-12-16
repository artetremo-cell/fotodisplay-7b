#!/usr/bin/env python3
"""Erzeugt kantengeglättete Schriften (VLW-Format für LovyanGFX loadFont) aus DejaVu Sans.

    python3 werkzeug/schriften.py   -> firmware/Bilderrahmen/schriften.cpp + schriften.h

VLW (Processing): Kopf 6 x int32 BE (Anzahl, Version 11, Größe, 0, Oberlänge, Unterlänge), dann je Zeichen
7 x int32 BE (Unicode, Höhe, Breite, Vorschub, Oberkante über Grundlinie, linker Versatz, 0), dann die 8-Bit-Masken.
DejaVu-Lizenz: https://dejavu-fonts.github.io/License.html (frei, auch in Firmware).
"""
import struct
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

D = "/usr/share/fonts/truetype/dejavu/"
TEXT = [chr(c) for c in range(0x20, 0x7F)] + [chr(c) for c in range(0xA0, 0x100)] + list("–—…•→←€✓×„“”‘’·")
ZIFFERN = list("0123456789:. -")
SCHRIFTEN = [  # (Name, Datei, Pixelgröße, Zeichen)
    ("Normal24", "DejaVuSans.ttf", 24, TEXT),
    ("Normal30", "DejaVuSans.ttf", 30, TEXT),
    ("Fett30", "DejaVuSans-Bold.ttf", 30, TEXT),
    ("Fett40", "DejaVuSans-Bold.ttf", 40, TEXT),
    ("Fett56", "DejaVuSans-Bold.ttf", 56, TEXT),
    ("Uhr120", "DejaVuSans-Bold.ttf", 120, ZIFFERN),
]


def vlw(datei, groesse, zeichen):
    f = ImageFont.truetype(D + datei, groesse)
    asc, desc = f.getmetrics()
    glyphen = []
    for ch in sorted(set(zeichen), key=ord):
        adv = round(f.getlength(ch))
        box = f.getbbox(ch)
        if ch == " " or not box or box[2] <= box[0] or box[3] <= box[1]:
            glyphen.append((ord(ch), 0, 0, adv, 0, 0, b""))
            continue
        x0, y0, x1, y1 = box
        w, h = x1 - x0, y1 - y0
        img = Image.new("L", (w, h), 0)
        ImageDraw.Draw(img).text((-x0, -y0), ch, font=f, fill=255)
        glyphen.append((ord(ch), h, w, adv, asc - y0, x0, img.tobytes()))
    kopf = struct.pack(">6i", len(glyphen), 11, groesse, 0, asc, desc)
    meta = b"".join(struct.pack(">7i", u, h, w, adv, top, left, 0) for u, h, w, adv, top, left, _ in glyphen)
    return kopf + meta + b"".join(g[6] for g in glyphen)


ziel = Path(__file__).resolve().parent.parent / "firmware" / "Bilderrahmen"
cpp = ['// Erzeugt von werkzeug/schriften.py – DejaVu Sans (freie Lizenz), kantengeglättet (VLW)',
       '#include "schriften.h"']
h = ['#pragma once', '#include <stdint.h>', '// Kantengeglättete Schriften (VLW) für LovyanGFX: anzeige.loadFont(schrift::Fett40)',
     'namespace schrift {']
for name, datei, g, z in SCHRIFTEN:
    daten = vlw(datei, g, z)
    zeilen = [",".join(str(b) for b in daten[i:i + 4000]) for i in range(0, len(daten), 4000)]
    cpp.append(f"const uint8_t schrift::{name}[{len(daten)}] = {{\n" + ",\n".join(zeilen) + "};")
    h.append(f"extern const uint8_t {name}[{len(daten)}];")
    print(f"{name}: {len(daten)} Byte")
h.append("}")
(ziel / "schriften.cpp").write_text("\n".join(cpp) + "\n")
(ziel / "schriften.h").write_text("\n".join(h) + "\n")
