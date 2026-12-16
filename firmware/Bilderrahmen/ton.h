#pragma once
// Ton (vorbereitet): Wiedergabe über einen I2S-Verstärker (z. B. MAX98357A) an frei wählbaren Pins.
// Das Board selbst hat keinen Lautsprecher. Bluetooth-Lautsprecher gehen mit dem ESP32-S3 nicht direkt
// (er kann nur Bluetooth LE, Lautsprecher brauchen klassisches Bluetooth/A2DP) – dafür einen Bluetooth-Sender
// an den Verstärker-/DAC-Ausgang hängen.
// Eingeschaltet wird der Ton in der Weboberfläche (Einstellungen -> Ton), wenn die Pins eingetragen sind.
#include <Arduino.h>

namespace ton {
bool konfiguriert();                 // Ton an + gültige Pins
bool starten(uint32_t rate, uint16_t kanaele, uint16_t bits);
bool aktiv();                        // läuft gerade (Video mit Ton)
void schreiben(const uint8_t* d, size_t n, volatile bool* abbrechen);   // PCM aus dem Video, wartet bei vollem Puffer
void pause(bool an);
void stopp();
void testton();                      // kurzer Ton zum Prüfen der Verkabelung
}  // namespace ton
