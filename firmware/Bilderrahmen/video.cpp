// Videospieler – siehe video.h
#include "video.h"
#include "board.h"
#include "jpeg.h"
#include "ton.h"
#include "einstellungen.h"
#include <freertos/semphr.h>
#include <esp_heap_caps.h>

namespace video {

static uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t le16(const uint8_t* p) { return p[0] | (p[1] << 8); }

// ---------- Kopf ----------
static bool kopfAusDatei(FILE* f, Kopf& k) {
  k = Kopf();
  uint8_t h[12];
  if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "AVI ", 4)) return false;
  uint32_t riffEnde = 8 + le32(h + 4);
  const size_t MAXHDRL = 65536;
  uint32_t pos = 12;
  bool vids = false, auds = false;
  while (pos + 8 <= riffEnde) {
    uint8_t c[12];
    if (fseek(f, pos, SEEK_SET) || fread(c, 1, 12, f) < 8) break;
    uint32_t groesse = le32(c + 4);
    if (!memcmp(c, "LIST", 4) && !memcmp(c + 8, "movi", 4)) {
      k.moviStart = pos + 12;
      k.moviEnde = pos + 8 + groesse;
      break;
    }
    if (!memcmp(c, "LIST", 4) && !memcmp(c + 8, "hdrl", 4) && groesse <= MAXHDRL) {
      uint8_t* b = (uint8_t*)heap_caps_malloc(groesse, MALLOC_CAP_SPIRAM);
      if (!b) return false;
      if (fread(b, 1, groesse - 4, f) != groesse - 4) { free(b); return false; }
      // Unterblöcke durchgehen (auch in LIST strl)
      uint32_t p = 0, n = groesse - 4;
      int strom = -1;   // 0 = Video, 1 = Ton, 2 = anderes (für strf)
      while (p + 8 <= n) {
        const uint8_t* q = b + p;
        uint32_t g = le32(q + 4);
        if (!memcmp(q, "LIST", 4)) { p += 12; continue; }   // hinein
        if (p + 8 + g > n) break;
        const uint8_t* d = q + 8;
        if (!memcmp(q, "avih", 4) && g >= 40) {
          k.usProBild = le32(d); k.bilder = le32(d + 16); k.breite = le32(d + 32); k.hoehe = le32(d + 36);
        } else if (!memcmp(q, "strh", 4) && g >= 8) {
          strom = !memcmp(d, "vids", 4) ? 0 : !memcmp(d, "auds", 4) ? 1 : 2;
          if (strom == 0 && !vids && g >= 24) {
            vids = true;
            uint32_t skala = le32(d + 20), rate = le32(d + 24);
            if (skala && rate) k.usProBild = (uint64_t)skala * 1000000 / rate;   // genauer als avih
            if (g >= 36 && le32(d + 32)) k.bilder = le32(d + 32);
          }
        } else if (!memcmp(q, "strf", 4)) {
          if (strom == 0 && g >= 20) {
            if (!memcmp(d + 16, "MJPG", 4) || !memcmp(d + 16, "mjpg", 4)) k.mjpeg = true;
            if (le32(d + 4)) k.breite = le32(d + 4);
            int32_t hh = (int32_t)le32(d + 8);
            if (hh) k.hoehe = hh < 0 ? -hh : hh;
          } else if (strom == 1 && !auds && g >= 16) {
            auds = true;
            if (le16(d) == 1) { k.tonKanaele = le16(d + 2); k.tonRate = le32(d + 4); k.tonBits = le16(d + 14); }
          }
        }
        p += 8 + g + (g & 1);
      }
      free(b);
    }
    pos += 8 + groesse + (groesse & 1);
  }
  return k.moviStart && k.bilder && k.usProBild;
}

bool kopfLesen(const char* relPfad, Kopf& k) {
  String p = String("/sd/") + relPfad;
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  bool ok = kopfAusDatei(f, k);
  fclose(f);
  return ok;
}

