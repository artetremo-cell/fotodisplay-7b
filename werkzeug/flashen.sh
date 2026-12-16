#!/bin/bash
# flashen.sh [port] – spielt die komplette Firmware (Bootloader, Partitionen, Programm) per USB auf.
# Einstellungen (WLAN usw.) im NVS bleiben erhalten. Braucht esptool (pip install esptool).
set -eo pipefail
HIER=$(cd "$(dirname "$0")/.." && pwd)
PORT=${1:-/dev/ttyACM0}
B="$HIER/firmware/build"
ESPTOOL=$(command -v esptool || command -v esptool.py)
"$ESPTOOL" --chip esp32s3 -p "$PORT" -b 921600 write-flash \
  0x0 "$B/Bilderrahmen.ino.bootloader.bin" 0x8000 "$B/Bilderrahmen.ino.partitions.bin" \
  0xe000 "$B/boot_app0.bin" 0x10000 "$B/Bilderrahmen.ino.bin"
