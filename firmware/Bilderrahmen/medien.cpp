// Medienverzeichnis – siehe medien.h
#include "medien.h"
#include "board.h"
#include "video.h"
#include "einstellungen.h"
#include <ff.h>
#include <vector>
#include <algorithm>
#include <esp_random.h>
#include <sys/stat.h>
#include <dirent.h>
#include <freertos/semphr.h>

namespace medien {

// ---------- Speicher im PSRAM (das interne RAM ist knapp) ----------
template <class T> struct PsAlloc {
  typedef T value_type;
  PsAlloc() = default;
  template <class U> PsAlloc(const PsAlloc<U>&) {}
  T* allocate(size_t n) {
    void* p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM);
    if (!p) p = malloc(n * sizeof(T));
    return (T*)p;
  }
  void deallocate(T* p, size_t) { free(p); }
};
template <class T, class U> bool operator==(const PsAlloc<T>&, const PsAlloc<U>&) { return true; }
template <class T, class U> bool operator!=(const PsAlloc<T>&, const PsAlloc<U>&) { return false; }

struct Eintrag {
  uint32_t pfadOff;
  uint32_t datum, groesse, dauerMs;
  uint16_t breite, hoehe;
  uint8_t art;
  uint8_t fehler : 1, geloescht : 1, abspielbar : 1;
};
static std::vector<Eintrag, PsAlloc<Eintrag>> eintraege;
static std::vector<char, PsAlloc<char>> namen;          // alle Pfade hintereinander, 0-terminiert
static std::vector<int, PsAlloc<int>> fotoReihe;        // Diashow-Reihenfolge (Indizes in eintraege)
static std::vector<int, PsAlloc<int>> videoListe;       // Videos, neueste zuerst
static size_t reihePos = 0;
static std::vector<String> verlauf;                     // zuletzt gezeigte Fotos (für "Zurück")
static int verlaufPos = -1;
static std::vector<String> vorne;                       // als nächstes zeigen
static SemaphoreHandle_t mtx;
static volatile bool istAmEinlesen = false, warEingelesen = false;
static volatile uint32_t aenderung = 1;
static TaskHandle_t task;
static uint8_t reiheArt = 255;

struct Sperre {
  Sperre() { xSemaphoreTakeRecursive(mtx, portMAX_DELAY); }
  ~Sperre() { xSemaphoreGiveRecursive(mtx); }
};

static const char* pfadVon(const Eintrag& e) { return namen.data() + e.pfadOff; }

// ---------- Datum ----------
static uint32_t tageSeit1970(int j, int m, int t) {   // m 1..12
  j -= m <= 2;
  int era = (j >= 0 ? j : j - 399) / 400;
  unsigned yoe = (unsigned)(j - era * 400);
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + t - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int)doe - 719468;
}
static void ausTagen(uint32_t tage, int& j, int& m, int& t) {
  int z = tage + 719468, era = z / 146097;
  unsigned doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int y = yoe + era * 400;
  unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
  t = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  j = y + (m <= 2);
}

static int ziffern(const char* s, int n) {
  int v = 0;
  for (int i = 0; i < n; i++) { if (!isdigit((unsigned char)s[i])) return -1; v = v * 10 + (s[i] - '0'); }
  return v;
}