bool abspielbar(const Kopf& k) {
  return k.mjpeg && k.breite >= 64 && k.hoehe >= 64 && k.breite <= (uint32_t)BREITE && k.hoehe <= (uint32_t)HOEHE &&
         k.breite % 8 == 0 && k.hoehe % 8 == 0 && k.usProBild >= 15000 && k.usProBild <= 1000000;
}

// ---------- Spieler ----------
static constexpr int RING = 8;
static constexpr size_t SLOT_MAX = 192 * 1024;   // größere Einzelbilder werden ausgelassen
struct Slot { volatile int32_t bild = -1; uint32_t len = 0; uint8_t* daten = nullptr; };
static Slot ring[RING];
static FILE* datei = nullptr;
static Kopf kopf;
static volatile bool aktiv = false, angehalten = false, ende = false, endeGemeldet = false, abbrechen = false;
// Bildplan: jedes Bild f hat einen Platz plan[f % RING]. Ist plan[..].bild == f, ist das Bild "dran"
// (frei oder vergeben); nach dem Zeigen/Verwerfen rückt der Platz auf f + RING weiter.
// Die Arbeiter nehmen sich jeweils das früheste Bild, das sie nach ihrer gemessenen Dekodierzeit noch rechtzeitig
// schaffen – Kern 1 ist deutlich schneller als Kern 0 (dort laufen Panel-Interrupt und WLAN) und übernimmt mehr.
struct Plan { volatile int32_t bild; volatile uint8_t vergeben; };
static Plan plan[RING];
static portMUX_TYPE planMux = portMUX_INITIALIZER_UNLOCKED;
static volatile int32_t naechstes = 0;          // frühestes noch nicht erledigtes Bild
static uint32_t schaetzungUs[2];                // Dekodieren + Zeigen je Kern (gleitender Mittelwert)
static volatile int32_t zuletztGezeigt = -1;
static volatile int ziel[2] = {1, 2};
static volatile bool schmutzig[3] = {false, false, false};
static volatile bool arbeiterFertig[2] = {true, true};
static volatile bool leserFertig = true;
static volatile uint32_t ausgelassen = 0;
static volatile uint32_t messDekodUs[2], messZeigUs[2], messAnzahl[2], messMaxDekodUs[2];   // Statistik je Kern
static int64_t t0 = 0, pauseSeit = 0;
static SemaphoreHandle_t zeigMtx;
static TaskHandle_t leserTask, arbeiterTask[2];
static int offsetX = 0, offsetY = 0;

static int64_t faellig(int32_t bild) { return t0 + (int64_t)bild * kopf.usProBild; }

// Bild f ist fertig (gezeigt, verworfen, fehlt): Platz für f + RING freigeben. Nur innerhalb von planMux aufrufen.
static void erledigtIntern(int32_t f) {
  Plan& p = plan[f % RING];
  if (p.bild != f) return;
  ring[f % RING].bild = -1;
  p.vergeben = 0;
  p.bild = f + RING;
  while (naechstes < (int32_t)kopf.bilder && plan[naechstes % RING].bild != naechstes) naechstes++;
}
static void erledigt(int32_t f, bool verworfen) {
  taskENTER_CRITICAL(&planMux);
  erledigtIntern(f);
  if (verworfen) ausgelassen++;
  taskEXIT_CRITICAL(&planMux);
}

// -1 = gerade nichts zu tun, -2 = alle Bilder erledigt
static int32_t beanspruchen(int w) {
  int64_t jetzt = esp_timer_get_time();
  // bis zu einem Bild Verspätung ist unsichtbar und besser als Auslassen
  int64_t brauche = (int64_t)schaetzungUs[w] * 11 / 10 + 8000 - kopf.usProBild;
  int32_t k = -1, n = kopf.bilder;
  taskENTER_CRITICAL(&planMux);
  for (int32_t f = naechstes; f < naechstes + RING && f < n; f++) {
    Plan& p = plan[f % RING];
    if (p.bild != f || p.vergeben) continue;
    int64_t due = faellig(f);
    bool letztes = f == n - 1;
    if (due + kopf.usProBild < jetzt && !letztes) { erledigtIntern(f); ausgelassen++; continue; }   // verpasst
    if (due >= jetzt + brauche || letztes) { p.vergeben = 1; k = f; break; }
    // für diesen Kern zu knapp – bleibt für den schnelleren
  }
  bool alles = naechstes >= n;
  taskEXIT_CRITICAL(&planMux);
  return k >= 0 ? k : alles ? -2 : -1;
}

