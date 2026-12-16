# Fotodisplay 7B – digitaler Bilderrahmen

Firmware für das 7-Zoll-Board **ESP32-S3-Touch-LCD-7B** (1024×600, GT911-Touch, ESP32-S3 N16R8, SD-Karte;
Waveshare und baugleiche Nachbauten). Gemacht als Geschenk für ältere Menschen: Es läuft von allein, ist groß
beschriftet und ganz auf Deutsch.

## Was es kann

- **Diashow** aller Fotos auf der SD-Karte, zufällig (Standard) oder nach Datum, wahlweise mit Uhr und Datum.
- **Zeitplan**: Der Bildschirm geht morgens an (06:00) und abends aus (21:30). Die Uhrzeit kommt per NTP aus dem Internet,
  inklusive Sommerzeit. Ein Tippen im Dunkeln schaltet ihn für 10 Minuten an.
- **Menü am Rahmen** (antippen): große Uhr, Zurück/Weiter, Anhalten, Videos, Anleitung, Ausschalten. Es schließt sich nach 2 Minuten.
- **Videos** mit Auswahl als Vorschaubilder. Wiedergabe als MJPEG 800×448 mit 12 Bildern/s, auf beide Kerne verteilt.
- **Weboberfläche** für Handy, Tablet und PC. Darin kann man Fotos und Videos hinzufügen, ansehen, löschen (mit Papierkorb, 30 Tage),
  Videos benennen, Einstellungen ändern, das WLAN wechseln, ein Kennwort setzen und Firmware-Updates einspielen.
  Eine druckbare Anleitung ist eingebaut. Die Seite lässt sich als App auf dem Home-Bildschirm ablegen.
- **Alle Handy-Formate**: Die Umwandlung passiert beim Hochladen im Browser.
  - Unterstützte Formate: JPEG, HEIC/HEIF (iPhone, per libheif-wasm), PNG, WebP, GIF, AVIF, und alle Videos, die der Browser abspielt (MP4, MOV/HEVC, 3GP, WebM …).
  - Fotos werden zu 1024×600-JPEG, ausgerichtet nach EXIF und mit weichem Hintergrund bei Hochkant-Fotos.
  - Videos werden zu AVI/MJPEG mit Ton (PCM 16 kHz) und gleichzeitig hochgeladen.
  - Doppelte Dateien werden erkannt. Abbrüche werden fortgesetzt.
- **Ersteinrichtung ohne App**: Ohne WLAN zeigt der Rahmen ein eigenes Einrichtungs-WLAN mit zwei QR-Codes,
  einen zum Verbinden und einen für die Einrichtungsseite.
- **Selbstheilung**:
  - WLAN-Wiederverbindung mit Backoff, kompletter WLAN-Neustart nach längerer Störung.
  - Neustart des Touch-Chips bei I2C-Fehlern und Watchdog.
  - Rollback bei kaputtem Update.
  - Fehlende Vorschaubilder werden nachgereicht.
  - Nächtliche Wartung um 3 Uhr bei dunklem Bildschirm: Papierkorb aufräumen und Neustart.
- **SD-Karte tauschen** (im ausgeschalteten Zustand) wird erkannt und neu eingelesen. Fotos, die am PC auf die Karte kopiert wurden
  (Ordner `Fotos/`, `DCIM/` oder Hauptordner), werden ebenfalls gezeigt. Formate, die der Rahmen nicht direkt kann,
  wandelt die Weboberfläche auf Knopfdruck um.
- **Bitcoin-Lotto (optional, standardmäßig aus)**: Solo-Mining, nur solange der Bildschirm in der Ruhezeit dunkel ist.
  - Rechnet mit der SHA-Hardware auf Kern 1, etwa 200 000 Lose pro Sekunde, und hört beim ersten Antippen sofort auf.
  - Die Bitcoin-Adresse für einen Gewinn wird in der Weboberfläche eingetragen und mit Prüfsumme kontrolliert (bc1q, bc1p, 1…, 3…).
  - Pool: public-pool.io:21496 (Solo, ohne Gebühr), änderbar.
  - Beim Start laufen zwei Selbsttests: der Genesis-Block und Block 1 von der Pool-Nachricht bis zum Hash. Schlägt einer fehl, bleibt das Lotto aus.
  - Im Menü steht unten „Bitcoin-Lotto: … Lose gespielt“. Ein Gewinn erscheint als Banner auf jedem Foto.
  - Ehrlich: Bei etwa 8 Stunden Ruhezeit pro Nacht liegt die Chance auf einen Block bei rund 1 zu 250 Milliarden pro Jahr (Stand Netz-Schwierigkeit Dezember 2026). Ein Lotto-Sechser liegt bei 1 zu 14 Millionen.
- **Ton vorbereitet**: I2S-Verstärker (z. B. MAX98357A) an den freien Pins 15, 16, 43 oder 44. Die Pins werden in der
  Weboberfläche gewählt. Bluetooth-Lautsprecher gehen über einen I2S- bzw. Klinken-Bluetooth-Sender (der ESP32-S3 kann kein A2DP).

## Bauen

Voraussetzungen:
- arduino-cli mit dem esp32-Core 4.x (IDF 6)
- die Bibliotheken LovyanGFX (1.3.x) und ArduinoJson (7.x)
- Python 3

```bash
werkzeug/baue.sh            # bettet web/ gzip-komprimiert ein (web_dateien.h) und baut nach firmware/build/
werkzeug/flashen.sh         # per USB aufspielen (esptool), Standard-Port /dev/ttyACM0
```

Spätere Updates gehen auch über die Weboberfläche: **Einstellungen → Neue Firmware einspielen** mit
`firmware/build/Bilderrahmen.ino.bin`.

Weitere Werkzeuge:
- `werkzeug/konsole.py`: serielle Konsole mit den Befehlen `info`, `aufgaben`, `log`, `tipp x y`, `foto <pfad>` …
- `werkzeug/fern.sh <adresse> bild datei.png | tipp x y | wisch 1`: Fernhilfe über WLAN. Damit sieht man, was der Rahmen zeigt,
  und kann ihn bedienen (`/api/bildschirm`, `/api/tipp`).
- `werkzeug/bildschirm.py`: Bildschirmfoto über USB.
- `werkzeug/schriften.py`: erzeugt die Schriften neu aus DejaVu.

## Ordner auf der SD-Karte (FAT32)

| Ordner | Inhalt |
|---|---|
| `Fotos/<Jahr>/JJJJMMTT_HHMMSS_<kennung>.jpg` | aufbereitete Fotos |
| `Videos/JJJJMMTT_HHMMSS_<kennung>[ Titel].avi` | aufbereitete Videos |
| `.rahmen/mini/…` | Vorschaubilder |
| `.rahmen/papierkorb/<Datum>/…` | gelöschte Dateien (30 Tage) |

## Sicherheit

- Nur im Heimnetz gedacht. Die Seite kann optional mit einem Kennwort geschützt werden (signiertes Cookie).
- Einstellungen sind update-sicher: Neue Felder kommen hinten in die Struktur, ältere Einstellungen (WLAN …) werden übernommen.
- Ändernde Anfragen brauchen einen eigenen Header (CSRF-Schutz). Fremde Hostnamen werden abgelehnt (DNS-Rebinding).
- Kennwort vergessen: Am Rahmen das Einrichtungs-WLAN starten. Dessen Kennwort steht nur auf dem Bildschirm.
  Über diese Verbindung geht es ohne Seitenkennwort.

## Lizenz

MIT, siehe [LICENSE](LICENSE). Mitgelieferte Bibliotheken stehen unter ihren eigenen Lizenzen.
