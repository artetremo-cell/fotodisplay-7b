#pragma once
// Einstellungen im Flash (NVS). Bleiben beim Kartentausch und bei Firmware-Updates erhalten.
#include <Arduino.h>

struct Einstellungen {
  char name[33] = "Bilderrahmen";      // Anzeigename (auch Netzwerkname: bilderrahmen.local)
  char ssid[33] = "";                  // WLAN
  char pw[65] = "";
  bool timerAn = true;                 // Zeitplan aktiv (sonst immer an)
  uint16_t anMin = 6 * 60;             // Einschalten (Minuten nach Mitternacht)
  uint16_t ausMin = 21 * 60 + 30;      // Ausschalten
  uint8_t reihenfolge = 0;             // 0 = zufällig, 1 = nach Datum (alt -> neu), 2 = nach Datum (neu -> alt)
  uint16_t dauerS = 20;                // Anzeigedauer je Foto in Sekunden
  uint8_t wachMin = 10;                // nach Antippen außerhalb der Zeiten so lange an
  uint8_t menueMin = 2;                // Menüs blenden sich nach dieser Zeit aus
  bool gedreht = false;                // Bild um 180° drehen
  bool uhrZeigen = false;              // kleine Uhr unten rechts im Foto
  bool datumZeigen = false;            // Aufnahmedatum unten links im Foto
  char kennwortHash[65] = "";          // SHA-256 (hex) des Kennworts; leer = kein Kennwort
  char apKennwort[9] = "";             // Kennwort des Einrichtungs-WLANs (wird einmal erzeugt)
  uint8_t geheim[32] = {};             // für Anmelde-Sitzungen (wird einmal erzeugt)
  // Ton (vorbereitet für einen I2S-Verstärker, z. B. MAX98357A)
  bool tonAn = false;
  uint8_t lautstaerke = 70;            // 0..100
  int8_t pinBclk = -1, pinLrc = -1, pinDout = -1;
  char zeitzone[48] = "CET-1CEST,M3.5.0,M10.5.0/3";   // Deutschland
  // --- ab hier neue Felder immer HINTEN anfügen (ältere Einstellungen werden dann übernommen) ---
  // Bitcoin-Lotto: rechnet nur, wenn der Bildschirm dunkel ist (Solo-Mining, Gewinn an diese Adresse)
  bool lottoAn = false;
  char lottoAdresse[100] = "";
  char lottoPool[64] = "public-pool.io";
  uint16_t lottoPort = 21496;
};

extern Einstellungen einst;
void einstLaden();
bool einstSpeichern();              // schreibt nur geänderte Werte (Flash schonen, Flackern vermeiden)
String sha256Hex(const String& s);