uint32_t datumAusName(const char* name) {
  // Sucht JJJJ[-_.]MM[-_.]TT, optional gefolgt von [ _-T]HH[-_.:]MM[-_.:]SS (IMG_20241224_183012, 2024-12-24 18.30.12, PXL_…)
  size_t n = strlen(name);
  for (size_t i = 0; i + 8 <= n; i++) {
    if (i > 0 && isdigit((unsigned char)name[i - 1])) continue;
    const char* p = name + i;
    int j = ziffern(p, 4);
    if (j < 1990 || j > 2099) continue;
    p += 4;
    bool trenner = (*p == '-' || *p == '_' || *p == '.');
    if (trenner) p++;
    if ((size_t)(p - name) + 4 > n) continue;
    int m = ziffern(p, 2); p += 2;
    if (trenner) { if (*p != name[i + 4]) continue; p++; }
    int t = ziffern(p, 2); p += 2;
    if (m < 1 || m > 12 || t < 1 || t > 31) continue;
    uint32_t d = tageSeit1970(j, m, t) * 86400u;
    // Uhrzeit
    if (*p == '_' || *p == '-' || *p == ' ' || *p == 'T') {
      const char* q = p + 1;
      int hh = ziffern(q, 2);
      if (hh >= 0 && hh < 24) {
        q += 2;
        bool tz = (*q == '-' || *q == '_' || *q == '.' || *q == ':');
        if (tz) q++;
        int mm = ziffern(q, 2);
        if (mm >= 0 && mm < 60) {
          q += 2;
          if (tz) q++;
          int ss = ziffern(q, 2);
          if (ss < 0 || ss > 59) ss = 0;
          d += hh * 3600 + mm * 60 + ss;
        }
      }
    }
    return d;
  }
  return 0;
}

static const char* MONATE[] = {"Januar", "Februar", "März", "April", "Mai", "Juni", "Juli", "August", "September", "Oktober", "November", "Dezember"};
static const char* TAGE[] = {"Donnerstag", "Freitag", "Samstag", "Sonntag", "Montag", "Dienstag", "Mittwoch"};   // 1.1.1970 = Do

String datumText(uint32_t datum, bool mitWochentag) {
  if (!datum) return "";
  int j, m, t;
  uint32_t tage = datum / 86400;
  ausTagen(tage, j, m, t);
  char b[64];
  snprintf(b, sizeof b, "%s%s%d. %s %d", mitWochentag ? TAGE[tage % 7] : "", mitWochentag ? ", " : "", t, MONATE[m - 1], j);
  return b;
}

String titelAusName(const String& pfad) {
  int s = pfad.lastIndexOf('/');
  String n = pfad.substring(s + 1);
  int p = n.lastIndexOf('.');
  if (p > 0) n = n.substring(0, p);
  // Unser Schema: JJJJMMTT_HHMMSS_kennung[ Titel]
  if (n.length() >= 16 && datumAusName(n.c_str())) {
    int leer = n.indexOf(' ');
    return leer > 0 ? n.substring(leer + 1) : String("");
  }
  return n;
}

// ---------- Pfade ----------
static bool endetMit(const char* s, const char* e) {
  size_t a = strlen(s), b = strlen(e);
  return a >= b && !strcasecmp(s + a - b, e);
}
static Art artVon(const char* name, bool& kennt) {
  kennt = true;
  for (const char* e : {".jpg", ".jpeg", ".jpe", ".jfif"}) if (endetMit(name, e)) return FOTO;
  if (endetMit(name, ".avi")) return VIDEO;
  for (const char* e : {".heic", ".heif", ".png", ".webp", ".gif", ".bmp", ".tif", ".tiff", ".dng", ".avif",
                        ".mp4", ".mov", ".m4v", ".3gp", ".mkv", ".webm", ".mts", ".m2ts", ".wmv", ".mpg", ".mpeg"})
    if (endetMit(name, e)) return UNPASSEND;
  kennt = false;
  return UNPASSEND;
}

String miniPfad(const String& pfad) {
  int p = pfad.lastIndexOf('.');
  int s = pfad.lastIndexOf('/');
  return ".rahmen/mini/" + (p > s ? pfad.substring(0, p) : pfad) + ".jpg";
}

