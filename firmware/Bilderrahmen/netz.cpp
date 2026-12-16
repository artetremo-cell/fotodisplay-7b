// Netzwerk – siehe netz.h
#include "netz.h"
#include "board.h"
#include "einstellungen.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <DNSServer.h>
#include <esp_wifi.h>
#include <esp_sntp.h>
#include <esp_mac.h>
#include <sys/time.h>
#include <freertos/semphr.h>

namespace netz {

static volatile bool istVerbunden = false;
static volatile bool apAn = false;
static uint32_t apSeit = 0, apNutzungBis = 0;
static DNSServer dns;
static String ipText;
static SemaphoreHandle_t mtx;
static volatile bool neuVerbinden = false;
static volatile uint32_t ntpZeit = 0;        // millis() der letzten Internet-Zeit (0 = nie)
static volatile bool ntpJe = false;
static volatile bool browserZeit = false;
static bool mdnsLaeuft = false;
static String suchJson = "[]";
static uint32_t suchZeit = 0;
static volatile bool sucheGewuenscht = false;
static volatile bool nameNeu = false;
void hostnameNeu() { nameNeu = true; }

bool wlanEingestellt() { return einst.ssid[0] != 0; }
bool verbunden() { return istVerbunden; }
String ip() { return istVerbunden ? ipText : String(""); }
int rssi() { return istVerbunden ? WiFi.RSSI() : 0; }

String hostname() {
  String h;
  for (const char* c = einst.name; *c && h.length() < 24; c++) {
    char z = *c;
    if (isalnum((unsigned char)z)) h += (char)tolower(z);
    else if ((z == ' ' || z == '-' || z == '_') && h.length() && !h.endsWith("-")) h += '-';
    // Umlaute (UTF-8) werden ausgelassen
  }
  while (h.endsWith("-")) h.remove(h.length() - 1);
  return h.length() ? h : String("bilderrahmen");
}

String apName() {
  uint8_t m[6];
  esp_read_mac(m, ESP_MAC_WIFI_SOFTAP);
  char b[32];
  snprintf(b, sizeof b, "Bilderrahmen-%02X%02X", m[4], m[5]);
  return b;
}
String apKennwort() { return einst.apKennwort; }
String apAdresse() { return "http://192.168.4.1"; }
bool einrichtungAktiv() { return apAn; }

String adresse() {
  if (istVerbunden) return "http://" + ipText;
  if (apAn) return apAdresse();
  return "";
}

String zustandText() {
  if (!wlanEingestellt()) return apAn ? "Einrichtung läuft" : "Kein WLAN eingestellt";
  if (istVerbunden) {
    int r = WiFi.RSSI();
    const char* q = r > -60 ? "sehr gut" : r > -70 ? "gut" : r > -80 ? "mäßig" : "schwach";
    return "Verbunden mit „" + String(einst.ssid) + "“ (Empfang " + q + ")";
  }
  return "Keine Verbindung zu „" + String(einst.ssid) + "“";
}

// ---------- Zeit ----------
static void zeitSync(struct timeval*) {
  ntpZeit = millis(); if (!ntpZeit) ntpZeit = 1;
  ntpJe = true;
  static bool erstmals = true;
  if (erstmals) { logf("Uhrzeit aus dem Internet übernommen"); erstmals = false; }
}
void zeitzoneSetzen() { setenv("TZ", einst.zeitzone, 1); tzset(); }
bool zeitOk() { return time(nullptr) > 1735689600; }   // nach 1.1.2025
bool zeitVomInternet() { return ntpJe && (millis() - ntpZeit) < 48UL * 3600 * 1000; }
String zeitQuelle() {
  if (zeitVomInternet()) return "Internet";
  if (browserZeit) return "Handy/PC";
  if (zeitOk()) return "intern (seit dem letzten Abgleich)";
  return "unbekannt";
}
void zeitVomBrowser(time_t t) {
  if (t < 1735689600 || zeitVomInternet()) return;
  time_t jetzt = time(nullptr);
  if (zeitOk() && llabs((long long)(t - jetzt)) < 120) return;
  struct timeval tv = {t, 0};
  settimeofday(&tv, nullptr);
  browserZeit = true;
  logf("Uhrzeit vom Browser übernommen");
}

static void ntpStarten() {
  esp_sntp_stop();
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_set_sync_interval(3600 * 1000);   // stündlich
  sntp_set_time_sync_notification_cb(zeitSync);
  esp_sntp_servermode_dhcp(true);            // Zeitserver vom Router (FRITZ!Box) zuerst
  esp_sntp_setservername(0, "pool.ntp.org");
  esp_sntp_setservername(1, "ptbtime1.ptb.de");
  esp_sntp_setservername(2, "time.google.com");
  esp_sntp_init();
  zeitzoneSetzen();
}

// ---------- WLAN ----------
static void verbindenStarten() {
  if (!wlanEingestellt()) return;
  WiFi.disconnect(false, false);
  WiFi.begin(einst.ssid, einst.pw);
  logf("Verbinde mit WLAN „%s“ …", einst.ssid);
}

static void ereignis(arduino_event_id_t e, arduino_event_info_t info) {
  if (e == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    ipText = WiFi.localIP().toString();
    istVerbunden = true;
    logf("WLAN verbunden: %s (%d dBm)", ipText.c_str(), WiFi.RSSI());
  } else if (e == ARDUINO_EVENT_WIFI_STA_DISCONNECTED || e == ARDUINO_EVENT_WIFI_STA_LOST_IP) {
    if (istVerbunden) logf("WLAN getrennt (Grund %d)", e == ARDUINO_EVENT_WIFI_STA_DISCONNECTED ? info.wifi_sta_disconnected.reason : 0);
    istVerbunden = false;
  }
}

void einrichtenStarten() {
  if (apAn) { apNutzungBis = millis() + 30 * 60 * 1000; return; }
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  WiFi.softAP(apName().c_str(), einst.apKennwort, 6, 0, 4);
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", IPAddress(192, 168, 4, 1));
  apAn = true;
  apSeit = millis();
  apNutzungBis = millis() + 30 * 60 * 1000;
  logf("Einrichtungs-WLAN „%s“ an (Kennwort steht auf dem Bildschirm)", apName().c_str());
}

void einrichtenBeenden() {
  if (!apAn) return;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apAn = false;
  logf("Einrichtungs-WLAN aus");
  if (wlanEingestellt() && !istVerbunden) verbindenStarten();
}

void wlanSetzen(const String& ssid, const String& pw) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  strlcpy(einst.ssid, ssid.c_str(), sizeof einst.ssid);
  strlcpy(einst.pw, pw.c_str(), sizeof einst.pw);
  einstSpeichern();
  xSemaphoreGive(mtx);
  neuVerbinden = true;
}

