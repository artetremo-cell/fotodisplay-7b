// Bitcoin-Lotto – siehe lotto.h
// Ablauf: Stratum (v1) über TCP zum Solo-Pool, Blockkopf bauen, Nonces mit der SHA-Hardware durchprobieren.
// Jeder Kandidat wird in Software nachgerechnet; nur bestätigte Treffer gehen an den Pool.
#include "lotto.h"
#include "board.h"
#include "einstellungen.h"
#include "netz.h"
#include "ui.h"
#include "web.h"
#include <WiFi.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <math.h>
#include <vector>
#include <soc/hwcrypto_reg.h>
#include <hal/sha_ll.h>
#include <sha/sha_core.h>

namespace lotto {

// ---------------- SHA-256 in Software (Mittelzustand, Nachrechnen, Coinbase, Prüfsummen) ----------------
static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
static const uint32_t H0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
static inline uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void kompression(uint32_t st[8], const uint8_t* b) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++) w[i] = (b[4 * i] << 24) | (b[4 * i + 1] << 16) | (b[4 * i + 2] << 8) | b[4 * i + 3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = st[0], bb = st[1], c = st[2], d = st[3], e = st[4], f = st[5], g = st[6], h = st[7];
  for (int i = 0; i < 64; i++) {
    uint32_t t1 = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
    uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & bb) ^ (a & c) ^ (bb & c));
    h = g; g = f; f = e; e = d + t1; d = c; c = bb; bb = a; a = t1 + t2;
  }
  st[0] += a; st[1] += bb; st[2] += c; st[3] += d; st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

static void sha256(const uint8_t* d, size_t n, uint8_t aus[32]) {
  uint32_t st[8];
  memcpy(st, H0, sizeof st);
  size_t i = 0;
  for (; i + 64 <= n; i += 64) kompression(st, d + i);
  uint8_t b[128] = {};
  size_t rest = n - i;
  memcpy(b, d + i, rest);
  b[rest] = 0x80;
  size_t bloecke = rest + 9 > 64 ? 2 : 1;
  uint64_t bits = (uint64_t)n * 8;
  for (int k = 0; k < 8; k++) b[bloecke * 64 - 1 - k] = bits >> (8 * k);
  for (size_t k = 0; k < bloecke; k++) kompression(st, b + 64 * k);
  for (int k = 0; k < 8; k++) { aus[4 * k] = st[k] >> 24; aus[4 * k + 1] = st[k] >> 16; aus[4 * k + 2] = st[k] >> 8; aus[4 * k + 3] = st[k]; }
}
static void sha256d(const uint8_t* d, size_t n, uint8_t aus[32]) {
  uint8_t t[32];
  sha256(d, n, t);
  sha256(t, 32, aus);
}

// ---------------- Adresse prüfen ----------------
static uint32_t bech32Polymod(const std::vector<uint8_t>& v) {
  static const uint32_t G[5] = {0x3b6a57b2, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3};
  uint32_t c = 1;
  for (uint8_t x : v) {
    uint8_t b = c >> 25;
    c = ((c & 0x1ffffff) << 5) ^ x;
    for (int i = 0; i < 5; i++) if ((b >> i) & 1) c ^= G[i];
  }
  return c;
}

