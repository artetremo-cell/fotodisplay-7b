#!/bin/bash
# baue.sh – baut die Bilderrahmen-Firmware -> firmware/build/
set -eo pipefail
HIER=$(cd "$(dirname "$0")/.." && pwd)
SKETCH="$HIER/firmware/Bilderrahmen"
FQBN="esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom,USBMode=hwcdc,CDCOnBoot=cdc,CPUFreq=240"
PFADE="-ffile-prefix-map=$HOME=~"
[ -x "$HIER/werkzeug/web_einbetten.py" ] && python3 "$HIER/werkzeug/web_einbetten.py"
arduino-cli compile --fqbn "$FQBN" --build-path "$HIER/firmware/build" --warnings default \
  --build-property "compiler.c.extra_flags=$PFADE" --build-property "compiler.cpp.extra_flags=$PFADE" \
  "$SKETCH" 2>&1 | grep -v "^$" | tail -${ZEILEN:-15}
