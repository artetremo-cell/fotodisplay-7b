// Fotodisplay 7" – digitaler Bilderrahmen mit Videos für das ESP32-S3-Touch-LCD-7B (Waveshare bzw. baugleich, 1024x600)
//
// - Diashow aller Fotos der SD-Karte (zufällig oder nach Datum), Antippen = großes Menü, Videos auswählen und abspielen
// - Zeitplan (Standard 6:00–21:30), Uhrzeit aus dem Internet; außerhalb dunkel, Antippen = 10 Minuten an
// - Weboberfläche im Heimnetz (Handy, Tablet, PC): Fotos/Videos hinzufügen, ansehen, löschen (Papierkorb),
//   Einstellungen, WLAN, Anleitung. Fotos und Videos werden im Browser aufbereitet (HEIC, PNG, MP4, MOV …)
// - Selbstheilung: WLAN/Zeit/Karte werden laufend geprüft und neu verbunden, nächtliche Wartung, Update-Rückfall
//
// Aufbau: board (Hardware), jpeg, medien (Karte), video, ton, netz, web, ui (Bedienung am Rahmen), einstellungen.
// Lizenz: MIT (siehe LICENSE). Schriften: DejaVu (freie Lizenz).
#include "board.h"
#include "einstellungen.h"
#include "medien.h"
#include "video.h"
#include "jpeg.h"
#include "lotto.h"
#include "netz.h"
#include "web.h"
#include "ui.h"
#include "ton.h"
#include "version.h"
#include <esp_ota_ops.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

SET_LOOP_TASK_STACK_SIZE(8 * 1024);
volatile const char* fwKennung = FW_KENNUNG;   // muss in der Datei stehen (Update-Prüfung)

namespace ui { extern volatile uint8_t stelle; }
static RTC_NOINIT_ATTR uint32_t waechterStelle;   // überlebt den Wächter-Neustart
extern "C" void esp_task_wdt_isr_user_handler(void) { waechterStelle = 0xA5A50000u | ui::stelle; }
static const char* startGrund() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "Strom an";
    case ESP_RST_SW: return "Neustart";
    case ESP_RST_PANIC: return "ABSTURZ";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "WÄCHTER";
    case ESP_RST_BROWNOUT: return "STROM ZU SCHWACH";
    case ESP_RST_USB: return "USB";
    default: return "anderer";
  }
}

void setup() {
  Serial.begin(115200);
  Serial0.begin(115200);
  delay(50);
  einstLaden();
  netz::zeitzoneSetzen();   // Protokoll gleich in Ortszeit
  logf("Fotodisplay %s startet (%s)", FW_VERSION, startGrund());
  if (fwKennung[0] != 'F') logf("?");
  if ((waechterStelle & 0xFFFF0000u) == 0xA5A50000u && esp_reset_reason() == ESP_RST_TASK_WDT)
    logf("Wächter: die Anzeige hing an Stelle %u", (unsigned)(waechterStelle & 0xFF));
  waechterStelle = 0;
  // Hardware im Task auf Kern 0 starten: der Panel-Interrupt läuft dann dort
  static volatile bool fertig = false;
  xTaskCreatePinnedToCore([](void*) { board::start(); fertig = true; vTaskDelete(nullptr); }, "start", 8192, nullptr, 5, nullptr, 0);
  while (!fertig) delay(5);
  board::drehen(einst.gedreht);
  board::sdStart();
  medien::start();
  video::start();
  netz::start();
  web::start();
  ui::start();
  lotto::start();
  logf("PSRAM frei %u KB, intern frei %u KB", heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024,
       heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
}

// ---------- Konsole (Entwicklung/Fehlersuche über USB) ----------
static void bildSenden() {
  const uint16_t* fb = board::vorderpuffer();
  Serial.setTxTimeoutMs(3000);   // nicht verwerfen, wenn der PC kurz langsamer liest
  Serial.printf("\n#BILD %d %d\n", BREITE, HOEHE);
  Serial.flush();
  const uint8_t* p = (const uint8_t*)fb;
  size_t n = BREITE * HOEHE * 2;
  size_t i = 0;
  uint32_t start = millis();
  while (i < n && millis() - start < 60000) {   // USB-CDC verwirft bei vollem Puffer: wiederholen, bis alles raus ist
    size_t w = Serial.write(p + i, min((size_t)4096, n - i));
    if (!w) delay(2);
    i += w;
  }
  Serial.flush();
  Serial.printf("\n#ENDE\n");
  Serial.setTxTimeoutMs(100);
}

static void befehl(String z) {
  z.trim();
  int sp = z.indexOf(' ');
  String b = sp < 0 ? z : z.substring(0, sp), a = sp < 0 ? "" : z.substring(sp + 1);
  if (b == "info") {
    logf("Version %s, %s, Anzeige: %s, Foto: %s", FW_VERSION, netz::zustandText().c_str(), ui::zustandText().c_str(), ui::aktuellesFoto().c_str());
    logf("Fotos %d, Videos %d, unpassend %d, Karte %s, Zeit %s", medien::anzahl(medien::FOTO), medien::anzahl(medien::VIDEO),
         medien::anzahl(medien::UNPASSEND), board::sdOk() ? "ok" : "fehlt", netz::zeitQuelle().c_str());
    logf("PSRAM frei %u KB (größter Block %u KB), intern frei %u KB (größter Block %u KB, Minimum %u KB)",
         heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024, heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024,
         heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024, heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024,
         heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024);
  } else if (b == "aufgaben") {
    // Stapel-Reserven aller Tasks (kleinster Rest seit Start)
    TaskStatus_t t[30];
    UBaseType_t n = uxTaskGetSystemState(t, 30, nullptr);
    for (UBaseType_t i = 0; i < n; i++) logf("  %-16s Kern %d  Rest %u Byte", t[i].pcTaskName, (int)t[i].xCoreID, (unsigned)t[i].usStackHighWaterMark);
  } else if (b == "bild") bildSenden();
  else if (b == "tipp") { int x = a.toInt(), y = a.substring(a.indexOf(' ') + 1).toInt(); ui::tipp(x, y); }
  else if (b == "wisch") ui::wisch(a.toInt() >= 0 ? 1 : -1);
  else if (b == "foto") ui::fotoZeigen(a);
  else if (b == "video") ui::videoAbspielen(a);
  else if (b == "wecken") ui::aufwecken();
  else if (b == "einlesen") medien::neuEinlesen();
  else if (b == "neustart") esp_restart();
  else if (b == "wlan") { int t = a.indexOf('|'); if (t > 0) netz::wlanSetzen(a.substring(0, t), a.substring(t + 1)); }
  else if (b == "einrichten") netz::einrichtenStarten();
  else if (b == "zeit") { time_t t = time(nullptr); logf("Zeit %s, %s", ctime(&t), netz::zeitQuelle().c_str()); }
  else if (b == "log") konsole.print(protokoll());
  else if (b == "ton") ton::testton();
  else if (b.length()) logf("Befehle: info, bild, tipp x y, wisch 1|-1, foto <pfad>, video <pfad>, wecken, einlesen, wlan ssid|pw, einrichten, zeit, log, ton, neustart");
}

void loop() {
  static String zeile;
  int c;
  while ((c = konsole.lesen()) >= 0) {
    if (c == '\n' || c == '\r') { if (zeile.length()) befehl(zeile); zeile = ""; }
    else if (zeile.length() < 300) zeile += (char)c;
  }
  delay(20);
}
