#!/usr/bin/env python3
"""USB-Konsole des Bilderrahmens (Entwicklung).
   konsole.py [-p /dev/ttyACM0] [-t SEKUNDEN] [befehl ...]   – öffnet den Port (kann das Board neu starten),
   schickt die Befehle (je Zeile, 'warte:N' = N s warten) und zeigt die Ausgabe."""
import argparse, sys, time, serial
a = argparse.ArgumentParser(); a.add_argument("-p", default="/dev/ttyACM0"); a.add_argument("-t", type=float, default=5)
a.add_argument("befehle", nargs="*"); o = a.parse_args()
s = serial.Serial(o.p, 115200, timeout=0.05)
def lesen(dauer):
    ende = time.time() + dauer
    while time.time() < ende:
        d = s.read(4096)
        if d: sys.stdout.write(d.decode("utf-8", "replace")); sys.stdout.flush()
lesen(1.0)
for b in o.befehle:
    if b.startswith("warte:"): lesen(float(b[6:])); continue
    s.write((b + "\n").encode()); lesen(0.3)
lesen(o.t)
