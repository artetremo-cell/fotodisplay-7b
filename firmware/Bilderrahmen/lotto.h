#pragma once
// Bitcoin-Lotto: Solo-Mining, nur solange der Bildschirm dunkel ist (Ruhezeit).
// Rechnet mit der SHA-Hardware auf Kern 1 (~230 000 Versuche/s). Ein Treffer wäre ein ganzer Block –
// sehr unwahrscheinlich, deshalb "Lotto". Ein Gewinn ginge direkt an die eingestellte Bitcoin-Adresse.
#include <Arduino.h>

namespace lotto {
void start();
bool adresseGueltig(const char* a);   // mit Prüfsumme (bc1… Bech32/Bech32m, 1…/3… Base58Check)

struct Stand {
  bool laeuft = false;        // rechnet gerade
  bool verbunden = false;     // mit dem Pool verbunden
  uint64_t lose = 0;          // Versuche insgesamt
  uint64_t loseNacht = 0;     // Versuche in der letzten/aktuellen Ruhezeit
  double beste = 0;           // bester Versuch (Schwierigkeit)
  double netz = 0;            // nötige Schwierigkeit für einen Block
  double pool = 0;            // Schwierigkeit für Anteile beim Pool
  uint32_t angenommen = 0, abgelehnt = 0;
  float khs = 0;              // tausend Versuche pro Sekunde
  bool gewonnen = false;
  bool hardwareOk = true;
  String zustand;             // kurz, deutsch
};
Stand stand();
void zuruecksetzen();          // neue Adresse: Zählung neu beginnen
String menueText();            // eine Zeile für das Menü am Rahmen ("" = nichts zeigen)
String zahlText(uint64_t n);   // "12,3 Milliarden"
}  // namespace lotto