String suchergebnisJson() {
  if (millis() - suchZeit > 20000 || suchZeit == 0) {
    sucheGewuenscht = true;
    for (int i = 0; i < 100 && sucheGewuenscht; i++) delay(100);
  }
  xSemaphoreTake(mtx, portMAX_DELAY);
  String s = suchJson;
  xSemaphoreGive(mtx);
  return s;
}

static String jsonText(const String& s) {
  String o = "\"";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += c;
  }
  return o + "\"";
}

static void suchen() {
  int n = WiFi.scanNetworks(false, false, false, 200);
  String s = "[";
  std::vector<String> gesehen;
  for (int i = 0; i < n; i++) {
    String id = WiFi.SSID(i);
    if (!id.length()) continue;
    bool doppelt = false;
    for (auto& g : gesehen) if (g == id) doppelt = true;   // stärkster zuerst (Liste ist nach Signal sortiert)
    if (doppelt) continue;
    gesehen.push_back(id);
    if (s.length() > 1) s += ",";
    s += "{\"ssid\":" + jsonText(id) + ",\"rssi\":" + String(WiFi.RSSI(i)) + ",\"offen\":" +
         (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "true" : "false") + "}";
  }
  s += "]";
  WiFi.scanDelete();
  xSemaphoreTake(mtx, portMAX_DELAY);
  suchJson = s;
  suchZeit = millis();
  xSemaphoreGive(mtx);
}