bool pfadErlaubt(const String& pfad, bool zumSchreiben) {
  if (pfad.length() == 0 || pfad.length() > 200 || pfad[0] == '/' || pfad.indexOf("..") >= 0 || pfad.indexOf('\\') >= 0 ||
      pfad.indexOf("//") >= 0 || pfad.endsWith("/"))
    return false;
  for (size_t i = 0; i < pfad.length(); i++) {
    char c = pfad[i];
    if ((uint8_t)c < 0x20 || strchr("<>:\"|?*", c)) return false;
  }
  if (pfad.startsWith("Fotos/") || pfad.startsWith("Videos/") || pfad.startsWith(".rahmen/mini/")) return true;
  if (zumSchreiben) return false;
  if (pfad.startsWith("DCIM/")) return true;
  if (pfad.indexOf('/') < 0) return true;   // Dateien im Hauptordner
  return false;
}

static bool ordnerAnlegen(const String& vollPfad) {   // "/sd/a/b/c" – legt alle Ebenen an
  for (int i = 4; i <= (int)vollPfad.length(); i++) {
    if (i == (int)vollPfad.length() || vollPfad[i] == '/') {
      String teil = vollPfad.substring(0, i);
      struct stat st;
      if (stat(teil.c_str(), &st) != 0 && mkdir(teil.c_str(), 0775) != 0) return false;
    }
  }
  return true;
}
static bool verschieben(const String& von, const String& nach) {   // beide relativ zur Karte
  String a = "/sd/" + von, b = "/sd/" + nach;
  int s = b.lastIndexOf('/');
  ordnerAnlegen(b.substring(0, s));
  remove(b.c_str());
  return rename(a.c_str(), b.c_str()) == 0;
}

// ---------- Einlesen ----------
static void eintragen(const char* pfad, uint32_t groesse, uint16_t fdate, uint16_t ftime) {
  const char* name = strrchr(pfad, '/');
  name = name ? name + 1 : pfad;
  if (name[0] == '.') return;   // versteckte Dateien (z. B. "._" vom Mac)
  bool kennt;
  Art a = artVon(name, kennt);
  if (!kennt) return;
  Eintrag e = {};
  e.pfadOff = namen.size();
  e.groesse = groesse;
  e.art = a;
  e.datum = datumAusName(name);
  if (!e.datum && fdate) {
    int j = 1980 + (fdate >> 9), m = (fdate >> 5) & 15, t = fdate & 31;
    if (m >= 1 && m <= 12 && t >= 1) e.datum = tageSeit1970(j, m, t) * 86400u + (ftime >> 11) * 3600 + ((ftime >> 5) & 63) * 60;
  }
  if (a == FOTO && groesse > 40 * 1024 * 1024) e.art = UNPASSEND;
  if (a == VIDEO) {
    video::Kopf k;
    if (video::kopfLesen(pfad, k)) {
      e.dauerMs = (uint64_t)k.bilder * k.usProBild / 1000;
      e.breite = k.breite; e.hoehe = k.hoehe;
      e.abspielbar = video::abspielbar(k);
    }
    if (!e.abspielbar) e.art = UNPASSEND;
  }
  namen.insert(namen.end(), pfad, pfad + strlen(pfad) + 1);
  eintraege.push_back(e);
}

static FILINFO* fi = nullptr;   // groß (~270 Byte): nicht auf den Stack
static int ordnerLesen(const String& rel, int tiefe) {
  if (tiefe > 6) return 0;
  FF_DIR* d = (FF_DIR*)heap_caps_malloc(sizeof(FF_DIR), MALLOC_CAP_SPIRAM);
  if (!d) return 0;
  String voll = String(board::sdLaufwerk()) + "/" + rel;
  if (f_opendir(d, voll.c_str()) != FR_OK) { free(d); return 0; }
  std::vector<String> unterordner;
  int n = 0;
  while (f_readdir(d, fi) == FR_OK && fi->fname[0]) {
    if (fi->fname[0] == '.' || (fi->fattrib & AM_SYS)) continue;
    String p = rel.length() ? rel + "/" + fi->fname : String(fi->fname);
    if (fi->fattrib & AM_DIR) {
      if (rel.length() == 0) {   // im Hauptordner nur unsere Ordner und DCIM durchsuchen
        if (strcasecmp(fi->fname, "Fotos") && strcasecmp(fi->fname, "Videos") && strcasecmp(fi->fname, "DCIM")) continue;
      }
      unterordner.push_back(p);
    } else {
      Sperre s;
      eintragen(p.c_str(), fi->fsize, fi->fdate, fi->ftime);
      n++;
    }
    if ((n & 63) == 0) vTaskDelay(1);
  }
  f_closedir(d);
  free(d);
  for (auto& u : unterordner) n += ordnerLesen(u, tiefe + 1);
  return n;
}