bool adresseGueltig(const char* a) {
  size_t n = strlen(a);
  if (n < 26 || n > 90) return false;
  if ((a[0] == 'b' || a[0] == 'B') && (a[1] == 'c' || a[1] == 'C') && a[2] == '1') {
    static const char* Z = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";
    bool klein = false, gross = false;
    for (size_t i = 0; i < n; i++) { if (islower((uint8_t)a[i])) klein = true; if (isupper((uint8_t)a[i])) gross = true; }
    if (klein && gross) return false;
    std::vector<uint8_t> v = {3, 3, 0, 2, 3};   // "bc" erweitert
    for (size_t i = 3; i < n; i++) {
      const char* p = strchr(Z, tolower((uint8_t)a[i]));
      if (!p || !*p) return false;
      v.push_back(p - Z);
    }
    if (n - 3 < 6 + 1) return false;
    uint32_t pm = bech32Polymod(v);
    uint8_t ver = v[5];
    if (ver == 0) return pm == 1 && (n == 42 || n == 62);       // P2WPKH / P2WSH (Bech32)
    if (ver <= 16) return pm == 0x2bc830a3;                       // Taproot usw. (Bech32m)
    return false;
  }
  if (a[0] != '1' && a[0] != '3') return false;
  if (n > 35) return false;
  static const char* B58 = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
  uint8_t z[25] = {};
  for (size_t i = 0; i < n; i++) {
    const char* p = strchr(B58, a[i]);
    if (!p || !*p) return false;
    uint32_t c = p - B58;
    for (int j = 24; j >= 0; j--) { c += 58 * z[j]; z[j] = c & 0xFF; c >>= 8; }
    if (c) return false;
  }
  if (z[0] != 0x00 && z[0] != 0x05) return false;
  uint8_t h[32];
  sha256d(z, 21, h);
  return !memcmp(h, z + 21, 4);
}

// ---------------- Hilfen ----------------
static int hexWert(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static bool hexBytes(const char* s, std::vector<uint8_t>& aus) {
  size_t n = strlen(s);
  if (n & 1) return false;
  for (size_t i = 0; i < n; i += 2) {
    int a = hexWert(s[i]), b = hexWert(s[i + 1]);
    if (a < 0 || b < 0) return false;
    aus.push_back(a * 16 + b);
  }
  return true;
}
static double schwierigkeit(const uint8_t h[32]) {   // Hash als Little-Endian-Zahl
  double v = 0;
  for (int i = 31; i >= 0; i--) v = v * 256.0 + h[i];
  if (v <= 0) return 1e30;
  return 65535.0 * pow(2.0, 208) / v;
}
static double ausBits(uint32_t nbits) {
  int e = nbits >> 24;
  double m = nbits & 0xFFFFFF;
  if (!m) return 0;
  return 65535.0 * pow(2.0, 208) / (m * pow(2.0, 8 * (e - 3)));
}

String zahlText(uint64_t n) {
  struct { double w; const char* e; const char* m; } s[] = {{1e15, "Billiarde", "Billiarden"}, {1e12, "Billion", "Billionen"},
                                                          {1e9, "Milliarde", "Milliarden"}, {1e6, "Million", "Millionen"}};
  for (auto& x : s) {
    if (n >= x.w) {
      double v = n / x.w;
      char b[48];
      if (v < 10) snprintf(b, sizeof b, "%.1f", v); else snprintf(b, sizeof b, "%.0f", v);
      for (char* p = b; *p; p++) if (*p == '.') *p = ',';
      return String(b) + " " + (v < 1.05 && v >= 1 ? x.e : x.m);
    }
  }
  char b[24];
  snprintf(b, sizeof b, "%llu", (unsigned long long)n);
  return b;
}

// ---------------- Zustand ----------------
static SemaphoreHandle_t mtx;
static Stand st;
static uint32_t letzterStopp = 0;

struct Gespeichert { uint32_t kennung; uint64_t lose; double beste; uint32_t angenommen; uint8_t gewonnen; };
static void laden() {
  Preferences p;
  if (!p.begin("lotto", true)) return;
  Gespeichert g = {};
  if (p.getBytesLength("s") == sizeof g) p.getBytes("s", &g, sizeof g);
  p.end();
  if (g.kennung != 0x4C4F5431) return;
  st.lose = g.lose; st.beste = g.beste; st.angenommen = g.angenommen; st.gewonnen = g.gewonnen;
}
static void sichern() {   // nur bei dunklem Bildschirm (Flash-Schreiben stört das Bild kurz)
  Gespeichert g = {0x4C4F5431, st.lose, st.beste, st.angenommen, (uint8_t)st.gewonnen};
  Preferences p;
  if (!p.begin("lotto", false)) return;
  p.putBytes("s", &g, sizeof g);
  p.end();
}

Stand stand() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  Stand s = st;
  xSemaphoreGive(mtx);
  return s;
}

