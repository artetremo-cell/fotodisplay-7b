// Einstellungen – siehe einstellungen.h. Gespeichert als ein Blob mit Versionskennung in NVS ("rahmen"/"e").
#include "einstellungen.h"
#include "board.h"
#include <Preferences.h>
#include <esp_random.h>
#include "SHA2Builder.h"

Einstellungen einst;
static Einstellungen gespeichert;
static constexpr uint32_t KENNUNG = 0x52414831;   // "RAH1" – bei Strukturänderung erhöhen + umziehen

String sha256Hex(const String& s) {
  SHA256Builder h;
  h.begin();
  h.add((const uint8_t*)s.c_str(), s.length());
  h.calculate();
  return h.toString();
}

void einstLaden() {
  Preferences p;
  bool neu = false;
  if (p.begin("rahmen", true)) {
    uint32_t k = p.getUInt("k", 0);
    if (k == KENNUNG && p.getBytesLength("e") == sizeof(Einstellungen)) p.getBytes("e", &einst, sizeof einst);
    else neu = true;
    p.end();
  } else neu = true;
  // Zeichenketten immer abschließen (falls der Speicher beschädigt war)
  einst.name[32] = einst.ssid[32] = einst.pw[64] = einst.kennwortHash[64] = einst.apKennwort[8] = einst.zeitzone[47] = 0;
  if (!einst.name[0]) strcpy(einst.name, "Bilderrahmen");
  if (!einst.zeitzone[0]) strcpy(einst.zeitzone, "CET-1CEST,M3.5.0,M10.5.0/3");
  if (einst.anMin >= 1440) einst.anMin = 360;
  if (einst.ausMin >= 1440) einst.ausMin = 1290;
  if (einst.dauerS < 5 || einst.dauerS > 3600) einst.dauerS = 20;
  if (einst.wachMin < 1 || einst.wachMin > 120) einst.wachMin = 10;
  if (einst.menueMin < 1 || einst.menueMin > 30) einst.menueMin = 2;
  if (einst.reihenfolge > 2) einst.reihenfolge = 0;
  if (einst.lautstaerke > 100) einst.lautstaerke = 70;
  bool leer = true;
  for (uint8_t b : einst.geheim) if (b) leer = false;
  if (leer) { esp_fill_random(einst.geheim, sizeof einst.geheim); neu = true; }
  if (strlen(einst.apKennwort) != 8) {
    for (int i = 0; i < 8; i++) einst.apKennwort[i] = '0' + esp_random() % 10;   // nur Ziffern: leicht abzutippen
    einst.apKennwort[8] = 0;
    neu = true;
  }
  if (neu) { memset(&gespeichert, 0xFF, sizeof gespeichert); einstSpeichern(); }
  else gespeichert = einst;
}

bool einstSpeichern() {
  if (!memcmp(&gespeichert, &einst, sizeof einst)) return true;
  Preferences p;
  if (!p.begin("rahmen", false)) { logf("Einstellungen: NVS nicht verfügbar"); return false; }
  bool ok = p.putBytes("e", &einst, sizeof einst) == sizeof einst && p.putUInt("k", KENNUNG);
  p.end();
  if (ok) gespeichert = einst;
  logf("Einstellungen %s", ok ? "gespeichert" : "NICHT gespeichert");
  return ok;
}