static void leser(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    leserFertig = false;
    int32_t bild = 0;
    uint32_t pos = kopf.moviStart;
    fseek(datei, pos, SEEK_SET);
    while (!abbrechen && pos + 8 <= kopf.moviEnde) {
      uint8_t c[8];
      if (fread(c, 1, 8, datei) != 8) break;
      uint32_t g = le32(c + 4);
      pos += 8;
      if (!memcmp(c, "LIST", 4)) { uint8_t t[4]; fread(t, 1, 4, datei); pos += 4; continue; }   // 'rec ' – hinein
      bool istBild = (c[2] == 'd' && (c[3] == 'c' || c[3] == 'b')) && c[0] == '0' && c[1] == '0';
      bool istTon = c[2] == 'w' && c[3] == 'b' && c[0] == '0' && c[1] == '1';
      if (istBild) {
        // warten, bis der Ringplatz für dieses Bild dran ist
        while (!abbrechen && plan[bild % RING].bild < bild) vTaskDelay(2);
        if (abbrechen) break;
        Slot& s = ring[bild % RING];
        if (plan[bild % RING].bild == bild && g <= SLOT_MAX) {
          s.len = g ? fread(s.daten, 1, g, datei) : 0;
          if (s.len != g) s.len = 0;
          if (g & 1) fseek(datei, 1, SEEK_CUR);
          s.bild = bild;
        } else {
          fseek(datei, g + (g & 1), SEEK_CUR);   // schon verpasst oder zu groß
          if (g > SLOT_MAX) erledigt(bild, true);
        }
        bild++;
      } else if (istTon && ton::aktiv()) {
        uint8_t puffer[2048];
        uint32_t rest = g;
        while (rest && !abbrechen) {
          uint32_t n = min(rest, (uint32_t)sizeof puffer);
          if (fread(puffer, 1, n, datei) != n) break;
          ton::schreiben(puffer, n, &abbrechen);   // wartet, wenn der Tonpuffer voll ist
          rest -= n;
        }
        if (g & 1) fseek(datei, 1, SEEK_CUR);
      } else {
        fseek(datei, g + (g & 1), SEEK_CUR);
      }
      pos += g + (g & 1);
    }
    kopf.bilder = min(kopf.bilder, (uint32_t)bild);
    leserFertig = true;
  }
}