String menueText() {
  if (!einst.lottoAn) return "";
  Stand s = stand();
  if (s.gewonnen) return "BITCOIN-LOTTO: GEWONNEN! Bitte gleich in der Familie Bescheid geben.";
  if (s.lose < 1000000) return "Bitcoin-Lotto: spielt nachts, wenn der Bildschirm aus ist.";
  return "Bitcoin-Lotto: " + zahlText(s.lose) + " Lose gespielt – noch kein Gewinn.";
}

// ---------------- Stratum ----------------
static WiFiClient pool;
static String zeile;
static String extranonce1;
static int en2Groesse = 4;
static int naechsteId = 10;

struct Auftrag {
  String id, ntime;
  std::vector<uint8_t> prev, coinb1, coinb2;
  std::vector<std::vector<uint8_t>> zweige;
  uint32_t version = 0, nbits = 0, zeit = 0;
};
static Auftrag auftrag;
static bool auftragDa = false, auftragNeu = false;

static bool senden(const String& s) {
  if (!pool.connected()) return false;
  return pool.print(s + "\n") == s.length() + 1;
}

static void verarbeiten(const String& z) {
  JsonDocument d;
  if (deserializeJson(d, z) != DeserializationError::Ok) return;
  const char* methode = d["method"] | "";
  if (!strcmp(methode, "mining.set_difficulty")) {
    double v = d["params"][0] | 0.0;
    if (v > 0) { xSemaphoreTake(mtx, portMAX_DELAY); st.pool = v; xSemaphoreGive(mtx); }
  } else if (!strcmp(methode, "mining.notify")) {
    JsonArray p = d["params"];
    if (p.size() < 9) return;
    Auftrag a;
    a.id = p[0].as<String>();
    std::vector<uint8_t> prev;
    if (!hexBytes(p[1] | "", prev) || prev.size() != 32) return;
    // Stratum liefert prevhash wortweise vertauscht
    a.prev.resize(32);
    for (int i = 0; i < 8; i++) for (int k = 0; k < 4; k++) a.prev[4 * i + k] = prev[4 * i + 3 - k];
    if (!hexBytes(p[2] | "", a.coinb1) || !hexBytes(p[3] | "", a.coinb2)) return;
    for (JsonVariant z : p[4].as<JsonArray>()) {
      std::vector<uint8_t> b;
      if (!hexBytes(z | "", b) || b.size() != 32) return;
      a.zweige.push_back(b);
    }
    a.version = strtoul(p[5] | "0", nullptr, 16);
    a.nbits = strtoul(p[6] | "0", nullptr, 16);
    a.ntime = p[7].as<String>();
    a.zeit = strtoul(a.ntime.c_str(), nullptr, 16);
    auftrag = a;
    auftragDa = true;
    auftragNeu = true;
    double nd = ausBits(a.nbits);
    xSemaphoreTake(mtx, portMAX_DELAY); st.netz = nd; xSemaphoreGive(mtx);
  } else if (d["id"].is<int>()) {
    int id = d["id"];
    if (id == 1) {   // subscribe
      JsonArray r = d["result"];
      if (r.size() >= 3) { extranonce1 = r[1].as<String>(); en2Groesse = constrain((int)(r[2] | 4), 1, 8); }
    } else if (id >= 10) {   // Anteil
      bool gut = d["result"] | false;
      xSemaphoreTake(mtx, portMAX_DELAY);
      if (gut) st.angenommen++; else st.abgelehnt++;
      xSemaphoreGive(mtx);
      if (!gut) logf("Lotto: Anteil abgelehnt (%s)", z.substring(0, 120).c_str());
    }
  }
}

