#!/usr/bin/env python3
"""Bildschirmfoto vom Rahmen über USB: bildschirm.py ziel.png [-p /dev/ttyACM0] [befehl ...]
   (Befehle werden vorher geschickt, z. B. "tipp 500 300" "warte:2")."""
import sys, time, argparse, serial
a = argparse.ArgumentParser(); a.add_argument("ziel"); a.add_argument("-p", default="/dev/ttyACM0"); a.add_argument("befehle", nargs="*")
o = a.parse_args()
s = serial.Serial(o.p, 115200, timeout=0.2)
time.sleep(0.5); s.reset_input_buffer()
for b in o.befehle:
    if b.startswith("warte:"): time.sleep(float(b[6:])); continue
    s.write((b + "\n").encode()); time.sleep(0.3)
s.reset_input_buffer()
s.write(b"bild\n")
puffer = b""; ende = time.time() + 90
while b"#BILD " not in puffer and time.time() < ende: puffer += s.read(4096)
i = puffer.index(b"#BILD "); j = puffer.index(b"\n", i)
w, h = map(int, puffer[i + 6:j].split()); daten = puffer[j + 1:]
s.timeout = 2
while len(daten) < w * h * 2 and time.time() < ende: daten += s.read(w * h * 2 - len(daten))
if len(daten) < w * h * 2: sys.exit(f"unvollständig: {len(daten)} von {w*h*2} Byte")
px = bytearray()
for k in range(0, w * h * 2, 2):
    v = daten[k] | (daten[k + 1] << 8)
    px += bytes(((v >> 11) << 3, ((v >> 5) & 63) << 2, (v & 31) << 3))
ppm = o.ziel.rsplit(".", 1)[0] + ".ppm"
open(ppm, "wb").write(b"P6 %d %d 255\n" % (w, h) + bytes(px))
import subprocess  # PNG mit dem System-Python (hat PIL)
subprocess.run(["/usr/bin/python3", "-c", "import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])", ppm, o.ziel], check=True)
print("gespeichert", o.ziel)
