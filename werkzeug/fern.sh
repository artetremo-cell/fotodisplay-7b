#!/bin/bash
# fern.sh <adresse> bild <datei.png> | tipp <x> <y> | wisch <1|-1>   – Bildschirm ansehen/bedienen über WLAN
A=${1%/}; shift
case "$1" in
  bild) curl -sf "$A/api/bildschirm" -o "$2.bmp" && python3 -c "import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])" "$2.bmp" "$2" && rm "$2.bmp" ;;
  tipp) curl -sf -X POST -H "X-Rahmen: 1" -d "{\"x\":$2,\"y\":$3}" "$A/api/tipp" ;;
  wisch) curl -sf -X POST -H "X-Rahmen: 1" -d "{\"wisch\":$2}" "$A/api/tipp" ;;
esac