static void arbeiter(void* arg) {
  int w = (int)(intptr_t)arg;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    arbeiterFertig[w] = false;
    int32_t k = -1;
    while (!abbrechen) {
      if (angehalten) { vTaskDelay(20); continue; }
      if (k < 0) {
        k = beanspruchen(w);
        if (k == -2) break;
        if (k < 0) { vTaskDelay(2); continue; }
      }
      Slot& s = ring[k % RING];
      if (s.bild != k) {   // noch nicht gelesen
        if (leserFertig) { erledigt(k, false); k = -1; continue; }   // Datei zu Ende: dieses Bild gibt es nicht
        if (esp_timer_get_time() > faellig(k) + kopf.usProBild && k + 1 < (int32_t)kopf.bilder) { erledigt(k, true); k = -1; continue; }
        vTaskDelay(1);
        continue;
      }
      int z = ziel[w];
      uint16_t* fb = board::puffer(z);
      if (schmutzig[z]) { memset(fb, 0, BREITE * HOEHE * 2); schmutzig[z] = false; }
      int64_t td = esp_timer_get_time();
      bool gut = s.len > 0 && jpeg::dekodierenBlock(s.daten, s.len, fb + offsetY * BREITE + offsetX, kopf.breite, kopf.hoehe,
                                                    board::gedreht(), BREITE);
      uint32_t dd = esp_timer_get_time() - td;
      // bis zur Zeit warten (in kleinen Schritten, damit Pause/Abbruch greifen)
      while (!abbrechen && !angehalten) {
        int64_t rest = faellig(k) - esp_timer_get_time();
        if (rest <= 1000) break;
        vTaskDelay(pdMS_TO_TICKS(rest > 20000 ? 20 : max(1, (int)(rest / 1000))));
      }
      if (abbrechen) break;
      if (angehalten) continue;   // nach der Pause dieses Bild noch einmal dekodieren (Puffer wurden neu verteilt)
      uint32_t dz = 0;
      xSemaphoreTake(zeigMtx, portMAX_DELAY);
      if (gut && k > zuletztGezeigt) {
        int vorher = board::sichtbar();
        int64_t tz = esp_timer_get_time();
        board::zeigeIndex(z);
        dz = esp_timer_get_time() - tz;
        ziel[w] = vorher;
        zuletztGezeigt = k;
      } else if (k > zuletztGezeigt) {
        zuletztGezeigt = k;   // leeres Bild (= Wiederholung) oder kaputt: altes stehen lassen
      }
      xSemaphoreGive(zeigMtx);
      if (gut) {
        uint32_t probe = dd + dz;
        schaetzungUs[w] = (schaetzungUs[w] * 3 + probe) / 4;
        messDekodUs[w] += dd; messZeigUs[w] += dz; messAnzahl[w]++;
        if (dd > messMaxDekodUs[w]) messMaxDekodUs[w] = dd;
      }
      erledigt(k, false);
      k = -1;
    }
    arbeiterFertig[w] = true;
  }
}

void start() {
  zeigMtx = xSemaphoreCreateMutex();
  xTaskCreatePinnedToCore(leser, "vleser", 6144, nullptr, 4, &leserTask, 1);
  xTaskCreatePinnedToCore(arbeiter, "video0", 8192, (void*)0, 3, &arbeiterTask[0], 0);
  xTaskCreatePinnedToCore(arbeiter, "video1", 8192, (void*)1, 3, &arbeiterTask[1], 1);
}

static void warteBisRuhe() {
  for (int i = 0; i < 300 && !(leserFertig && arbeiterFertig[0] && arbeiterFertig[1]); i++) vTaskDelay(10);
}

void stopp() {
  if (!aktiv) return;
  abbrechen = true;
  ton::stopp();
  warteBisRuhe();
  if (datei) { fclose(datei); datei = nullptr; }
  aktiv = false; angehalten = false;
  for (auto& s : ring) { if (s.daten) heap_caps_free(s.daten); s.daten = nullptr; s.bild = -1; }   // PSRAM wieder frei
  board::pixeltakt(30000000);
  logf("Video beendet (%lu Bilder ausgelassen)", (unsigned long)ausgelassen);
  for (int w = 0; w < 2; w++)
    if (messAnzahl[w])
      logf("  Kern %d: %lu Bilder, dekodieren %lu ms (max %lu), Bildwechsel %lu ms", w, (unsigned long)messAnzahl[w],
           (unsigned long)(messDekodUs[w] / messAnzahl[w] / 1000), (unsigned long)(messMaxDekodUs[w] / 1000),
           (unsigned long)(messZeigUs[w] / messAnzahl[w] / 1000));
}