static void reiheBauen() {   // unter Sperre
  fotoReihe.clear();
  videoListe.clear();
  for (int i = 0; i < (int)eintraege.size(); i++) {
    auto& e = eintraege[i];
    if (e.geloescht) continue;
    if (e.art == FOTO && !e.fehler) fotoReihe.push_back(i);
    if (e.art == VIDEO) videoListe.push_back(i);
  }
  std::sort(videoListe.begin(), videoListe.end(), [](int a, int b) { return eintraege[a].datum > eintraege[b].datum; });
  reiheArt = einst.reihenfolge;
  if (reiheArt == 0) {
    for (int i = fotoReihe.size() - 1; i > 0; i--) std::swap(fotoReihe[i], fotoReihe[esp_random() % (i + 1)]);
  } else {
    bool auf = reiheArt == 1;
    std::sort(fotoReihe.begin(), fotoReihe.end(), [auf](int a, int b) {
      uint32_t x = eintraege[a].datum, y = eintraege[b].datum;
      if (x != y) return auf ? x < y : x > y;
      return strcmp(pfadVon(eintraege[a]), pfadVon(eintraege[b])) < 0;
    });
  }
  if (reihePos >= fotoReihe.size()) reihePos = 0;
  aenderung++;
}

static void einlesenJetzt() {
  istAmEinlesen = true;
  uint32_t t0 = millis();
  {
    Sperre s;
    eintraege.clear(); namen.clear(); fotoReihe.clear(); videoListe.clear();
    eintraege.shrink_to_fit(); namen.shrink_to_fit();
    verlauf.clear(); verlaufPos = -1; reihePos = 0;
    aenderung++;
  }
  if (board::sdOk()) {
    if (!fi) fi = (FILINFO*)heap_caps_malloc(sizeof(FILINFO), MALLOC_CAP_SPIRAM);
    // Ordner anlegen, falls die Karte neu ist
    mkdir("/sd/Fotos", 0775); mkdir("/sd/Videos", 0775);
    mkdir("/sd/.rahmen", 0775); mkdir("/sd/.rahmen/mini", 0775);
    f_chmod((String(board::sdLaufwerk()) + "/.rahmen").c_str(), AM_HID, AM_HID);
    // halbfertige Übertragungen (Strom weg während des Hochladens) aufräumen
    int n = ordnerLesen("", 0);
    Sperre s;
    reiheBauen();
    logf("Karte eingelesen: %d Dateien, %d Fotos, %d Videos, %d unpassend (%lu ms)", n, anzahl(FOTO), anzahl(VIDEO),
         anzahl(UNPASSEND), (unsigned long)(millis() - t0));
  }
  warEingelesen = true;
  istAmEinlesen = false;
}

static void teileAufraeumen(const String& rel, int tiefe) {   // *.teil löschen (abgebrochene Übertragungen)
  if (tiefe > 6) return;
  String voll = "/sd/" + rel;
  DIR* d = opendir(voll.c_str());
  if (!d) return;
  std::vector<String> weg, unter;
  while (struct dirent* e = readdir(d)) {
    if (e->d_name[0] == '.' && rel.length()) continue;
    String p = rel + "/" + e->d_name;
    if (e->d_type == DT_DIR) unter.push_back(p);
    else if (endetMit(e->d_name, ".teil")) weg.push_back(p);
  }
  closedir(d);
  for (auto& w : weg) { remove(("/sd/" + w).c_str()); logf("Abgebrochene Übertragung entfernt: %s", w.c_str()); }
  for (auto& u : unter) teileAufraeumen(u, tiefe + 1);
}