static void lesen() {
  int n = 0;
  while (pool.available() && n++ < 8192) {
    char c = pool.read();
    if (c == '\n') { if (zeile.length()) verarbeiten(zeile); zeile = ""; }
    else if (zeile.length() < 16384) zeile += c;
    else zeile = "";   // kaputte Zeile verwerfen
  }
}

static bool verbinden() {
  pool.stop();
  zeile = ""; extranonce1 = ""; auftragDa = false;
  pool.setTimeout(5);
  if (!pool.connect(einst.lottoPool, einst.lottoPort, 5000)) return false;
  pool.setNoDelay(true);
  senden("{\"id\":1,\"method\":\"mining.subscribe\",\"params\":[\"Fotodisplay/1.0\"]}");
  String benutzer = String(einst.lottoAdresse) + ".rahmen";
  senden("{\"id\":2,\"method\":\"mining.authorize\",\"params\":[\"" + benutzer + "\",\"x\"]}");
  // kleine Schwierigkeit vorschlagen: der Pool bestätigt dann regelmäßig Anteile (= Beweis, dass richtig gerechnet wird)
  senden("{\"id\":3,\"method\":\"mining.suggest_difficulty\",\"params\":[0.001]}");
  uint32_t t = millis();
  while (millis() - t < 8000 && extranonce1.length() == 0 && pool.connected()) { lesen(); vTaskDelay(20); }
  return extranonce1.length() > 0;
}

// ---------------- Rechnen ----------------
static void IRAM_ATTR hwZweiterBlock(const uint32_t* mitte, const uint32_t* rest, uint32_t nonce) {
  volatile uint32_t* h = (volatile uint32_t*)SHA_H_BASE;
  volatile uint32_t* t = (volatile uint32_t*)SHA_TEXT_BASE;
  for (int i = 0; i < 8; i++) h[i] = mitte[i];
  t[0] = rest[0]; t[1] = rest[1]; t[2] = rest[2]; t[3] = nonce;
  t[4] = 0x00000080;
  for (int i = 5; i < 15; i++) t[i] = 0;
  t[15] = 0x80020000;   // Länge 640 Bit (Bytes in Speicherreihenfolge)
  REG_WRITE(SHA_CONTINUE_REG, 1);
  while (REG_READ(SHA_BUSY_REG)) {}
  for (int i = 0; i < 8; i++) t[i] = h[i];   // zweiter Hash über die 32 Bytes
  t[8] = 0x00000080;
  for (int i = 9; i < 15; i++) t[i] = 0;
  t[15] = 0x00010000;   // 256 Bit
  REG_WRITE(SHA_START_REG, 1);
  while (REG_READ(SHA_BUSY_REG)) {}
}

static uint8_t kopf[80];
static uint32_t mitte[8], rest3[3];
static uint64_t en2 = 0;

static void kopfBauen() {
  // Coinbase = coinb1 + extranonce1 + extranonce2 + coinb2
  std::vector<uint8_t> cb = auftrag.coinb1;
  std::vector<uint8_t> e1;
  hexBytes(extranonce1.c_str(), e1);
  cb.insert(cb.end(), e1.begin(), e1.end());
  for (int i = 0; i < en2Groesse; i++) cb.push_back((en2 >> (8 * (en2Groesse - 1 - i))) & 0xFF);
  cb.insert(cb.end(), auftrag.coinb2.begin(), auftrag.coinb2.end());
  uint8_t wurzel[32];
  sha256d(cb.data(), cb.size(), wurzel);
  for (auto& z : auftrag.zweige) {
    uint8_t b[64];
    memcpy(b, wurzel, 32);
    memcpy(b + 32, z.data(), 32);
    sha256d(b, 64, wurzel);
  }
  memcpy(kopf, &auftrag.version, 4);
  memcpy(kopf + 4, auftrag.prev.data(), 32);
  memcpy(kopf + 36, wurzel, 32);
  memcpy(kopf + 68, &auftrag.zeit, 4);
  memcpy(kopf + 72, &auftrag.nbits, 4);
  memset(kopf + 76, 0, 4);
  uint32_t s[8];
  memcpy(s, H0, sizeof s);
  kompression(s, kopf);
  for (int i = 0; i < 8; i++) mitte[i] = __builtin_bswap32(s[i]);
  memcpy(rest3, kopf + 64, 12);
}

