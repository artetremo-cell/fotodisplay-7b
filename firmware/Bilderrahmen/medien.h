#pragma once
// Fotos und Videos auf der SD-Karte: Verzeichnis im PSRAM, Reihenfolge der Diashow, Papierkorb.
//
// Ordner auf der Karte (alles normale Dateien, man kann die Karte auch am PC befüllen):
//   /Fotos/<Jahr>/<JJJJMMTT_HHMMSS_xxxxxx>.jpg      1024x600, von der Weboberfläche aufbereitet
//   /Videos/<JJJJMMTT_HHMMSS_xxxxxx[ Titel]>.avi    MJPEG 800x448, 12 Bilder/s (+ Ton 16 kHz mono)
//   /DCIM/... und Dateien direkt im Hauptordner werden ebenfalls gezeigt (JPEG), Unpassendes wird gemeldet
//   /.rahmen/mini/<Pfad>.jpg                         Vorschaubilder (Weboberfläche, Video-Auswahl am Rahmen)
//   /.rahmen/papierkorb/<JJJJMMTT>/<Pfad>            gelöschte Dateien, 30 Tage wiederherstellbar
#include <Arduino.h>
#include <functional>

namespace medien {
enum Art : uint8_t { FOTO = 0, VIDEO = 1, UNPASSEND = 2 };

struct Info {
  String pfad;          // relativ zur Karte, z. B. "Fotos/2024/20241224_183012_ab12cd.jpg"
  uint32_t datum = 0;   // Sekunden seit 1970 (Ortszeit, nur zum Sortieren/Anzeigen)
  uint32_t groesse = 0;
  Art art = FOTO;
  bool fehler = false;  // konnte am Rahmen nicht angezeigt werden
  uint32_t dauerMs = 0; // Videos
  uint16_t breite = 0, hoehe = 0;   // Videos
  bool abspielbar = false;          // Videos: MJPEG-AVI, das der Rahmen kann
};

void start();                       // Task zum Einlesen (Kern 1)
void neuEinlesen();                 // im Hintergrund neu einlesen (Karte gewechselt, Knopf in der Weboberfläche)
bool liestEin();
bool eingelesen();                  // mindestens einmal vollständig
uint32_t stand();                   // ändert sich bei jeder Änderung der Liste

int anzahl(Art a);
// Nächstes / voriges Foto der Diashow. false = keine Fotos.
bool naechstesFoto(Info& i, int richtung = 1);
void alsNaechstes(const String& pfad);   // dieses Foto als nächstes zeigen (neu hochgeladen / "am Rahmen zeigen")
void fehlerMerken(const String& pfad);   // Datei ließ sich nicht anzeigen

// Videos (neueste zuerst)
int videoAnzahl();
bool video(int idx, Info& i);

// Für die Weboberfläche
void fuerJeden(std::function<void(const Info&)> fn);
bool finden(const String& pfad, Info& i);

// Änderungen (von der Weboberfläche)
void hinzu(const String& pfad);
bool loeschen(const String& pfad);                   // in den Papierkorb
bool umbenennen(const String& alt, const String& neu);
void papierkorbListe(std::function<void(const String& tag, const String& pfad, uint32_t groesse)> fn);
bool wiederherstellen(const String& tag, const String& pfad);
void papierkorbLeeren(int aelterAlsTage);           // 0 = alles

// Hilfen
String miniPfad(const String& pfad);   // ".rahmen/mini/<pfad ohne Endung>.jpg"
bool pfadErlaubt(const String& pfad, bool zumSchreiben);
String datumText(uint32_t datum, bool mitWochentag = false);   // "24. Dezember 2024"
uint32_t datumAusName(const char* name);                       // 0 = kein Datum im Namen
String titelAusName(const String& pfad);                       // Videotitel (Teil nach Datum/Kennung) oder ""
}  // namespace medien