static void einleseTask(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (board::sdOk()) {
      teileAufraeumen("Fotos", 0);
      teileAufraeumen("Videos", 0);
      teileAufraeumen(".rahmen/mini", 0);
    }
    einlesenJetzt();
  }
}

void start() {
  mtx = xSemaphoreCreateRecursiveMutex();
  xTaskCreatePinnedToCore(einleseTask, "medien", 8192, nullptr, 1, &task, 1);
  neuEinlesen();
}
void neuEinlesen() { istAmEinlesen = true; xTaskNotifyGive(task); }
bool liestEin() { return istAmEinlesen; }
bool eingelesen() { return warEingelesen; }
uint32_t stand() { return aenderung; }

int anzahl(Art a) {
  Sperre s;
  int n = 0;
  for (auto& e : eintraege) if (!e.geloescht && e.art == a) n++;
  return n;
}

static void infoVon(int idx, Info& i) {
  auto& e = eintraege[idx];
  i.pfad = pfadVon(e); i.datum = e.datum; i.groesse = e.groesse; i.art = (Art)e.art; i.fehler = e.fehler;
  i.dauerMs = e.dauerMs; i.breite = e.breite; i.hoehe = e.hoehe; i.abspielbar = e.abspielbar;
}
static int indexVon(const String& pfad) {
  for (int i = 0; i < (int)eintraege.size(); i++)
    if (!eintraege[i].geloescht && pfad == pfadVon(eintraege[i])) return i;
  return -1;
}

bool naechstesFoto(Info& i, int richtung) {
  Sperre s;
  if (reiheArt != einst.reihenfolge) reiheBauen();
  if (fotoReihe.empty()) return false;
  if (richtung > 0) {
    // 1. Wünsche ("als nächstes")
    while (!vorne.empty()) {
      String p = vorne.front(); vorne.erase(vorne.begin());
      int k = indexVon(p);
      if (k >= 0 && eintraege[k].art == FOTO && !eintraege[k].fehler) {
        infoVon(k, i);
        verlauf.resize(verlaufPos + 1); verlauf.push_back(i.pfad); verlaufPos = verlauf.size() - 1;
        if (verlauf.size() > 100) { verlauf.erase(verlauf.begin()); verlaufPos--; }
        return true;
      }
    }
    // 2. nach "Zurück" wieder vorwärts durch den Verlauf
    while (verlaufPos + 1 < (int)verlauf.size()) {
      int k = indexVon(verlauf[++verlaufPos]);
      if (k >= 0 && !eintraege[k].fehler) { infoVon(k, i); return true; }
    }
    // 3. nächstes der Reihe (am Ende neu mischen)
    reihePos++;
    if (reihePos >= fotoReihe.size()) {
      reihePos = 0;
      if (einst.reihenfolge == 0 && fotoReihe.size() > 2) {
        int letzt = fotoReihe.back();
        for (int k = fotoReihe.size() - 1; k > 0; k--) std::swap(fotoReihe[k], fotoReihe[esp_random() % (k + 1)]);
        if (fotoReihe[0] == letzt) std::swap(fotoReihe[0], fotoReihe[fotoReihe.size() - 1]);
      }
    }
    infoVon(fotoReihe[reihePos], i);
    verlauf.push_back(i.pfad);
    if (verlauf.size() > 100) verlauf.erase(verlauf.begin());
    verlaufPos = verlauf.size() - 1;
    return true;
  }
  // rückwärts
  while (verlaufPos > 0) {
    int k = indexVon(verlauf[--verlaufPos]);
    if (k >= 0 && !eintraege[k].fehler) { infoVon(k, i); return true; }
  }
  reihePos = reihePos == 0 ? fotoReihe.size() - 1 : reihePos - 1;
  infoVon(fotoReihe[reihePos], i);
  verlauf.insert(verlauf.begin(), i.pfad);
  if (verlauf.size() > 100) verlauf.pop_back();
  verlaufPos = 0;
  return true;
}