static void einreichen(uint32_t nonce) {
  char e2[20], nh[9];
  for (int i = 0; i < en2Groesse; i++) sprintf(e2 + 2 * i, "%02x", (unsigned)((en2 >> (8 * (en2Groesse - 1 - i))) & 0xFF));
  snprintf(nh, sizeof nh, "%08lx", (unsigned long)nonce);
  String s = "{\"id\":" + String(naechsteId++) + ",\"method\":\"mining.submit\",\"params\":[\"" + String(einst.lottoAdresse) +
             ".rahmen\",\"" + auftrag.id + "\",\"" + e2 + "\",\"" + auftrag.ntime + "\",\"" + nh + "\"]}";
  senden(s);
}

// Selbsttest mit dem Genesis-Block: Software und Hardware müssen denselben (bekannten) Hash liefern
static bool selbsttest() {
  std::vector<uint8_t> g;
  hexBytes("0100000000000000000000000000000000000000000000000000000000000000000000003ba3edfd7a7b12b27ac72c3e67768f617fc81bc388"
           "8a51323a9fb8aa4b1e5e4a29ab5f49ffff001d1dac2b7c", g);
  std::vector<uint8_t> soll;
  hexBytes("6fe28c0ab6f1b372c1a6a246ae63f74f931e8365e15a089c68d6190000000000", soll);
  uint8_t h[32];
  sha256d(g.data(), 80, h);
  if (memcmp(h, soll.data(), 32)) { logf("Lotto: Software-SHA falsch!"); return false; }
  uint32_t s[8];
  memcpy(s, H0, sizeof s);
  kompression(s, g.data());
  uint32_t m[8], r[3], nonce;
  for (int i = 0; i < 8; i++) m[i] = __builtin_bswap32(s[i]);
  memcpy(r, g.data() + 64, 12);
  memcpy(&nonce, g.data() + 76, 4);
  esp_sha_acquire_hardware();
  REG_WRITE(SHA_MODE_REG, SHA2_256);
  hwZweiterBlock(m, r, nonce);
  uint32_t hw[8];
  for (int i = 0; i < 8; i++) hw[i] = REG_READ(SHA_H_BASE + 4 * i);
  esp_sha_release_hardware();
  bool ok = !memcmp(hw, soll.data(), 32);
  logf("Lotto: SHA-Hardware %s", ok ? "ok" : "liefert falsche Werte – nur Software (langsam)");
  return ok;
}

