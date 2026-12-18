// Weboberfläche + Schnittstelle – siehe web.h
//
// Sicherheit (Heimnetz, Bedienung durch Laien):
// - Ändernde Anfragen brauchen den Kopf "X-Rahmen: 1" -> fremde Webseiten können nichts auslösen (CSRF).
// - Nur der eigene Name (bilderrahmen.local / .fritz.box …) oder eine IP-Adresse als Host (gegen DNS-Rebinding).
// - Optional ein Kennwort (Einstellungen); Sitzung = signiertes Cookie, ein Jahr gültig.
// - Dateipfade nur in Fotos/, Videos/, .rahmen/mini/ (Lesen auch DCIM/ und Hauptordner), kein "..".
#include "web.h"
#include "board.h"
#include "medien.h"
#include "netz.h"
#include "ui.h"
#include "ton.h"
#include "einstellungen.h"
#include "version.h"
#include "lotto.h"
#include "web_dateien.h"
#include <esp_http_server.h>
#include <esp_ota_ops.h>
#include <esp_task_wdt.h>
#include <ArduinoJson.h>
#include "SHA2Builder.h"
#include <sys/stat.h>
#include <unistd.h>
#include <lwip/sockets.h>

namespace web {

static httpd_handle_t server = nullptr;
static volatile uint32_t letzteUebertragung = 0;
static volatile bool updateLaeuft = false;
static char* puffer = nullptr;               // Empfangspuffer (der Server arbeitet Anfragen nacheinander ab)
static constexpr size_t PUFFER = 32768;

bool beschaeftigt() { return updateLaeuft || (letzteUebertragung && millis() - letzteUebertragung < 30000); }

// ---------- Hilfen ----------
static String urlDekodieren(const char* s) {
  String o;
  for (; *s; s++) {
    if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
      char h[3] = {s[1], s[2], 0};
      o += (char)strtol(h, nullptr, 16);
      s += 2;
    } else if (*s == '+') o += ' ';
    else o += *s;
  }
  return o;
}

static String param(httpd_req_t* r, const char* name) {
  size_t n = httpd_req_get_url_query_len(r);
  if (!n || n > 1000) return "";
  char* q = (char*)malloc(n + 1);
  if (!q) return "";
  String w;
  if (httpd_req_get_url_query_str(r, q, n + 1) == ESP_OK) {
    char* v = (char*)malloc(n + 1);
    if (v && httpd_query_key_value(q, name, v, n + 1) == ESP_OK) w = urlDekodieren(v);
    free(v);
  }
  free(q);
  return w;
}

static String kopf(httpd_req_t* r, const char* name) {
  size_t n = httpd_req_get_hdr_value_len(r, name);
  if (!n || n > 600) return "";
  String s;
  s.reserve(n + 1);
  char* b = (char*)malloc(n + 1);
  if (b && httpd_req_get_hdr_value_str(r, name, b, n + 1) == ESP_OK) s = b;
  free(b);
  return s;
}

static String jsonText(const String& s) {
  String o = "\"";
  o.reserve(s.length() + 2);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += c;
  }
  return o + "\"";
}

static esp_err_t antwort(httpd_req_t* r, int code, const String& json) {
  const char* st = code == 200 ? "200 OK" : code == 400 ? "400 Bad Request" : code == 401 ? "401 Unauthorized"
                 : code == 403 ? "403 Forbidden" : code == 404 ? "404 Not Found" : code == 409 ? "409 Conflict"
                 : code == 413 ? "413 Payload Too Large" : code == 507 ? "507 Insufficient Storage" : "500 Internal Server Error";
  httpd_resp_set_status(r, st);
  httpd_resp_set_type(r, "application/json; charset=utf-8");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  return httpd_resp_send(r, json.c_str(), json.length());
}
static esp_err_t fehler(httpd_req_t* r, int code, const char* text) { return antwort(r, code, "{\"fehler\":" + jsonText(text) + "}"); }
static esp_err_t ok(httpd_req_t* r) { return antwort(r, 200, "{\"ok\":true}"); }

static bool koerperLesen(httpd_req_t* r, String& s, size_t max = 16384) {
  if (r->content_len > max) return false;
  s = "";
  s.reserve(r->content_len + 1);
  size_t rest = r->content_len;
  char b[512];
  while (rest) {
    int n = httpd_req_recv(r, b, min(rest, sizeof b));
    if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (n <= 0) return false;
    s.concat(b, n);
    rest -= n;
  }
  return true;
}

// ---------- Zugang ----------
static bool hostOk(httpd_req_t* r) {
  String h = kopf(r, "Host");
  int dp = h.lastIndexOf(':');
  if (dp > 0 && h.indexOf(']') < 0) h = h.substring(0, dp);
  h.toLowerCase();
  if (!h.length()) return true;
  bool ip = true;
  for (char c : h) if (!isdigit((unsigned char)c) && c != '.') ip = false;
  if (ip) return true;
  String n = netz::hostname();
  return h == n || h.startsWith(n + ".");
}

static String sitzungsSignatur(uint32_t ablauf) {
  // HMAC-SHA256(geheim, ablauf|kennwortHash) – ein neues Kennwort macht alte Sitzungen ungültig
  uint8_t mac[32];
  char daten[96];
  snprintf(daten, sizeof daten, "%08lx|%s", (unsigned long)ablauf, einst.kennwortHash);
  uint8_t k[64] = {};
  memcpy(k, einst.geheim, sizeof einst.geheim);
  uint8_t ip[64], op[64];
  for (int i = 0; i < 64; i++) { ip[i] = k[i] ^ 0x36; op[i] = k[i] ^ 0x5c; }
  SHA256Builder h1;
  h1.begin(); h1.add(ip, 64); h1.add((const uint8_t*)daten, strlen(daten)); h1.calculate();
  uint8_t innen[32];
  h1.getBytes(innen);
  SHA256Builder h2;
  h2.begin(); h2.add(op, 64); h2.add(innen, 32); h2.calculate();
  h2.getBytes(mac);
  char hex[65];
  for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", mac[i]);
  return hex;
}