bool abspielen(const String& relPfad) {
  stopp();
  for (auto& s : ring) {
    if (!s.daten) s.daten = (uint8_t*)heap_caps_aligned_alloc(16, SLOT_MAX, MALLOC_CAP_SPIRAM);
    if (!s.daten) {
      logf("Video: zu wenig Speicher");
      for (auto& x : ring) { if (x.daten) heap_caps_free(x.daten); x.daten = nullptr; }
      return false;
    }
  }
  auto freigeben = []() { for (auto& x : ring) { if (x.daten) heap_caps_free(x.daten); x.daten = nullptr; } };
  if (!kopfLesen(relPfad.c_str(), kopf) || !abspielbar(kopf)) { logf("Video nicht abspielbar: %s", relPfad.c_str()); freigeben(); return false; }
  datei = fopen(("/sd/" + relPfad).c_str(), "rb");
  if (!datei) { freigeben(); return false; }
  setvbuf(datei, nullptr, _IOFBF, 16384);
  abbrechen = false; angehalten = false; ende = false; endeGemeldet = false; ausgelassen = 0;
  for (int w = 0; w < 2; w++) messDekodUs[w] = messZeigUs[w] = messAnzahl[w] = messMaxDekodUs[w] = 0;
  for (int i = 0; i < RING; i++) { ring[i].bild = -1; plan[i].bild = i; plan[i].vergeben = 0; }
  naechstes = 0; zuletztGezeigt = -1;
  schaetzungUs[0] = 200000; schaetzungUs[1] = 110000;   // Startwerte (Messung), passen sich an
  offsetX = (BREITE - kopf.breite) / 2 & ~1;
  offsetY = (HOEHE - kopf.hoehe) / 2;
  // alle drei Puffer schwarz (Rand), Ziele = die beiden unsichtbaren
  int v = board::sichtbar();
  ziel[0] = (v + 1) % 3; ziel[1] = (v + 2) % 3;
  for (int i = 0; i < 3; i++) schmutzig[i] = true;
  memset(board::puffer(ziel[0]), 0, BREITE * HOEHE * 2); schmutzig[ziel[0]] = false;
  board::zeigeIndex(ziel[0]);   // erst schwarz zeigen
  ziel[0] = v;
  board::pixeltakt(20000000);   // mehr Rechenzeit für die Dekoder (Messung: höchstens ~15 Bilder/s bei 800x448, daher 12)
  if (kopf.tonRate && einst.tonAn) ton::starten(kopf.tonRate, kopf.tonKanaele, kopf.tonBits);
  t0 = esp_timer_get_time() + 300000;   // kurzer Vorlauf zum Füllen des Rings
  aktiv = true;
  leserFertig = false; arbeiterFertig[0] = arbeiterFertig[1] = false;
  xTaskNotifyGive(leserTask);
  xTaskNotifyGive(arbeiterTask[0]);
  xTaskNotifyGive(arbeiterTask[1]);
  logf("Video: %s (%lux%lu, %lu Bilder, %.1f Bilder/s%s)", relPfad.c_str(), (unsigned long)kopf.breite, (unsigned long)kopf.hoehe,
       (unsigned long)kopf.bilder, 1e6 / kopf.usProBild, kopf.tonRate ? ", mit Ton" : "");
  return true;
}

void pause(bool an) {
  if (!aktiv || an == angehalten) return;
  if (an) {
    pauseSeit = esp_timer_get_time();
    angehalten = true;
    ton::pause(true);
    board::pixeltakt(30000000);
  } else {
    // Der Bildschirm wurde während der Pause übermalt: Ziele neu verteilen, alle Puffer vor Gebrauch schwarz machen
    xSemaphoreTake(zeigMtx, portMAX_DELAY);
    int v = board::sichtbar();
    ziel[0] = (v + 1) % 3; ziel[1] = (v + 2) % 3;
    for (int i = 0; i < 3; i++) schmutzig[i] = true;
    t0 += esp_timer_get_time() - pauseSeit;
    xSemaphoreGive(zeigMtx);
    board::pixeltakt(20000000);
    ton::pause(false);
    angehalten = false;
  }
}
bool pausiert() { return aktiv && angehalten; }

bool laeuft() {
  if (aktiv && arbeiterFertig[0] && arbeiterFertig[1] && !angehalten) {
    // durchgelaufen
    ende = true;
    stopp();
  }
  return aktiv;
}
bool zuEnde() { if (ende && !endeGemeldet) { endeGemeldet = true; return true; } return false; }
uint32_t positionMs() {
  if (!aktiv) return 0;
  int64_t jetzt = angehalten ? pauseSeit : esp_timer_get_time();
  int64_t p = (jetzt - t0) / 1000;
  return p < 0 ? 0 : min((uint32_t)p, dauerMs());
}
uint32_t dauerMs() { return (uint64_t)kopf.bilder * kopf.usProBild / 1000; }
uint32_t verworfen() { return ausgelassen; }

}  // namespace video
