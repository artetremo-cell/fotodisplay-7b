#pragma once
// Board: ESP32-S3-Touch-LCD-7B (Waveshare bzw. baugleicher diymore-Nachbau)
// 1024x600 RGB-Panel, GT911-Touch, IO-Expander 0x24 (Licht, Touch-Reset, SD-CS), RTC PCF85063 (0x51), SD per SPI.
#define LGFX_USE_V1
#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <time.h>

constexpr int BREITE = 1024, HOEHE = 600;

// ---------- Konsole auf beiden USB-Buchsen (native USB = Serial, UART-Buchse = Serial0) ----------
struct Konsole : public Print {
  size_t write(uint8_t b) override;
  size_t write(const uint8_t* d, size_t n) override;
  int lesen();
};
extern Konsole konsole;
void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));   // mit Zeitstempel, auch ins Protokoll
String protokoll();                                                        // letzte Meldungen (für die Weboberfläche)

namespace board {
void start();                      // I2C, Expander, Touch, Panel (Licht bleibt aus)

// ---------- Anzeige (drei Bildspeicher im PSRAM; gezeichnet wird immer in einen unsichtbaren) ----------
extern LGFX_Sprite anzeige;        // zeichnet in den Hinterpuffer
uint16_t* hinterpuffer();
uint16_t* vorderpuffer();          // gerade sichtbar
void zeigen();                     // Hinterpuffer beim nächsten Bildwechsel zeigen, nächsten unsichtbaren wählen
void sichtbarNachHinten();         // sichtbares Bild in den Hinterpuffer kopieren (zum Überzeichnen)
// für das Video (zwei Kerne dekodieren in je einen Puffer):
uint16_t* puffer(int i);           // i = 0..2
int sichtbar();
void zeigeIndex(int i);            // Puffer i zeigen (wartet auf den Bildwechsel)
void licht(bool an);
bool lichtAn();
void pixeltakt(uint32_t hz);       // Video: 20 MHz (mehr Rechenzeit), Update: niedriger, sonst 30 MHz
uint32_t pixeltakt();
void drehen(bool gedreht);         // 180° (Touch wird mitgedreht)
bool gedreht();

// ---------- Touch ----------
struct Finger { int n; int x, y; uint32_t zaehler; };  // Anzahl Finger, erster Finger (Bildschirmkoordinaten)
Finger finger();                   // letzter Stand (ein Task fragt alle 12 ms ab)

// ---------- Uhr-Chip (läuft weiter, solange Strom da ist, mit Knopfzelle auch ohne) ----------
bool rtcLesen(time_t& t);          // false = Chip fehlt oder Zeit ungültig
bool rtcSchreiben(time_t t);
bool rtcDa();

// ---------- SD-Karte (unter /sd) ----------
bool sdStart();                    // (neu) einbinden; true = Karte lesbar
void sdEnde();
bool sdOk();
// Vorrang für die Anzeige: Liest sie gerade ein Foto, lässt der Webserver beim Schreiben kurz den Vortritt
// (sonst schnappt er sich die Karte immer wieder und das Lesen dauert >5 s -> Wächter-Neustart)
void sdVorrang(bool an);
void sdVortrittLassen();
const char* sdLaufwerk();          // "0:" für FatFs-Aufrufe (f_opendir usw.)
bool sdKarteSteckt();             // Karte antwortet (evtl. unlesbares Format)
uint64_t sdGesamt();
uint64_t sdFrei();
bool sdFormatieren();              // FAT32 neu anlegen (löscht alles!)

// ---------- I2C gemeinsam (Touch-Task, RTC, Expander) ----------
void i2cSperren();
void i2cFreigeben();
}  // namespace board