void alsNaechstes(const String& pfad) {
  Sperre s;
  vorne.push_back(pfad);
  if (vorne.size() > 200) vorne.erase(vorne.begin());
}

void fehlerMerken(const String& pfad) {
  Sperre s;
  int k = indexVon(pfad);
  if (k >= 0) { eintraege[k].fehler = 1; eintraege[k].art = UNPASSEND; reiheBauen(); }
}

int videoAnzahl() { Sperre s; return videoListe.size(); }
bool video(int idx, Info& i) {
  Sperre s;
  if (idx < 0 || idx >= (int)videoListe.size()) return false;
  infoVon(videoListe[idx], i);
  return true;
}

void fuerJeden(std::function<void(const Info&)> fn) {
  // Kopie der Indizes unter Sperre, dann ohne Sperre ausgeben (die Weboberfläche kann langsam abholen)
  std::vector<Info> stapel;
  size_t i = 0;
  for (;;) {
    stapel.clear();
    {
      Sperre s;
      for (; i < eintraege.size() && stapel.size() < 64; i++)
        if (!eintraege[i].geloescht) { Info x; infoVon(i, x); stapel.push_back(x); }
    }
    if (stapel.empty()) break;
    for (auto& x : stapel) fn(x);
  }
}

bool finden(const String& pfad, Info& i) {
  Sperre s;
  int k = indexVon(pfad);
  if (k < 0) return false;
  infoVon(k, i);
  return true;
}

void hinzu(const String& pfad) {
  struct stat st;
  if (stat(("/sd/" + pfad).c_str(), &st) != 0) return;
  Sperre s;
  int k = indexVon(pfad);
  if (k >= 0) eintraege[k].geloescht = 1;
  eintragen(pfad.c_str(), st.st_size, 0, 0);
  reiheBauen();
  if (eintraege.back().art == FOTO) alsNaechstes(pfad);   // neue Fotos gleich zeigen
}

static String heuteTag() {
  time_t t = time(nullptr);
  if (t < 1700000000) return "00000000";
  struct tm z; localtime_r(&t, &z);
  char b[12]; snprintf(b, sizeof b, "%04d%02d%02d", z.tm_year + 1900, z.tm_mon + 1, z.tm_mday);
  return b;
}

bool loeschen(const String& pfad) {
  if (!pfadErlaubt(pfad, false)) return false;
  String tag = ".rahmen/papierkorb/" + heuteTag() + "/";
  bool ok = verschieben(pfad, tag + pfad);
  if (ok) {
    String mini = miniPfad(pfad);
    struct stat st;
    if (stat(("/sd/" + mini).c_str(), &st) == 0) verschieben(mini, tag + mini);
    Sperre s;
    int k = indexVon(pfad);
    if (k >= 0) { eintraege[k].geloescht = 1; reiheBauen(); }
  }
  logf("Gelöscht (Papierkorb): %s %s", pfad.c_str(), ok ? "" : "FEHLER");
  return ok;
}

bool umbenennen(const String& alt, const String& neu) {
  if (!pfadErlaubt(alt, true) || !pfadErlaubt(neu, true)) return false;
  struct stat st;
  if (stat(("/sd/" + neu).c_str(), &st) == 0) return false;
  if (!verschieben(alt, neu)) return false;
  String ma = miniPfad(alt), mn = miniPfad(neu);
  if (stat(("/sd/" + ma).c_str(), &st) == 0) verschieben(ma, mn);
  {
    Sperre s;
    int k = indexVon(alt);
    if (k >= 0) eintraege[k].geloescht = 1;
  }
  hinzu(neu);
  return true;
}