static void netzTask(void*) {
  uint32_t getrenntSeit = millis(), letzterVersuch = millis(), letzteRoam = millis();
  uint32_t pause = 15000;
  bool warVerbunden = false;
  for (;;) {
    if (apAn) dns.processNextRequest();
    uint32_t jetzt = millis();
    if (sucheGewuenscht) { suchen(); sucheGewuenscht = false; }
    if (nameNeu) {
      nameNeu = false;
      WiFi.setHostname(hostname().c_str());
      if (mdnsLaeuft) MDNS.end();
      mdnsLaeuft = istVerbunden && MDNS.begin(hostname().c_str());
      if (mdnsLaeuft) MDNS.addService("http", "tcp", 80);
      logf("Netzwerkname: %s.local", hostname().c_str());
    }
    if (neuVerbinden) {
      neuVerbinden = false;
      WiFi.setHostname(hostname().c_str());
      verbindenStarten();
      letzterVersuch = jetzt; getrenntSeit = jetzt; pause = 15000;
    }
    if (istVerbunden) {
      if (!warVerbunden) {
        warVerbunden = true;
        pause = 15000;
        if (mdnsLaeuft) MDNS.end();
        mdnsLaeuft = MDNS.begin(hostname().c_str());
        if (mdnsLaeuft) MDNS.addService("http", "tcp", 80);
        esp_sntp_restart();
        // Einrichtung abgeschlossen: Einrichtungs-WLAN noch 3 Minuten (damit das Handy die Erfolgsmeldung sieht)
        if (apAn) apNutzungBis = min(apNutzungBis, jetzt + 3 * 60 * 1000);
      }
      getrenntSeit = jetzt;
      // Schwacher Empfang: stärkeren Zugangspunkt desselben Netzes suchen (Mesh/Repeater)
      if (jetzt - letzteRoam > 180000) {
        letzteRoam = jetzt;
        int r = WiFi.RSSI();
        if (r < -78 && !apAn) {
          int n = WiFi.scanNetworks(false, false, false, 120), best = -1;
          for (int i = 0; i < n; i++)
            if (WiFi.SSID(i) == einst.ssid && WiFi.RSSI(i) >= r + 8 && (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best))) best = i;
          if (best >= 0) {
            uint8_t bssid[6]; memcpy(bssid, WiFi.BSSID(best), 6);
            int kanal = WiFi.channel(best);
            logf("WLAN schwach (%d dBm), wechsle zu stärkerem Zugangspunkt (%d dBm)", r, WiFi.RSSI(best));
            WiFi.scanDelete();
            WiFi.disconnect(false, false);
            WiFi.begin(einst.ssid, einst.pw, kanal, bssid);
          } else WiFi.scanDelete();
        }
      }
      // Zeit: ohne Abgleich seit 3 h -> SNTP neu anstoßen
      if (ntpJe && jetzt - ntpZeit > 3UL * 3600 * 1000) { esp_sntp_restart(); ntpZeit = jetzt - 2UL * 3600 * 1000; }
    } else {
      if (warVerbunden) { warVerbunden = false; getrenntSeit = jetzt; letzterVersuch = jetzt; }
      if (wlanEingestellt() && jetzt - letzterVersuch > pause) {
        letzterVersuch = jetzt;
        // nach 10 min ohne Verbindung den WLAN-Treiber komplett neu starten (Selbstheilung)
        if (jetzt - getrenntSeit > 10UL * 60 * 1000) {
          logf("WLAN seit %lu min weg – starte WLAN neu", (unsigned long)((jetzt - getrenntSeit) / 60000));
          bool ap = apAn;
          if (ap) { dns.stop(); apAn = false; }
          WiFi.mode(WIFI_OFF);
          delay(500);
          WiFi.mode(ap ? WIFI_AP_STA : WIFI_STA);
          if (ap) einrichtenStarten();
          getrenntSeit = jetzt;
        }
        verbindenStarten();
        pause = min(pause * 2, (uint32_t)120000);   // 15 s, 30 s, 60 s, dann alle 2 min
      }
    }
    // Einrichtungs-WLAN nach Ablauf schließen (nur wenn ein WLAN eingestellt ist)
    if (apAn && wlanEingestellt() && (int32_t)(jetzt - apNutzungBis) > 0 && WiFi.softAPgetStationNum() == 0) einrichtenBeenden();
    if (apAn && WiFi.softAPgetStationNum() > 0) apNutzungBis = max(apNutzungBis, jetzt + 5 * 60 * 1000);
    vTaskDelay(pdMS_TO_TICKS(apAn ? 10 : 200));
  }
}

void start() {
  mtx = xSemaphoreCreateMutex();
  zeitzoneSetzen();
  WiFi.persistent(false);
  WiFi.onEvent(ereignis);
  WiFi.setHostname(hostname().c_str());
  WiFi.mode(WIFI_STA);
  esp_wifi_set_country_code("DE", true);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  ntpStarten();
  if (wlanEingestellt()) verbindenStarten();
  else einrichtenStarten();
  xTaskCreatePinnedToCore(netzTask, "netz", 6144, nullptr, 2, nullptr, 1);
}

}  // namespace netz