// Ende-zu-Ende-Test mit Bitcoin-Block 1: Pool-Nachricht -> Coinbase -> Merkle-Wurzel -> Kopf -> Hash (Software + Hardware)
static bool blockTest(bool hw) {
  String notify = "{\"id\":null,\"method\":\"mining.notify\",\"params\":[\"t1\","
      "\"0a8ce26f72b3f1b646a2a6c14ff763ae65831e939c085ae10019d66800000000\","
      "\"01000000010000000000000000000000000000000000000000000000000000000000000000ffffffff07\","
      "\"ffffff0100f2052a0100000043410496b538e853519c726a2c91e61ec11600ae1390813a627c66fb8be7947be63c52da7589379515d4e0a604f8141781e62294721166bf621e73a82cbf2342c858eeac00000000\","
      "[],\"00000001\",\"1d00ffff\",\"4966bc61\",true]}";
  extranonce1 = "04ffff00";
  en2Groesse = 4;
  verarbeiten(notify);
  bool ok = auftragDa;
  if (ok) {
    en2 = 0x1d0104ff;
    kopfBauen();
    uint32_t nonce = 2573394689u;
    memcpy(kopf + 76, &nonce, 4);
    uint8_t h[32];
    sha256d(kopf, 80, h);
    std::vector<uint8_t> soll;
    hexBytes("4860eb18bf1b1620e37e9490fc8a427514416fd75159ab86688e9a8300000000", soll);
    ok = !memcmp(h, soll.data(), 32);
    if (ok && hw) {
      esp_sha_acquire_hardware();
      REG_WRITE(SHA_MODE_REG, SHA2_256);
      hwZweiterBlock(mitte, rest3, nonce);
      uint32_t r[8];
      for (int i = 0; i < 8; i++) r[i] = REG_READ(SHA_H_BASE + 4 * i);
      esp_sha_release_hardware();
      ok = !memcmp(r, soll.data(), 32);
    }
  }
  auftragDa = auftragNeu = false; extranonce1 = "";
  xSemaphoreTake(mtx, portMAX_DELAY); st.netz = 0; xSemaphoreGive(mtx);
  logf("Lotto: Test mit Block 1 %s", ok ? "bestanden" : "FEHLGESCHLAGEN – Lotto bleibt aus");
  return ok;
}

static bool darf() {
  return einst.lottoAn && adresseGueltig(einst.lottoAdresse) && !ui::bildschirmAn() && netz::verbunden() && !web::beschaeftigt();
}

static void setzeZustand(const char* z, bool laeuft, bool verbunden) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  st.zustand = z; st.laeuft = laeuft; st.verbunden = verbunden;
  xSemaphoreGive(mtx);
}