// Über das Einrichtungs-WLAN des Rahmens verbunden? Dessen Kennwort steht nur auf dem Bildschirm –
// wer es hat, steht vor dem Rahmen und darf auch ohne Seiten-Kennwort hinein (z. B. Kennwort vergessen).
static bool perEinrichtung(httpd_req_t* r) {
  if (!netz::einrichtungAktiv()) return false;
  struct sockaddr_storage a = {};
  socklen_t l = sizeof a;
  if (getsockname(httpd_req_to_sockfd(r), (struct sockaddr*)&a, &l) != 0) return false;
  uint32_t ip = 0;
  if (a.ss_family == AF_INET) ip = ((struct sockaddr_in*)&a)->sin_addr.s_addr;
  else if (a.ss_family == AF_INET6) {
    const uint8_t* b = ((struct sockaddr_in6*)&a)->sin6_addr.s6_addr;
    static const uint8_t v4[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (memcmp(b, v4, 12) == 0) memcpy(&ip, b + 12, 4);
  }
  return ip == PP_HTONL(LWIP_MAKEU32(192, 168, 4, 1));
}

static bool angemeldet(httpd_req_t* r) {
  if (!einst.kennwortHash[0]) return true;
  if (perEinrichtung(r)) return true;
  String c = kopf(r, "Cookie");
  int p = c.indexOf("rahmen=");
  if (p < 0) return false;
  String t = c.substring(p + 7);
  int e = t.indexOf(';');
  if (e >= 0) t = t.substring(0, e);
  int punkt = t.indexOf('.');
  if (punkt != 8) return false;
  uint32_t ablauf = strtoul(t.substring(0, 8).c_str(), nullptr, 16);
  // ohne bekannte Uhrzeit wird der Ablauf nicht geprüft (Signatur schon)
  if (netz::zeitOk() && (uint32_t)time(nullptr) > ablauf) return false;
  String soll = sitzungsSignatur(ablauf);
  String ist = t.substring(9);
  if (ist.length() != soll.length()) return false;
  uint8_t d = 0;
  for (size_t i = 0; i < soll.length(); i++) d |= soll[i] ^ ist[i];
  return d == 0;
}

// gemeinsame Prüfung: aendernd = POST/PUT (CSRF-Kopf nötig)
static bool zugang(httpd_req_t* r, bool aendernd, bool anmeldungNoetig = true) {
  if (!hostOk(r)) { fehler(r, 403, "Unbekannter Hostname"); return false; }
  if (aendernd && kopf(r, "X-Rahmen") != "1") { fehler(r, 403, "Anfrage abgelehnt"); return false; }
  if (anmeldungNoetig && !angemeldet(r)) { fehler(r, 401, "Bitte anmelden"); return false; }
  return true;
}

// ---------- Statische Dateien ----------
static esp_err_t statisch(httpd_req_t* r) {
  String uri = r->uri;
  int q = uri.indexOf('?');
  if (q >= 0) uri = uri.substring(0, q);
  if (uri == "/" || uri == "/anleitung" || uri == "/einstellungen" || uri == "/hochladen") uri = "/index.html";
  // Einrichtungs-WLAN: alle fremden Adressen (Handy-Prüfseiten) auf die Startseite umleiten
  if (netz::einrichtungAktiv() && !hostOk(r)) {
    httpd_resp_set_status(r, "302 Found");
    httpd_resp_set_hdr(r, "Location", "http://192.168.4.1/");
    return httpd_resp_send(r, nullptr, 0);
  }
  for (int i = 0; i < WEB_ANZAHL; i++) {
    const WebDatei& d = WEB_DATEIEN[i];
    if (uri != d.pfad) continue;
    if (kopf(r, "If-None-Match") == d.etag) {
      httpd_resp_set_status(r, "304 Not Modified");
      return httpd_resp_send(r, nullptr, 0);
    }
    httpd_resp_set_type(r, d.typ);
    httpd_resp_set_hdr(r, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(r, "ETag", d.etag);
    httpd_resp_set_hdr(r, "Cache-Control", "no-cache");
    // in Stücken senden (große Dateien wie der HEIC-Dekoder)
    size_t pos = 0;
    while (pos < d.laenge) {
      size_t n = min((size_t)16384, d.laenge - pos);
      if (httpd_resp_send_chunk(r, (const char*)d.daten + pos, n) != ESP_OK) return ESP_FAIL;
      pos += n;
    }
    return httpd_resp_send_chunk(r, nullptr, 0);
  }
  if (netz::einrichtungAktiv()) {
    httpd_resp_set_status(r, "302 Found");
    httpd_resp_set_hdr(r, "Location", "/");
    return httpd_resp_send(r, nullptr, 0);
  }
  return fehler(r, 404, "Nicht gefunden");
}

// ---------- Dateien von der Karte ----------
static const char* typVon(const String& p) {
  String l = p; l.toLowerCase();
  if (l.endsWith(".jpg") || l.endsWith(".jpeg") || l.endsWith(".jpe") || l.endsWith(".jfif")) return "image/jpeg";
  if (l.endsWith(".png")) return "image/png";
  if (l.endsWith(".heic") || l.endsWith(".heif")) return "image/heic";
  if (l.endsWith(".webp")) return "image/webp";
  if (l.endsWith(".gif")) return "image/gif";
  if (l.endsWith(".mp4") || l.endsWith(".m4v")) return "video/mp4";
  if (l.endsWith(".mov")) return "video/quicktime";
  if (l.endsWith(".avi")) return "video/x-msvideo";
  return "application/octet-stream";
}

static esp_err_t dateiSenden(httpd_req_t* r) {
  if (!zugang(r, false)) return ESP_OK;
  String pfad = urlDekodieren(r->uri + 3);   // "/d/..."
  int q = pfad.indexOf('?');
  if (q >= 0) pfad = pfad.substring(0, q);
  if (!medien::pfadErlaubt(pfad, false)) return fehler(r, 403, "Pfad nicht erlaubt");
  String voll = "/sd/" + pfad;
  struct stat st;
  if (stat(voll.c_str(), &st) != 0) return fehler(r, 404, "Datei nicht gefunden");
  char etag[40];
  snprintf(etag, sizeof etag, "\"%lx-%lx\"", (unsigned long)st.st_size, (unsigned long)st.st_mtime);
  if (kopf(r, "If-None-Match") == etag) {
    httpd_resp_set_status(r, "304 Not Modified");
    return httpd_resp_send(r, nullptr, 0);
  }
  FILE* f = fopen(voll.c_str(), "rb");
  if (!f) return fehler(r, 500, "Datei nicht lesbar");
  httpd_resp_set_type(r, typVon(pfad));
  httpd_resp_set_hdr(r, "ETag", etag);
  httpd_resp_set_hdr(r, "Cache-Control", "no-cache");
  String dl;
  if (param(r, "laden") == "1") {
    String name = pfad.substring(pfad.lastIndexOf('/') + 1);
    dl = "attachment; filename=\"" + name + "\"";
    httpd_resp_set_hdr(r, "Content-Disposition", dl.c_str());
  }
  size_t n;
  esp_err_t e = ESP_OK;
  for (;;) {
    board::sdVortrittLassen();
    if ((n = fread(puffer, 1, PUFFER, f)) == 0) break;
    if ((e = httpd_resp_send_chunk(r, puffer, n)) != ESP_OK) break;
  }
  fclose(f);
  if (e == ESP_OK) httpd_resp_send_chunk(r, nullptr, 0);
  return e;
}

// ---------- Status ----------
static esp_err_t status(httpd_req_t* r) {
  if (!hostOk(r)) return fehler(r, 403, "Unbekannter Hostname");
  bool an = angemeldet(r);
  String s = "{\"name\":" + jsonText(einst.name) + ",\"version\":\"" FW_VERSION "\",\"kennwort\":" +
             (einst.kennwortHash[0] ? "true" : "false") + ",\"angemeldet\":" + (an ? "true" : "false");
  if (an) {
    time_t t = time(nullptr);
    s += ",\"zeit\":" + String((uint32_t)t) + ",\"zeitOk\":" + (netz::zeitOk() ? "true" : "false") +
         ",\"zeitQuelle\":" + jsonText(netz::zeitQuelle());
    s += ",\"karte\":" + String(board::sdOk() ? "\"ok\"" : board::sdKarteSteckt() ? "\"unlesbar\"" : "\"fehlt\"");
    if (board::sdOk()) s += ",\"frei\":" + String((uint64_t)board::sdFrei()) + ",\"gesamt\":" + String((uint64_t)board::sdGesamt());
    s += ",\"fotos\":" + String(medien::anzahl(medien::FOTO)) + ",\"videos\":" + String(medien::anzahl(medien::VIDEO)) +
         ",\"unpassend\":" + String(medien::anzahl(medien::UNPASSEND)) + ",\"liestEin\":" + (medien::liestEin() ? "true" : "false") +
         ",\"stand\":" + String(medien::stand());
    s += ",\"wlan\":" + jsonText(netz::zustandText()) + ",\"ssid\":" + jsonText(einst.ssid) + ",\"ip\":" + jsonText(netz::ip()) +
         ",\"rssi\":" + String(netz::rssi()) + ",\"einrichtung\":" + (netz::einrichtungAktiv() ? "true" : "false") +
         ",\"adresse\":" + jsonText(netz::adresse()) + ",\"hostname\":" + jsonText(netz::hostname());
    s += ",\"anzeige\":" + jsonText(ui::zustandText()) + ",\"foto\":" + jsonText(ui::aktuellesFoto());
    s += ",\"laufzeit\":" + String(millis() / 1000);
    {
      lotto::Stand l = lotto::stand();
      char b[400];
      snprintf(b, sizeof b, ",\"lotto\":{\"an\":%s,\"laeuft\":%s,\"verbunden\":%s,\"lose\":%llu,\"nacht\":%llu,\"beste\":%.6g,"
               "\"netz\":%.6g,\"pool\":%.6g,\"angenommen\":%lu,\"abgelehnt\":%lu,\"khs\":%.1f,\"gewonnen\":%s,\"hardware\":%s",
               einst.lottoAn ? "true" : "false", l.laeuft ? "true" : "false", l.verbunden ? "true" : "false",
               (unsigned long long)l.lose, (unsigned long long)l.loseNacht, l.beste, l.netz, l.pool, (unsigned long)l.angenommen,
               (unsigned long)l.abgelehnt, l.khs, l.gewonnen ? "true" : "false", l.hardwareOk ? "true" : "false");
      s += b;
      s += ",\"zustand\":" + jsonText(l.zustand) + ",\"loseText\":" + jsonText(lotto::zahlText(l.lose)) + "}";
    }
    // Vorgaben für die Aufbereitung im Browser
    s += ",\"fotoFormat\":{\"b\":1024,\"h\":600,\"q\":0.88},\"miniFormat\":{\"b\":320,\"h\":188,\"q\":0.8}";
    s += ",\"videoFormat\":{\"b\":800,\"h\":448,\"fps\":12,\"q\":0.72,\"ton\":16000,\"maxSek\":1200}";
  }
  s += "}";
  return antwort(r, 200, s);
}

// ---------- Liste ----------
static esp_err_t liste(httpd_req_t* r) {
  if (!zugang(r, false)) return ESP_OK;
  httpd_resp_set_type(r, "application/json; charset=utf-8");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  String s = "{\"stand\":" + String(medien::stand()) + ",\"dateien\":[";
  bool erstes = true;
  esp_err_t e = ESP_OK;
  medien::fuerJeden([&](const medien::Info& i) {
    if (e != ESP_OK) return;
    if (!erstes) s += ",";
    erstes = false;
    s += "{\"p\":" + jsonText(i.pfad) + ",\"a\":" + String((int)i.art) + ",\"d\":" + String(i.datum) + ",\"g\":" + String(i.groesse);
    if (i.art == medien::VIDEO || i.dauerMs) s += ",\"ms\":" + String(i.dauerMs);
    if (i.fehler) s += ",\"f\":1";
    s += "}";
    if (s.length() > 3000) { e = httpd_resp_send_chunk(r, s.c_str(), s.length()); s = ""; }
  });
  s += "]}";
  if (e == ESP_OK) e = httpd_resp_send_chunk(r, s.c_str(), s.length());
  if (e == ESP_OK) e = httpd_resp_send_chunk(r, nullptr, 0);
  return e;
}

// ---------- Hochladen (in Stücken, fortsetzbar) ----------
// PUT /api/hochladen?ziel=<pfad>&pos=<n>[&gesamt=<bytes>][&ende=1][&kopf=1][&ersetzen=1]
//   pos = Stelle in der Datei; ohne kopf muss pos == bisherige Größe sein (Anhängen). kopf=1 überschreibt
//   innerhalb der Datei (AVI-Kopf am Schluss nachtragen). ende=1: Datei fertig -> umbenennen und aufnehmen.
//   Antwort enthält "groesse" (bisher angekommen) – damit setzt der Browser nach einem Abbruch fort.
static esp_err_t hochladen(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  if (!board::sdOk()) return fehler(r, 409, "Keine lesbare Speicherkarte");
  String ziel = param(r, "ziel");
  if (!medien::pfadErlaubt(ziel, true)) return fehler(r, 403, "Zielpfad nicht erlaubt");
  String lz = ziel; lz.toLowerCase();
  if (!lz.endsWith(".jpg") && !lz.endsWith(".avi")) return fehler(r, 403, "Nur .jpg und .avi");
  uint32_t pos = strtoul(param(r, "pos").c_str(), nullptr, 10);
  bool kopfSchreiben = param(r, "kopf") == "1", ende = param(r, "ende") == "1", ersetzen = param(r, "ersetzen") == "1";
  uint64_t gesamt = strtoull(param(r, "gesamt").c_str(), nullptr, 10);
  String voll = "/sd/" + ziel, teil = voll + ".teil";
  letzteUebertragung = millis();
  board::sdVortrittLassen();
  struct stat st;
  if (stat(voll.c_str(), &st) == 0 && !ersetzen) return antwort(r, 409, "{\"fehler\":\"Datei existiert schon\",\"vorhanden\":true}");
  // Ordner anlegen
  int s = voll.lastIndexOf('/');
  String ordner = voll.substring(0, s);
  for (int i = 4; i <= (int)ordner.length(); i++)
    if (i == (int)ordner.length() || ordner[i] == '/') { String o = ordner.substring(0, i); if (stat(o.c_str(), &st) != 0) mkdir(o.c_str(), 0775); }
  uint32_t bisher = stat(teil.c_str(), &st) == 0 ? st.st_size : 0;
  if (pos == 0 && !kopfSchreiben && r->content_len > 0) {
    // neuer Anfang: Platz prüfen (20 MB Reserve), alte Reste verwerfen
    uint64_t frei = board::sdFrei();
    if (gesamt && frei < gesamt + 20ULL * 1024 * 1024) return fehler(r, 507, "Die Speicherkarte ist voll");
    if (bisher) { remove(teil.c_str()); bisher = 0; }
  }
  if (!kopfSchreiben && pos != bisher) return antwort(r, 409, "{\"fehler\":\"Falsche Stelle\",\"groesse\":" + String(bisher) + "}");
  if (kopfSchreiben && pos + r->content_len > bisher) return fehler(r, 400, "Kopf außerhalb der Datei");
  if (r->content_len > 8 * 1024 * 1024) return fehler(r, 413, "Stück zu groß");
  FILE* f = fopen(teil.c_str(), kopfSchreiben ? "r+b" : (bisher ? "ab" : "wb"));
  if (!f) return fehler(r, 500, "Datei kann nicht geschrieben werden");
  if (kopfSchreiben) fseek(f, pos, SEEK_SET);
  size_t rest = r->content_len;
  bool gut = true;
  while (rest) {
    int n = httpd_req_recv(r, puffer, min(rest, PUFFER));
    if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (n <= 0) { gut = false; break; }
    board::sdVortrittLassen();   // liest die Anzeige gerade ein Foto? Dann kurz warten
    if (fwrite(puffer, 1, n, f) != (size_t)n) { gut = false; break; }
    rest -= n;
    letzteUebertragung = millis();
  }
  fclose(f);
  board::sdVortrittLassen();
  uint32_t jetzt = stat(teil.c_str(), &st) == 0 ? st.st_size : 0;
  if (!gut) {
    // halbes Stück abschneiden, damit der Browser sauber fortsetzen kann
    if (!kopfSchreiben && jetzt > pos) truncate(teil.c_str(), pos);
    return antwort(r, 500, "{\"fehler\":\"Übertragung unterbrochen\",\"groesse\":" + String(pos) + "}");
  }
  if (ende) {
    board::sdVortrittLassen();
    if (stat(voll.c_str(), &st) == 0) remove(voll.c_str());
    if (rename(teil.c_str(), voll.c_str()) != 0) return fehler(r, 500, "Umbenennen fehlgeschlagen");
    if (!ziel.startsWith(".rahmen/")) {
      medien::hinzu(ziel);
      logf("Neu: %s (%lu KB)", ziel.c_str(), (unsigned long)(jetzt / 1024));
    }
  }
  return antwort(r, 200, "{\"ok\":true,\"groesse\":" + String(jetzt) + "}");
}

static esp_err_t stand(httpd_req_t* r) {   // GET /api/hochladen?ziel=… -> bisher angekommene Größe
  if (!zugang(r, false)) return ESP_OK;
  String ziel = param(r, "ziel");
  if (!medien::pfadErlaubt(ziel, true)) return fehler(r, 403, "Zielpfad nicht erlaubt");
  struct stat st;
  bool fertig = stat(("/sd/" + ziel).c_str(), &st) == 0;
  uint32_t g = stat(("/sd/" + ziel + ".teil").c_str(), &st) == 0 ? st.st_size : 0;
  return antwort(r, 200, "{\"groesse\":" + String(g) + ",\"fertig\":" + (fertig ? "true" : "false") + "}");
}

// ---------- Aktionen mit JSON-Körper ----------
static bool jsonLesen(httpd_req_t* r, JsonDocument& d) {
  String s;
  if (!koerperLesen(r, s, 65536)) return false;
  return deserializeJson(d, s) == DeserializationError::Ok;
}

static esp_err_t loeschen(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  int n = 0, f = 0;
  for (JsonVariant v : d["dateien"].as<JsonArray>()) {
    String p = v.as<String>();
    if (medien::loeschen(p)) n++; else f++;
    letzteUebertragung = millis();
  }
  return antwort(r, 200, "{\"ok\":true,\"geloescht\":" + String(n) + ",\"fehler\":" + String(f) + "}");
}

static esp_err_t umbenennen(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  String alt = d["alt"] | "", neu = d["neu"] | "";
  if (!medien::umbenennen(alt, neu)) return fehler(r, 400, "Umbenennen nicht möglich");
  return ok(r);
}

static esp_err_t papierkorb(httpd_req_t* r) {
  if (!zugang(r, false)) return ESP_OK;
  String s = "[";
  medien::papierkorbListe([&](const String& tag, const String& pfad, uint32_t g) {
    if (s.length() > 1) s += ",";
    s += "{\"tag\":\"" + tag + "\",\"p\":" + jsonText(pfad) + ",\"g\":" + String(g) + "}";
  });
  return antwort(r, 200, s + "]");
}

static esp_err_t wiederherstellen(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  int n = 0;
  for (JsonObject o : d["eintraege"].as<JsonArray>()) if (medien::wiederherstellen(o["tag"] | "", o["p"] | "")) n++;
  return antwort(r, 200, "{\"ok\":true,\"anzahl\":" + String(n) + "}");
}

static esp_err_t korbLeeren(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  medien::papierkorbLeeren(0);
  return ok(r);
}

static esp_err_t zeigen(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  String p = d["pfad"] | "";
  medien::Info i;
  if (!medien::finden(p, i)) return fehler(r, 404, "Unbekannte Datei");
  if (i.art == medien::VIDEO) ui::videoAbspielen(p);
  else if (i.art == medien::FOTO) ui::fotoZeigen(p);
  else return fehler(r, 400, "Diese Datei kann der Rahmen nicht zeigen");
  return ok(r);
}

static esp_err_t wecken(httpd_req_t* r) { if (!zugang(r, true)) return ESP_OK; ui::aufwecken(); return ok(r); }

static String einstellungenJson() {
  String s = "{\"name\":" + jsonText(einst.name) + ",\"timerAn\":" + (einst.timerAn ? "true" : "false") +
             ",\"an\":" + String(einst.anMin) + ",\"aus\":" + String(einst.ausMin) + ",\"reihenfolge\":" + String(einst.reihenfolge) +
             ",\"dauer\":" + String(einst.dauerS) + ",\"wach\":" + String(einst.wachMin) + ",\"menue\":" + String(einst.menueMin) +
             ",\"gedreht\":" + (einst.gedreht ? "true" : "false") + ",\"uhr\":" + (einst.uhrZeigen ? "true" : "false") +
             ",\"datum\":" + (einst.datumZeigen ? "true" : "false") + ",\"ton\":" + (einst.tonAn ? "true" : "false") +
             ",\"lautstaerke\":" + String(einst.lautstaerke) + ",\"pinBclk\":" + String(einst.pinBclk) +
             ",\"pinLrc\":" + String(einst.pinLrc) + ",\"pinDout\":" + String(einst.pinDout) +
             ",\"tonBereit\":" + (ton::konfiguriert() ? "true" : "false") + ",\"zeitzone\":" + jsonText(einst.zeitzone) +
             ",\"ssid\":" + jsonText(einst.ssid) + ",\"kennwort\":" + (einst.kennwortHash[0] ? "true" : "false") +
             ",\"lottoAn\":" + (einst.lottoAn ? "true" : "false") + ",\"lottoAdresse\":" + jsonText(einst.lottoAdresse) +
             ",\"lottoPool\":" + jsonText(einst.lottoPool) + ",\"lottoPort\":" + String(einst.lottoPort) + "}";
  return s;
}

static esp_err_t einstellungenLesen(httpd_req_t* r) {
  if (!zugang(r, false)) return ESP_OK;
  return antwort(r, 200, einstellungenJson());
}

static esp_err_t einstellungenSchreiben(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  bool nameNeu = false;
  if (d["name"].is<const char*>()) {
    String n = d["name"].as<String>(); n.trim();
    if (n.length() && n.length() <= 32 && n != einst.name) { strlcpy(einst.name, n.c_str(), sizeof einst.name); nameNeu = true; }
  }
  if (d["timerAn"].is<bool>()) einst.timerAn = d["timerAn"];
  if (d["an"].is<int>()) einst.anMin = constrain((int)d["an"], 0, 1439);
  if (d["aus"].is<int>()) einst.ausMin = constrain((int)d["aus"], 0, 1439);
  if (d["reihenfolge"].is<int>()) einst.reihenfolge = constrain((int)d["reihenfolge"], 0, 2);
  if (d["dauer"].is<int>()) einst.dauerS = constrain((int)d["dauer"], 5, 3600);
  if (d["wach"].is<int>()) einst.wachMin = constrain((int)d["wach"], 1, 120);
  if (d["menue"].is<int>()) einst.menueMin = constrain((int)d["menue"], 1, 30);
  if (d["gedreht"].is<bool>()) einst.gedreht = d["gedreht"];
  if (d["uhr"].is<bool>()) einst.uhrZeigen = d["uhr"];
  if (d["datum"].is<bool>()) einst.datumZeigen = d["datum"];
  if (d["ton"].is<bool>()) einst.tonAn = d["ton"];
  if (d["lautstaerke"].is<int>()) einst.lautstaerke = constrain((int)d["lautstaerke"], 0, 100);
  if (d["pinBclk"].is<int>()) einst.pinBclk = constrain((int)d["pinBclk"], -1, 48);
  if (d["pinLrc"].is<int>()) einst.pinLrc = constrain((int)d["pinLrc"], -1, 48);
  if (d["pinDout"].is<int>()) einst.pinDout = constrain((int)d["pinDout"], -1, 48);
  if (d["zeitzone"].is<const char*>()) {
    String z = d["zeitzone"].as<String>();
    if (z.length() > 2 && z.length() < sizeof einst.zeitzone) strlcpy(einst.zeitzone, z.c_str(), sizeof einst.zeitzone);
  }
  // Bitcoin-Lotto
  if (d["lottoAdresse"].is<const char*>()) {
    String a = d["lottoAdresse"].as<String>(); a.trim();
    if (a.length() && !lotto::adresseGueltig(a.c_str()))
      return fehler(r, 400, "Diese Bitcoin-Adresse stimmt nicht (Tippfehler?). Am besten aus der Wallet kopieren und einfügen.");
    if (a.length() >= sizeof einst.lottoAdresse) return fehler(r, 400, "Adresse zu lang");
    if (a != einst.lottoAdresse) {
      strlcpy(einst.lottoAdresse, a.c_str(), sizeof einst.lottoAdresse);
      lotto::zuruecksetzen();
    }
    if (!a.length()) einst.lottoAn = false;
  }
  if (d["lottoPool"].is<const char*>()) {
    String pl = d["lottoPool"].as<String>(); pl.trim();
    if (pl.length() < 3 || pl.length() >= sizeof einst.lottoPool) return fehler(r, 400, "Pool-Adresse ungültig");
    strlcpy(einst.lottoPool, pl.c_str(), sizeof einst.lottoPool);
  }
  if (d["lottoPort"].is<int>()) einst.lottoPort = constrain((int)d["lottoPort"], 1, 65535);
  if (d["lottoAn"].is<bool>()) {
    if (d["lottoAn"] && !lotto::adresseGueltig(einst.lottoAdresse))
      return fehler(r, 400, "Bitte zuerst eine gültige Bitcoin-Adresse eintragen.");
    einst.lottoAn = d["lottoAn"];
  }
  // Kennwort: "kennwortNeu" setzen (leer = entfernen), dafür altes Kennwort nötig, falls eins gesetzt ist
  String setzeCookie;
  if (d["kennwortNeu"].is<const char*>()) {
    String alt = d["kennwortAlt"] | "";
    if (einst.kennwortHash[0] && !perEinrichtung(r) && sha256Hex(alt) != einst.kennwortHash)
      return fehler(r, 403, "Das bisherige Kennwort stimmt nicht");
    String neu = d["kennwortNeu"].as<String>();
    if (neu.length() && neu.length() < 4) return fehler(r, 400, "Das Kennwort ist zu kurz (mindestens 4 Zeichen)");
    if (neu.length()) strlcpy(einst.kennwortHash, sha256Hex(neu).c_str(), sizeof einst.kennwortHash);
    else einst.kennwortHash[0] = 0;
    if (neu.length()) {
      uint32_t ablauf = (netz::zeitOk() ? (uint32_t)time(nullptr) : 1767225600) + 365 * 86400;
      char t[16]; snprintf(t, sizeof t, "%08lx", (unsigned long)ablauf);
      setzeCookie = "rahmen=" + String(t) + "." + sitzungsSignatur(ablauf) + "; Path=/; Max-Age=31536000; SameSite=Strict; HttpOnly";
    }
  }
  if (!einstSpeichern()) return fehler(r, 500, "Speichern fehlgeschlagen");
  ui::einstellungenGeaendert();
  if (nameNeu) netz::hostnameNeu();
  if (setzeCookie.length()) httpd_resp_set_hdr(r, "Set-Cookie", setzeCookie.c_str());
  return antwort(r, 200, einstellungenJson());
}

static esp_err_t anmelden(httpd_req_t* r) {
  if (!zugang(r, true, false)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  static uint32_t sperreBis = 0;
  if ((int32_t)(millis() - sperreBis) < 0) return fehler(r, 403, "Bitte einen Moment warten");
  String k = d["kennwort"] | "";
  if (!einst.kennwortHash[0] || sha256Hex(k) != einst.kennwortHash) {
    sperreBis = millis() + 2000;   // langsames Raten
    return fehler(r, 403, "Das Kennwort stimmt nicht");
  }
  uint32_t ablauf = (netz::zeitOk() ? (uint32_t)time(nullptr) : 1767225600) + 365 * 86400;
  char t[16]; snprintf(t, sizeof t, "%08lx", (unsigned long)ablauf);
  String c = "rahmen=" + String(t) + "." + sitzungsSignatur(ablauf) + "; Path=/; Max-Age=31536000; SameSite=Strict; HttpOnly";
  httpd_resp_set_hdr(r, "Set-Cookie", c.c_str());
  return ok(r);
}

static esp_err_t wlanSuche(httpd_req_t* r) {
  if (!zugang(r, false)) return ESP_OK;
  return antwort(r, 200, netz::suchergebnisJson());
}

static esp_err_t wlanSetzen(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  String ssid = d["ssid"] | "", pw = d["pw"] | "";
  if (!ssid.length() || ssid.length() > 32 || pw.length() > 63) return fehler(r, 400, "WLAN-Name oder Kennwort ungültig");
  if (pw.length() && pw.length() < 8) return fehler(r, 400, "WLAN-Kennwörter haben mindestens 8 Zeichen");
  netz::wlanSetzen(ssid, pw);
  ui::neuZeichnen();
  return ok(r);
}

static esp_err_t zeit(httpd_req_t* r) {
  if (!zugang(r, true, false)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  netz::zeitVomBrowser((time_t)(d["t"] | 0.0));
  return ok(r);
}

static esp_err_t einlesen(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  if (!board::sdOk()) board::sdStart();
  medien::neuEinlesen();
  ui::neuZeichnen();
  return ok(r);
}

static esp_err_t formatieren(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  if (String(d["bestaetigung"] | "") != "LÖSCHEN") return fehler(r, 400, "Bestätigung fehlt");
  if (board::sdOk() && !(d["auchLesbar"] | false)) return fehler(r, 409, "Die Karte ist lesbar – Formatieren nicht nötig");
  letzteUebertragung = millis();
  bool gut = board::sdFormatieren();
  medien::neuEinlesen();
  ui::neuZeichnen();
  return gut ? ok(r) : fehler(r, 500, "Formatieren fehlgeschlagen");
}

static esp_err_t neustart(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  ok(r);
  vTaskDelay(pdMS_TO_TICKS(500));
  esp_restart();
  return ESP_OK;
}

static esp_err_t protokollSenden(httpd_req_t* r) {
  if (!zugang(r, false)) return ESP_OK;
  String p = protokoll();
  httpd_resp_set_type(r, "text/plain; charset=utf-8");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  return httpd_resp_send(r, p.c_str(), p.length());
}

static esp_err_t tonTest(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  if (!ton::konfiguriert()) return fehler(r, 400, "Ton ist nicht eingerichtet (Ton an + drei Pins)");
  ton::testton();
  return ok(r);
}

// ---------- Bildschirmfoto (BMP, RGB565) – Fernhilfe: sehen, was der Rahmen zeigt ----------
static esp_err_t bildschirm(httpd_req_t* r) {
  if (!zugang(r, false)) return ESP_OK;
  const uint8_t* fb = (const uint8_t*)board::vorderpuffer();
  uint8_t k[66] = {};
  uint32_t daten = BREITE * HOEHE * 2, gesamt = 66 + daten;
  auto u32 = [&](int o, uint32_t v) { k[o] = v; k[o + 1] = v >> 8; k[o + 2] = v >> 16; k[o + 3] = v >> 24; };
  k[0] = 'B'; k[1] = 'M'; u32(2, gesamt); u32(10, 66);
  u32(14, 40); u32(18, BREITE); u32(22, (uint32_t)(-HOEHE));   // negative Höhe = von oben nach unten
  k[26] = 1; k[28] = 16; u32(30, 3); u32(34, daten);
  u32(54, 0xF800); u32(58, 0x07E0); u32(62, 0x001F);
  httpd_resp_set_type(r, "image/bmp");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  if (httpd_resp_send_chunk(r, (const char*)k, sizeof k) != ESP_OK) return ESP_FAIL;
  for (uint32_t i = 0; i < daten; i += 16384) {
    uint32_t n = min((uint32_t)16384, daten - i);
    memcpy(puffer, fb + i, n);   // Kopie: der Bildspeicher liegt im PSRAM und kann sich ändern
    if (httpd_resp_send_chunk(r, puffer, n) != ESP_OK) return ESP_FAIL;
  }
  return httpd_resp_send_chunk(r, nullptr, 0);
}

// Fernbedienung (Fernhilfe/Test): wie ein Tippen auf den Bildschirm
static esp_err_t tippen(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  JsonDocument d;
  if (!jsonLesen(r, d)) return fehler(r, 400, "Ungültige Anfrage");
  if (d["wisch"].is<int>()) ui::wisch((int)d["wisch"] >= 0 ? 1 : -1);
  else ui::tipp(constrain((int)(d["x"] | 512), 0, BREITE - 1), constrain((int)(d["y"] | 300), 0, HOEHE - 1));
  return ok(r);
}

// ---------- Firmware-Update ----------
static esp_err_t update(httpd_req_t* r) {
  if (!zugang(r, true)) return ESP_OK;
  if (r->content_len < 100000 || r->content_len > 0x600000) return fehler(r, 400, "Das ist keine passende Firmware-Datei");
  const esp_partition_t* ziel = esp_ota_get_next_update_partition(nullptr);
  if (!ziel) return fehler(r, 500, "Kein Platz für ein Update");
  updateLaeuft = true;
  ui::updateBeginnt();
  vTaskDelay(pdMS_TO_TICKS(300));
  // Kern 0 ist beim Flash-Schreiben voll beschäftigt (Panel + WLAN): nur Kern 1 überwachen, 30 s Frist
  esp_task_wdt_config_t wdt = {.timeout_ms = 30000, .idle_core_mask = 1 << 1, .trigger_panic = true};
  esp_task_wdt_reconfigure(&wdt);
  esp_ota_handle_t ota;
  bool gut = esp_ota_begin(ziel, OTA_WITH_SEQUENTIAL_WRITES, &ota) == ESP_OK;
  size_t rest = r->content_len, gesamt = 0;
  bool kennungGefunden = false;
  const char* K = FW_KENNUNG;
  size_t kl = strlen(K), treffer = 0;
  bool erstesStueck = true;
  while (gut && rest) {
    int n = httpd_req_recv(r, puffer, min(rest, PUFFER));
    if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (n <= 0) { gut = false; break; }
    if (erstesStueck) { erstesStueck = false; if ((uint8_t)puffer[0] != 0xE9) { gut = false; break; } }
    for (int i = 0; i < n && !kennungGefunden; i++) {   // Kennung suchen (auch über Stückgrenzen)
      if (puffer[i] == K[treffer]) { if (++treffer == kl) kennungGefunden = true; }
      else treffer = (puffer[i] == K[0]) ? 1 : 0;
    }
    if (esp_ota_write(ota, puffer, n) != ESP_OK) { gut = false; break; }
    rest -= n; gesamt += n;
  }
  const char* grund = nullptr;
  if (!gut) grund = "Übertragung fehlgeschlagen oder keine Firmware";
  else if (!kennungGefunden) { grund = "Das ist keine Firmware für diesen Bilderrahmen"; gut = false; }
  if (gut && esp_ota_end(ota) != ESP_OK) { grund = "Die Firmware-Datei ist beschädigt"; gut = false; }
  else if (!gut) esp_ota_abort(ota);
  if (gut && esp_ota_set_boot_partition(ziel) != ESP_OK) { grund = "Konnte die neue Firmware nicht aktivieren"; gut = false; }
  esp_task_wdt_config_t normal = {.timeout_ms = 5000, .idle_core_mask = 1 << 0, .trigger_panic = true};
  esp_task_wdt_reconfigure(&normal);
  updateLaeuft = false;
  logf("Firmware-Update: %s (%u Byte)", gut ? "ok – Neustart" : grund, (unsigned)gesamt);
  if (!gut) { ui::updateEnde(false); return fehler(r, 400, grund); }
  ok(r);
  vTaskDelay(pdMS_TO_TICKS(800));
  esp_restart();
  return ESP_OK;
}

// ---------- Start ----------
static void reg(const char* uri, httpd_method_t m, esp_err_t (*fn)(httpd_req_t*)) {
  httpd_uri_t u = {};
  u.uri = uri; u.method = m; u.handler = fn;
  httpd_register_uri_handler(server, &u);
}

void start() {
  puffer = (char*)heap_caps_malloc(PUFFER, MALLOC_CAP_SPIRAM);   // internes RAM ist knapp
  httpd_config_t c = HTTPD_DEFAULT_CONFIG();
  c.core_id = 1;
  c.stack_size = 10240;
  c.max_uri_handlers = 40;
  c.max_open_sockets = 10;
  c.lru_purge_enable = true;
  c.uri_match_fn = httpd_uri_match_wildcard;
  c.recv_wait_timeout = 20;
  c.send_wait_timeout = 20;
  c.task_priority = 3;
  if (httpd_start(&server, &c) != ESP_OK) { logf("Webserver startet nicht"); return; }
  reg("/api/status", HTTP_GET, status);
  reg("/api/liste", HTTP_GET, liste);
  reg("/api/hochladen", HTTP_PUT, hochladen);
  reg("/api/hochladen", HTTP_GET, stand);
  reg("/api/loeschen", HTTP_POST, loeschen);
  reg("/api/umbenennen", HTTP_POST, umbenennen);
  reg("/api/papierkorb", HTTP_GET, papierkorb);
  reg("/api/wiederherstellen", HTTP_POST, wiederherstellen);
  reg("/api/papierkorb-leeren", HTTP_POST, korbLeeren);
  reg("/api/zeigen", HTTP_POST, zeigen);
  reg("/api/wecken", HTTP_POST, wecken);
  reg("/api/einstellungen", HTTP_GET, einstellungenLesen);
  reg("/api/einstellungen", HTTP_POST, einstellungenSchreiben);
  reg("/api/anmelden", HTTP_POST, anmelden);
  reg("/api/wlan-suche", HTTP_GET, wlanSuche);
  reg("/api/wlan", HTTP_POST, wlanSetzen);
  reg("/api/zeit", HTTP_POST, zeit);
  reg("/api/einlesen", HTTP_POST, einlesen);
  reg("/api/formatieren", HTTP_POST, formatieren);
  reg("/api/neustart", HTTP_POST, neustart);
  reg("/api/protokoll", HTTP_GET, protokollSenden);
  reg("/api/tontest", HTTP_POST, tonTest);
  reg("/api/update", HTTP_POST, update);
  reg("/api/bildschirm", HTTP_GET, bildschirm);
  reg("/api/tipp", HTTP_POST, tippen);
  reg("/d/*", HTTP_GET, dateiSenden);
  reg("/*", HTTP_GET, statisch);
  logf("Webserver läuft");
}

}  // namespace web