static void korbOrdner(const String& tag, const String& rel, int tiefe,
                       std::function<void(const String&, const String&, uint32_t)>& fn) {
  if (tiefe > 6) return;
  String voll = "/sd/.rahmen/papierkorb/" + tag + (rel.length() ? "/" + rel : "");
  DIR* d = opendir(voll.c_str());
  if (!d) return;
  std::vector<String> unter;
  while (struct dirent* e = readdir(d)) {
    if (e->d_name[0] == '.') continue;   // .rahmen (Vorschaubilder) überspringen
    String p = rel.length() ? rel + "/" + e->d_name : String(e->d_name);
    if (e->d_type == DT_DIR) unter.push_back(p);
    else {
      struct stat st;
      uint32_t g = stat((voll + "/" + e->d_name).c_str(), &st) == 0 ? st.st_size : 0;
      fn(tag, p, g);
    }
  }
  closedir(d);
  for (auto& u : unter) korbOrdner(tag, u, tiefe + 1, fn);
}

void papierkorbListe(std::function<void(const String& tag, const String& pfad, uint32_t groesse)> fn) {
  DIR* d = opendir("/sd/.rahmen/papierkorb");
  if (!d) return;
  std::vector<String> tage;
  while (struct dirent* e = readdir(d)) if (e->d_type == DT_DIR && strlen(e->d_name) == 8) tage.push_back(e->d_name);
  closedir(d);
  std::sort(tage.begin(), tage.end(), std::greater<String>());
  for (auto& t : tage) korbOrdner(t, "", 0, fn);
}

bool wiederherstellen(const String& tag, const String& pfad) {
  if (tag.length() != 8 || tag.indexOf('/') >= 0 || tag.indexOf('.') >= 0 || !pfadErlaubt(pfad, false)) return false;
  String von = ".rahmen/papierkorb/" + tag + "/";
  struct stat st;
  String ziel = pfad;
  if (stat(("/sd/" + ziel).c_str(), &st) == 0) return false;   // gibt es schon
  bool ok = verschieben(von + pfad, ziel);
  if (ok) {
    String mini = miniPfad(pfad);
    if (stat(("/sd/" + von + mini).c_str(), &st) == 0) verschieben(von + mini, mini);
    hinzu(ziel);
  }
  logf("Wiederhergestellt: %s %s", pfad.c_str(), ok ? "" : "FEHLER");
  return ok;
}

static void baumLoeschen(const String& voll, int tiefe) {
  if (tiefe > 8) return;
  DIR* d = opendir(voll.c_str());
  if (!d) { remove(voll.c_str()); return; }
  std::vector<String> inhalt;
  std::vector<bool> ordner;
  while (struct dirent* e = readdir(d)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    inhalt.push_back(voll + "/" + e->d_name);
    ordner.push_back(e->d_type == DT_DIR);
  }
  closedir(d);
  for (size_t i = 0; i < inhalt.size(); i++) {
    if (ordner[i]) baumLoeschen(inhalt[i], tiefe + 1);
    else remove(inhalt[i].c_str());
    if ((i & 31) == 0) vTaskDelay(1);
  }
  rmdir(voll.c_str());
}

void papierkorbLeeren(int aelterAlsTage) {
  DIR* d = opendir("/sd/.rahmen/papierkorb");
  if (!d) return;
  std::vector<String> weg;
  String grenze = "99999999";
  time_t t = time(nullptr);
  if (aelterAlsTage > 0) {
    if (t < 1700000000) { closedir(d); return; }   // ohne Uhrzeit nichts automatisch löschen
    t -= aelterAlsTage * 86400L;
    struct tm z; localtime_r(&t, &z);
    char b[12]; snprintf(b, sizeof b, "%04d%02d%02d", z.tm_year + 1900, z.tm_mon + 1, z.tm_mday);
    grenze = b;
  }
  while (struct dirent* e = readdir(d))
    if (e->d_type == DT_DIR && strlen(e->d_name) == 8 && String(e->d_name) < grenze) weg.push_back(e->d_name);
  closedir(d);
  for (auto& w : weg) { baumLoeschen("/sd/.rahmen/papierkorb/" + w, 0); logf("Papierkorb geleert: %s", w.c_str()); }
}

}  // namespace medien
