#pragma once
// Videos: MJPEG in AVI (so erzeugt die Weboberfläche sie: 800x448, 12 Bilder/s, JPEG je Bild, Ton PCM 16 kHz mono).
// Abspielen: ein Lese-Task holt die Bilder von der Karte, zwei Arbeiter (Kern 0 und Kern 1) dekodieren abwechselnd
// gerade/ungerade Bilder in je einen der drei Bildspeicher und zeigen sie zur richtigen Zeit.
#include <Arduino.h>

namespace video {
struct Kopf {
  uint32_t usProBild = 0, bilder = 0, breite = 0, hoehe = 0;
  bool mjpeg = false;
  uint32_t moviStart = 0, moviEnde = 0;   // Dateiposition der Daten im LIST movi
  uint32_t tonRate = 0;                   // 0 = kein (abspielbarer) Ton
  uint16_t tonKanaele = 0, tonBits = 0;
};
bool kopfLesen(const char* relPfad, Kopf& k);   // relativ zur Karte
bool abspielbar(const Kopf& k);

void start();                       // Tasks anlegen (einmal beim Start)
bool abspielen(const String& relPfad);
void pause(bool an);
bool pausiert();
void stopp();
bool laeuft();                      // spielt oder pausiert
bool zuEnde();                      // lief bis zum Ende durch (einmal abfragbar: setzt sich zurück)
uint32_t positionMs();
uint32_t dauerMs();
uint32_t verworfen();               // ausgelassene Bilder (zu spät)
}  // namespace video
