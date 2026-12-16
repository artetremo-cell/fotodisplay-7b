#pragma once
// Bedienung am Rahmen: Diashow, Menü, Videos, Anleitung, Zeitplan. Läuft als Task auf Kern 0.
#include <Arduino.h>

namespace ui {
void start();

// Aufträge (aus der Weboberfläche / Konsole), werden im Anzeige-Task ausgeführt
void fotoZeigen(const String& pfad);
void videoAbspielen(const String& pfad);
void aufwecken();                  // wie Antippen
void einstellungenGeaendert();     // Drehung, Reihenfolge, Zeiten …
void neuZeichnen();
void tipp(int x, int y);           // Konsole: Antippen simulieren
void wisch(int richtung);
void updateBeginnt();              // Firmware-Update: Bildschirm dunkel, Video aus
void updateEnde(bool ok);

bool bildschirmAn();
String zustandText();              // "Diashow", "Menü", "aus (Zeitplan)", …
String aktuellesFoto();
}  // namespace ui