static void lottoTask(void*) {
  bool hw = selbsttest();
  xSemaphoreTake(mtx, portMAX_DELAY); st.hardwareOk = hw; xSemaphoreGive(mtx);
  if (!blockTest(hw)) {   // dann lieber gar nicht spielen als falsch
    setzeZustand("interner Test fehlgeschlagen – Lotto bleibt aus", false, false);
    vTaskDelete(nullptr);
  }
  uint32_t pause = 0, letzterVersuch = 0, letztesSichern = millis(), rateStart = 0;
  uint64_t rateLose = 0;
  uint32_t nonce = 0;
  bool lief = false;
  for (;;) {
    if (!darf()) {
      if (pool.connected()) pool.stop();
      if (lief) { lief = false; letzterStopp = millis(); }
      const char* z = !einst.lottoAn ? "ausgeschaltet" : !adresseGueltig(einst.lottoAdresse) ? "keine gültige Bitcoin-Adresse"
                    : ui::bildschirmAn() ? "wartet auf die Ruhezeit (Bildschirm aus)" : !netz::verbunden() ? "kein WLAN" : "wartet";
      setzeZustand(z, false, false);
      xSemaphoreTake(mtx, portMAX_DELAY); st.khs = 0; xSemaphoreGive(mtx);
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    if (!pool.connected()) {
      if (letzterVersuch && millis() - letzterVersuch < pause) { vTaskDelay(pdMS_TO_TICKS(500)); continue; }
      setzeZustand("verbindet mit dem Pool …", false, false);
      letzterVersuch = millis();
      if (!verbinden()) {
        pause = min<uint32_t>(pause ? pause * 2 : 15000, 300000);
        logf("Lotto: Pool %s:%u nicht erreichbar (nächster Versuch in %lu s)", einst.lottoPool, einst.lottoPort, (unsigned long)(pause / 1000));
        setzeZustand("Pool nicht erreichbar – versucht es gleich wieder", false, false);
        continue;
      }
      pause = 0;
      logf("Lotto: verbunden mit %s", einst.lottoPool);
    }
    lesen();
    if (!auftragDa) { setzeZustand("wartet auf Arbeit vom Pool", false, true); vTaskDelay(pdMS_TO_TICKS(100)); continue; }
    if (!lief) {
      lief = true;
      if (!letzterStopp || millis() - letzterStopp > 2 * 3600000UL) { xSemaphoreTake(mtx, portMAX_DELAY); st.loseNacht = 0; xSemaphoreGive(mtx); }
      rateStart = millis(); rateLose = 0;
    }
    if (auftragNeu) { auftragNeu = false; en2 = esp_random(); nonce = 0; kopfBauen(); }
    setzeZustand("spielt gerade", true, true);

    // ein Stapel Versuche
    const uint32_t N = 4096;
    uint32_t kandidaten[8];
    int nk = 0;
    if (hw) {
      esp_sha_acquire_hardware();
      REG_WRITE(SHA_MODE_REG, SHA2_256);
      for (uint32_t i = 0; i < N; i++) {
        hwZweiterBlock(mitte, rest3, nonce + i);
        if ((REG_READ(SHA_H_BASE + 7 * 4) >> 16) == 0 && nk < 8) kandidaten[nk++] = nonce + i;
      }
      esp_sha_release_hardware();
    } else {
      for (uint32_t i = 0; i < 256; i++) {
        uint8_t h[32];
        uint32_t n = nonce + i;
        memcpy(kopf + 76, &n, 4);
        sha256d(kopf, 80, h);
        if (h[31] == 0 && h[30] == 0 && nk < 8) kandidaten[nk++] = n;
      }
    }
    uint32_t gemacht = hw ? N : 256;
    // Kandidaten in Software nachrechnen
    for (int i = 0; i < nk; i++) {
      uint8_t h[32];
      memcpy(kopf + 76, &kandidaten[i], 4);
      sha256d(kopf, 80, h);
      if (h[31] || h[30]) { logf("Lotto: Hardware-Kandidat falsch"); continue; }
      double d = schwierigkeit(h);
      xSemaphoreTake(mtx, portMAX_DELAY);
      if (d > st.beste) st.beste = d;
      double poolD = st.pool, netzD = st.netz;
      xSemaphoreGive(mtx);
      if (poolD > 0 && d >= poolD) einreichen(kandidaten[i]);
      if (netzD > 0 && d >= netzD) {
        logf("Lotto: BLOCK GEFUNDEN! Schwierigkeit %.0f", d);
        xSemaphoreTake(mtx, portMAX_DELAY); st.gewonnen = true; xSemaphoreGive(mtx);
        sichern();
        ui::neuZeichnen();
      }
    }
    nonce += gemacht;
    if (nonce < gemacht) { en2++; kopfBauen(); }   // alle Nonces durch: neuer Extranonce2
    xSemaphoreTake(mtx, portMAX_DELAY);
    st.lose += gemacht; st.loseNacht += gemacht;
    rateLose += gemacht;
    uint32_t dt = millis() - rateStart;
    if (dt > 5000) { st.khs = rateLose / (float)dt; rateStart = millis(); rateLose = 0; }
    xSemaphoreGive(mtx);
    if (millis() - letztesSichern > 5 * 60000UL) { letztesSichern = millis(); sichern(); }
    vTaskDelay(1);   // Webserver, WLAN usw. laufen lassen
  }
}

void zuruecksetzen() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  st.lose = st.loseNacht = 0; st.beste = 0; st.angenommen = st.abgelehnt = 0; st.gewonnen = false;
  xSemaphoreGive(mtx);
  sichern();
  logf("Lotto: neue Adresse – Zählung beginnt neu");
}

void start() {
  mtx = xSemaphoreCreateMutex();
  laden();
  xTaskCreatePinnedToCore(lottoTask, "lotto", 8192, nullptr, 1, nullptr, 1);
}

}  // namespace lotto
