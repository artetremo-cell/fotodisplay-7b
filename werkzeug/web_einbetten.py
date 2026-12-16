#!/usr/bin/env python3
"""Packt web/ (und die Bibliotheken in web/lib) gzip-komprimiert in firmware/Bilderrahmen/web_dateien.h."""
import gzip, hashlib
from pathlib import Path
HIER = Path(__file__).resolve().parent.parent
WEB, ZIEL = HIER / "web", HIER / "firmware" / "Bilderrahmen" / "web_dateien.h"
TYPEN = {".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8", ".css": "text/css; charset=utf-8",
         ".wasm": "application/wasm", ".svg": "image/svg+xml", ".png": "image/png", ".ico": "image/x-icon",
         ".json": "application/json", ".webmanifest": "application/manifest+json", ".mp4": "video/mp4", ".txt": "text/plain; charset=utf-8"}
dateien = sorted(p for p in WEB.rglob("*") if p.is_file() and p.suffix in TYPEN and not p.name.startswith("."))
zeilen = ["// Erzeugt von werkzeug/web_einbetten.py – nicht von Hand ändern", "#pragma once", "#include <stdint.h>", "#include <stddef.h>",
          "struct WebDatei { const char* pfad; const char* typ; const uint8_t* daten; size_t laenge; const char* etag; };"]
eintraege, summe = [], 0
for i, p in enumerate(dateien):
    roh = p.read_bytes()
    z = gzip.compress(roh, 9, mtime=0)
    summe += len(z)
    etag = '"' + hashlib.sha1(roh).hexdigest()[:16] + '"'
    zeilen.append(f"static const uint8_t WEB_{i}[{len(z)}] = {{" + ",".join(map(str, z)) + "};")
    pfad = "/" + p.relative_to(WEB).as_posix()
    eintraege.append(f'  {{"{pfad}", "{TYPEN[p.suffix]}", WEB_{i}, {len(z)}, "{etag.replace(chr(34), chr(92) + chr(34))}"}},')
    print(f"{pfad}: {len(roh)} -> {len(z)} Byte")
zeilen.append("static const WebDatei WEB_DATEIEN[] = {\n" + "\n".join(eintraege) + "\n};")
zeilen.append(f"static const int WEB_ANZAHL = {len(dateien)};")
neu = "\n".join(zeilen) + "\n"
if not ZIEL.exists() or ZIEL.read_text() != neu:
    ZIEL.write_text(neu)
print(f"zusammen {summe} Byte komprimiert")
