// Bedienung am Rahmen – siehe ui.h
//
// Zeichnen nur hier (Anzeige-Task, Kern 0, wie der Panel-Interrupt): große Schreibzugriffe auf den Bildspeicher
// vom anderen Kern lassen das Panel flackern (nur das Video nutzt beide Kerne, mit niedrigerem Pixeltakt).
#include "ui.h"
#include "lotto.h"
#include "board.h"
#include "jpeg.h"
#include "medien.h"
#include "video.h"
#include "netz.h"
#include "ton.h"
#include "einstellungen.h"
#include "schriften.h"
#include "web.h"
#include <esp_task_wdt.h>
#include <esp_ota_ops.h>
#include <freertos/queue.h>
#include <sys/stat.h>

namespace ui {

using namespace board;

// ---------- Farben ----------
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
const uint16_t HG = rgb(16, 20, 26), KACHEL = rgb(36, 52, 78), KACHEL_HELL = rgb(56, 78, 112), WEISS = 0xFFFF,
               GRAU = rgb(170, 178, 190), GRUEN = rgb(46, 125, 50), ROT = rgb(183, 28, 28), GELB = rgb(249, 168, 37),
               BLAU = rgb(25, 118, 210), SCHWARZ = 0;

// ---------- Zustand ----------
enum Seite { DIASHOW, MENUE, VIDEOS, VIDEO, ANLEITUNG, EINRICHTEN, HINWEIS, UPDATE };
static Seite seite = DIASHOW;
static bool einrichtenVonSelbst = false;   // Einrichtungsseite kam automatisch (keine Fotos, kein WLAN) – nicht per Knopf
static bool dunkel = true;               // Bildschirm aus
static bool manuellAus = false;          // "Ausschalten" gedrückt: aus bis zum nächsten Antippen
static uint32_t wachBis = 0;             // millis(): außerhalb der Zeiten so lange an (nach Antippen)
static bool wachAktiv = false;
static uint32_t letzteBeruehrung = 0;
static uint32_t naechstesFotoUm = 0;
static bool diashowPause = false;
static int anleitungSeite = 0, videoSeite = 0;
static String fotoPfad;
static uint32_t fotoDatum = 0;
static bool fotoGezeigt = false;
static uint32_t gezeichneterStand = 0;
static String hinweisArt;
static bool updateLaeuft = false;
static uint16_t* menueHg = nullptr;      // abgedunkeltes Foto hinter dem Menü

struct Knopf { int x, y, b, h; int id; };
static std::vector<Knopf> knoepfe;

enum : int {
  K_ZURUECK = 1, K_WEITER, K_VIDEOS, K_PAUSE, K_ANLEITUNG, K_AUS, K_SCHLIESSEN, K_SEITE_ZURUECK, K_SEITE_WEITER,
  K_VIDEO_START = 100, K_VIDEO_WEITER = 200, K_VIDEO_ENDE, K_VIDEO_NEU, K_WLAN, K_EINLESEN, K_EINRICHTEN_ENDE, K_FOTOS
};

// Aufträge von anderen Tasks
struct Auftrag { uint8_t art; char pfad[220]; int x, y; };
enum : uint8_t { A_FOTO = 1, A_VIDEO, A_WECKEN, A_EINST, A_NEU, A_TIPP, A_WISCH, A_UPDATE_AN, A_UPDATE_AUS };
static QueueHandle_t auftraege;

// ======================================================================
// Zeichenhilfen
// ======================================================================
static const uint8_t* aktSchrift = nullptr;
static void schrift(const uint8_t* s) {
  if (s == aktSchrift) return;
  anzeige.unloadFont();
  anzeige.loadFont(s);
  aktSchrift = s;
}

static void text(const String& t, int x, int y, uint16_t farbe, const uint8_t* s, uint8_t datum = lgfx::top_left) {
  schrift(s);
  anzeige.setTextDatum(datum);
  anzeige.setTextColor(farbe);
  anzeige.drawString(t, x, y);
}
static void textSchatten(const String& t, int x, int y, const uint8_t* s, uint8_t datum) {
  text(t, x + 2, y + 2, SCHWARZ, s, datum);
  text(t, x, y, WEISS, s, datum);
}
// Zeilenumbruch: Text in Breite b umbrechen, gibt die Höhe zurück
static int absatz(const String& t, int x, int y, int b, uint16_t farbe, const uint8_t* s, int zeilenAbstand = 0) {
  schrift(s);
  anzeige.setTextDatum(lgfx::top_left);
  anzeige.setTextColor(farbe);
  int zh = zeilenAbstand ? zeilenAbstand : anzeige.fontHeight() + 6;
  int yy = y;
  int start = 0;
  while (start < (int)t.length()) {
    int nl = t.indexOf('\n', start);
    String teil = t.substring(start, nl < 0 ? t.length() : nl);
    start = nl < 0 ? t.length() : nl + 1;
    String zeile;
    int p = 0;
    while (p <= (int)teil.length()) {
      int sp = teil.indexOf(' ', p);
      String wort = teil.substring(p, sp < 0 ? teil.length() : sp);
      String probe = zeile.length() ? zeile + " " + wort : wort;
      if (anzeige.textWidth(probe) > b && zeile.length()) {
        anzeige.drawString(zeile, x, yy); yy += zh; zeile = wort;
      } else zeile = probe;
      if (sp < 0) break;
      p = sp + 1;
    }
    anzeige.drawString(zeile, x, yy); yy += zh;
  }
  return yy - y;
}

// Symbole (einfache Formen, gut erkennbar)
enum Symbol { S_KEIN, S_LINKS, S_RECHTS, S_FILM, S_PAUSE, S_PLAY, S_FRAGE, S_AUS, S_X, S_STOP, S_NEU, S_WLAN, S_KARTE, S_FOTO };
static void symbol(Symbol s, int cx, int cy, int g, uint16_t f) {
  switch (s) {
    case S_LINKS: anzeige.fillTriangle(cx - g, cy, cx + g / 2, cy - g, cx + g / 2, cy + g, f); break;
    case S_RECHTS: case S_PLAY: anzeige.fillTriangle(cx + g, cy, cx - g / 2, cy - g, cx - g / 2, cy + g, f); break;
    case S_PAUSE: anzeige.fillRect(cx - g * 2 / 3, cy - g, g / 2, g * 2, f); anzeige.fillRect(cx + g / 6, cy - g, g / 2, g * 2, f); break;
    case S_STOP: anzeige.fillRect(cx - g * 3 / 4, cy - g * 3 / 4, g * 3 / 2, g * 3 / 2, f); break;
    case S_FILM:
      anzeige.fillRoundRect(cx - g * 4 / 3, cy - g, g * 8 / 3, g * 2, 6, f);
      for (int i = 0; i < 4; i++) {
        int x = cx - g * 4 / 3 + 8 + i * (g * 8 / 3 - 16) / 3 - 4;
        anzeige.fillRect(x, cy - g + 6, 10, 10, KACHEL); anzeige.fillRect(x, cy + g - 16, 10, 10, KACHEL);
      }
      anzeige.fillTriangle(cx + g / 2, cy, cx - g / 3, cy - g / 2, cx - g / 3, cy + g / 2, KACHEL);
      break;
    case S_FRAGE:
      anzeige.fillCircle(cx, cy, g, f);
      text("?", cx, cy + 2, KACHEL, schrift::Fett56, lgfx::middle_center);
      break;
    case S_AUS:
      for (int r = g - 5; r <= g; r++) anzeige.drawArc(cx, cy, r, r - 1, -55, 235, f);
      anzeige.fillArc(cx, cy, g, g - 7, 300, 600, f);
      anzeige.fillRect(cx - 4, cy - g - 4, 8, g + 4, f);
      break;
    case S_X:
      for (int d = -4; d <= 4; d++) { anzeige.drawLine(cx - g + d, cy - g, cx + g + d, cy + g, f); anzeige.drawLine(cx + g + d, cy - g, cx - g + d, cy + g, f); }
      break;
    case S_NEU:
      anzeige.fillArc(cx, cy, g, g - 8, 40, 330, f);
      anzeige.fillTriangle(cx + g + 6, cy - 4, cx + g - 14, cy - 4, cx + g - 4, cy + 14, f);
      break;
    case S_WLAN:
      for (int i = 0; i < 3; i++) anzeige.fillArc(cx, cy + g * 2 / 3, g * (i + 1) / 3 + 6, g * (i + 1) / 3, 225, 315, f);
      anzeige.fillCircle(cx, cy + g * 2 / 3, 6, f);
      break;
    case S_KARTE:
      anzeige.fillRoundRect(cx - g * 2 / 3, cy - g, g * 4 / 3, g * 2, 6, f);
      anzeige.fillTriangle(cx + g * 2 / 3 - g / 2, cy - g, cx + g * 2 / 3 + 1, cy - g, cx + g * 2 / 3 + 1, cy - g + g / 2, KACHEL);
      break;
    case S_FOTO:
      anzeige.fillRoundRect(cx - g * 4 / 3, cy - g, g * 8 / 3, g * 2, 8, f);
      anzeige.fillTriangle(cx - g, cy + g - 8, cx - g / 4, cy - g / 4, cx + g / 2, cy + g - 8, KACHEL);
      anzeige.fillCircle(cx + g * 2 / 3, cy - g / 3, g / 4, KACHEL);
      break;
    default: break;
  }
}

static void knopf(int x, int y, int b, int h, const String& t, Symbol s, int id, uint16_t farbe = KACHEL, uint16_t tf = WEISS) {
  anzeige.fillRoundRect(x, y, b, h, 22, farbe);
  anzeige.drawRoundRect(x, y, b, h, 22, KACHEL_HELL);
  anzeige.drawRoundRect(x + 1, y + 1, b - 2, h - 2, 21, KACHEL_HELL);
  if (s != S_KEIN && h >= 140) {
    symbol(s, x + b / 2, y + h / 2 - 28, 30, tf);
    text(t, x + b / 2, y + h - 30, tf, schrift::Fett40, lgfx::middle_center);
  } else if (s != S_KEIN) {
    symbol(s, x + 50, y + h / 2, 22, tf);
    text(t, x + 90 + (b - 90) / 2, y + h / 2 + 2, tf, schrift::Fett40, lgfx::middle_center);
  } else {
    text(t, x + b / 2, y + h / 2 + 2, tf, schrift::Fett40, lgfx::middle_center);
  }
  knoepfe.push_back({x, y, b, h, id});
}

// Dekodiertes Bild (bereits passend gedreht) in den Hinterpuffer setzen; x/y in Bildschirmlogik
static void bildSetzen(const uint16_t* q, int b, int h, int x, int y) {
  if (gedreht()) { x = BREITE - x - b; y = HOEHE - y - h; }
  uint16_t* fb = hinterpuffer();
  for (int r = 0; r < h; r++) {
    int yy = y + r;
    if (yy < 0 || yy >= HOEHE) continue;
    int x0 = max(0, x), x1 = min(BREITE, x + b);
    if (x1 > x0) memcpy(fb + yy * BREITE + x0, q + r * b + (x0 - x), (x1 - x0) * 2);
  }
}

// Wo steckt die Anzeige gerade? (für die Meldung nach einem Wächter-Neustart)
volatile uint8_t stelle = 0;

// Liest die Anzeige ein Foto, während der Webserver schreibt, kann der Zugriff auf die Karte lange warten
// (FAT-Sperre). Das ist kein Hänger: der Wächter pausiert so lange für diese Aufgabe, der Upload lässt Vortritt.
struct Lesezugriff {
  bool ueberwacht;
  Lesezugriff() { ueberwacht = esp_task_wdt_status(nullptr) == ESP_OK; if (ueberwacht) esp_task_wdt_delete(nullptr); sdVorrang(true); }
  ~Lesezugriff() { sdVorrang(false); if (ueberwacht) { esp_task_wdt_add(nullptr); esp_task_wdt_reset(); } }
};

static uint8_t* dateiLesen(const String& rel, size_t& n, size_t maxGroesse) {
  n = 0;
  uint8_t stelleVorher = stelle;
  stelle = 10;
  Lesezugriff zugriff;
  FILE* f = fopen(("/sd/" + rel).c_str(), "rb");
  stelle = stelleVorher;
  if (!f) return nullptr;
  fseek(f, 0, SEEK_END);
  long g = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (g <= 0 || (size_t)g > maxGroesse) { fclose(f); return nullptr; }
  uint8_t* d = (uint8_t*)heap_caps_malloc(g, MALLOC_CAP_SPIRAM);
  if (d && fread(d, 1, g, f) != (size_t)g) { free(d); d = nullptr; }
  fclose(f);
  if (d) n = g;
  return d;
}

// Bild-Datei (beliebige Größe) passend in einen Rahmen x,y,b,h setzen (zentriert)
static bool bildInRahmen(const String& rel, int x, int y, int b, int h) {
  size_t n;
  uint8_t* d = dateiLesen(rel, n, 4 * 1024 * 1024);
  if (!d) return false;
  uint16_t* out = nullptr; int ob, oh;
  bool ok = jpeg::dekodieren(d, n, b, h, gedreht(), &out, ob, oh);
  free(d);
  if (!ok) return false;
  bildSetzen(out, ob, oh, x + (b - ob) / 2, y + (h - oh) / 2);
  heap_caps_free(out);
  return true;
}

// ======================================================================
// Zeit / Zeitplan
// ======================================================================
static bool zeitplanAn() {
  if (!einst.timerAn) return true;
  if (!netz::zeitOk()) return true;   // Uhrzeit unbekannt: lieber an (bis die Zeit da ist)
  time_t t = time(nullptr);
  struct tm z; localtime_r(&t, &z);
  int m = z.tm_hour * 60 + z.tm_min;
  int a = einst.anMin, b = einst.ausMin;
  if (a == b) return true;
  return a < b ? (m >= a && m < b) : (m >= a || m < b);
}

static String uhrText() {
  if (!netz::zeitOk()) return "--:--";
  time_t t = time(nullptr);
  struct tm z; localtime_r(&t, &z);
  char b[8]; snprintf(b, sizeof b, "%d:%02d", z.tm_hour, z.tm_min);
  return b;
}
static String datumHeute() {
  if (!netz::zeitOk()) return "";
  time_t t = time(nullptr);
  struct tm z; localtime_r(&t, &z);
  static const char* TAGE[] = {"Sonntag", "Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag", "Samstag"};
  static const char* MON[] = {"Januar", "Februar", "März", "April", "Mai", "Juni", "Juli", "August", "September", "Oktober", "November", "Dezember"};
  char b[64]; snprintf(b, sizeof b, "%s, %d. %s", TAGE[z.tm_wday], z.tm_mday, MON[z.tm_mon]);
  return b;
}
static String minText(int m) { char b[8]; snprintf(b, sizeof b, "%d:%02d", m / 60, m % 60); return b; }

// ======================================================================
// Bildschirme
// ======================================================================
static void abdunkeln(uint16_t* p, size_t n) {   // ~37 % Helligkeit
  for (size_t i = 0; i < n; i++) { uint16_t v = p[i]; p[i] = ((v >> 2) & 0x39E7) + ((v >> 3) & 0x18E3); }
}

static void kopfzeile(const String& titel, bool mitUhr = true) {
  text(titel, 40, 46, WEISS, schrift::Fett56, lgfx::middle_left);
  if (mitUhr) text(uhrText(), BREITE - 40, 46, GRAU, schrift::Fett40, lgfx::middle_right);
}

static void hintergrundMenue() {
  if (menueHg) memcpy(hinterpuffer(), menueHg, BREITE * HOEHE * 2);
  else anzeige.fillScreen(HG);
}

static void menueZeichnen() {
  knoepfe.clear();
  hintergrundMenue();
  // Uhr und Datum groß
  text(uhrText(), 40, 20, WEISS, schrift::Uhr120);
  text(datumHeute(), 44, 150, GRAU, schrift::Fett40);
  knopf(BREITE - 290, 30, 250, 110, "Schließen", S_KEIN, K_SCHLIESSEN, KACHEL_HELL);
  const int B = 300, H = 160, G = 30, X0 = (BREITE - 3 * B - 2 * G) / 2, Y1 = 208, Y2 = Y1 + H + 20;   // endet bei 548: Platz für Hinweiszeile
  knopf(X0, Y1, B, H, "Zurück", S_LINKS, K_ZURUECK);
  knopf(X0 + B + G, Y1, B, H, "Videos", S_FILM, K_VIDEOS, BLAU);
  knopf(X0 + 2 * (B + G), Y1, B, H, "Weiter", S_RECHTS, K_WEITER);
  knopf(X0, Y2, B, H, diashowPause ? "Fortsetzen" : "Anhalten", diashowPause ? S_PLAY : S_PAUSE, K_PAUSE);
  knopf(X0 + B + G, Y2, B, H, "Anleitung", S_FRAGE, K_ANLEITUNG);
  knopf(X0 + 2 * (B + G), Y2, B, H, "Ausschalten", S_AUS, K_AUS, rgb(90, 40, 40));
  // Hinweis, wenn etwas nicht stimmt (dezent, unten)
  String h;
  if (!netz::wlanEingestellt()) h = "WLAN ist noch nicht eingerichtet – siehe Anleitung.";
  else if (!netz::verbunden()) h = "Keine Verbindung zum WLAN. Fotos laufen trotzdem weiter.";
  else if (!netz::zeitOk()) h = "Uhrzeit noch unbekannt – der Rahmen bleibt vorerst immer an.";
  uint16_t farbe = GELB;
  if (!h.length()) {   // sonst nichts zu melden: Bitcoin-Lotto (falls eingeschaltet)
    h = lotto::menueText();
    if (!lotto::stand().gewonnen) farbe = GRAU;
  }
  if (h.length()) text(h, BREITE / 2, HOEHE - 22, farbe, schrift::Normal24, lgfx::middle_center);
  zeigen();
}

// Videoseite mit Blättern: zusätzliche Knopfleiste, wenn mehr als eine Seite
static void videosZeichnenMitLeiste() {
  int n = medien::videoAnzahl();
  int seiten = (n + 5) / 6;
  knoepfe.clear();
  anzeige.fillScreen(HG);
  kopfzeile("Videos", false);
  knopf(BREITE - 460, 12, 420, 72, "Zu den Fotos", S_FOTO, K_SCHLIESSEN, KACHEL_HELL);
  if (n == 0) {
    absatz("Hier sind noch keine Videos.\n\nVideos kommen über das Handy oder den Computer auf den Rahmen – wie das geht, "
           "steht in der Anleitung (Seite „Neue Fotos und Videos“).", 60, 150, BREITE - 120, WEISS, schrift::Fett40);
    zeigen();
    return;
  }
  if (videoSeite >= seiten) videoSeite = seiten - 1;
  if (videoSeite < 0) videoSeite = 0;
  const int PRO = 6, SP = 3, B = 272, H = 153, GX = 40, X0 = (BREITE - 3 * B - 2 * GX) / 2, Y0 = 100, ZH = 208;
  for (int i = 0; i < PRO; i++) {
    int idx = videoSeite * PRO + i;
    medien::Info v;
    if (!medien::video(idx, v)) break;
    int x = X0 + (i % SP) * (B + GX), y = Y0 + (i / SP) * ZH;
    anzeige.fillRoundRect(x - 4, y - 4, B + 8, H + 8, 10, KACHEL);
    if (!bildInRahmen(medien::miniPfad(v.pfad), x, y, B, H)) {
      anzeige.fillRect(x, y, B, H, KACHEL_HELL);
      symbol(S_FILM, x + B / 2, y + H / 2, 36, WEISS);
    }
    anzeige.fillCircle(x + B / 2, y + H / 2, 30, 0);
    anzeige.drawCircle(x + B / 2, y + H / 2, 30, WEISS);
    symbol(S_PLAY, x + B / 2 + 4, y + H / 2, 16, WEISS);
    char d[12]; uint32_t s = (v.dauerMs + 500) / 1000;
    snprintf(d, sizeof d, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
    anzeige.fillRoundRect(x + B - 86, y + H - 38, 80, 32, 8, 0);
    text(d, x + B - 46, y + H - 21, WEISS, schrift::Normal24, lgfx::middle_center);
    String titel = medien::titelAusName(v.pfad);
    if (!titel.length()) titel = medien::datumText(v.datum);
    schrift(schrift::Fett30);
    while (titel.length() > 3 && anzeige.textWidth(titel) > B) titel = titel.substring(0, titel.length() - 4) + "…";
    text(titel, x + B / 2, y + H + 22, WEISS, schrift::Fett30, lgfx::middle_center);
    knoepfe.push_back({x, y, B, H + 44, K_VIDEO_START + idx});
  }
  const int LY = HOEHE - 92;
  if (seiten <= 1) { zeigen(); return; }
  if (videoSeite > 0) knopf(28, LY, 300, 80, "Zurück", S_LINKS, K_SEITE_ZURUECK);
  if (videoSeite < seiten - 1) knopf(BREITE - 328, LY, 300, 80, "Weiter", S_RECHTS, K_SEITE_WEITER);
  char t[32]; snprintf(t, sizeof t, "Seite %d von %d", videoSeite + 1, seiten);
  text(t, BREITE / 2, LY + 40, GRAU, schrift::Fett30, lgfx::middle_center);
  zeigen();
}

static void videoSteuerungZeichnen() {
  knoepfe.clear();
  sichtbarNachHinten();
  // untere Leiste über dem Video
  anzeige.fillRect(0, HOEHE - 210, BREITE, 210, rgb(10, 12, 16));
  uint32_t p = video::positionMs(), d = video::dauerMs();
  int bx = 60, bb = BREITE - 120, by = HOEHE - 190;
  anzeige.fillRoundRect(bx, by, bb, 16, 8, KACHEL_HELL);
  if (d) anzeige.fillRoundRect(bx, by, max(16, (int)((uint64_t)bb * p / d)), 16, 8, BLAU);
  char t[40];
  snprintf(t, sizeof t, "%lu:%02lu von %lu:%02lu", (unsigned long)(p / 60000), (unsigned long)(p / 1000 % 60),
           (unsigned long)(d / 60000), (unsigned long)(d / 1000 % 60));
  text(t, BREITE / 2, by + 44, GRAU, schrift::Fett30, lgfx::middle_center);
  const int B = 300, H = 100, Y = HOEHE - 118, G = 30, X0 = (BREITE - 3 * B - 2 * G) / 2;
  knopf(X0, Y, B, H, "Von vorn", S_NEU, K_VIDEO_NEU);
  knopf(X0 + B + G, Y, B, H, "Weiter", S_PLAY, K_VIDEO_WEITER, GRUEN);
  knopf(X0 + 2 * (B + G), Y, B, H, "Beenden", S_STOP, K_VIDEO_ENDE, rgb(90, 40, 40));
  zeigen();
}

static String anleitungText(int s) {
  String an = minText(einst.anMin), aus = minText(einst.ausMin);
  switch (s) {
    case 0: return "Der Bilderrahmen zeigt Ihre Fotos – eines nach dem anderen, ganz von selbst.\n\n"
                   "Tippen Sie einmal auf das Bild. Dann erscheint ein Menü mit großen Knöpfen.\n\n"
                   "Mit dem Finger nach links oder rechts wischen blättert direkt zum nächsten oder vorigen Foto.";
    case 1: return "„Zurück“ und „Weiter“: voriges oder nächstes Foto.\n"
                   "„Anhalten“: das Foto bleibt stehen, bis Sie „Fortsetzen“ drücken.\n"
                   "„Videos“: zeigt alle Videos. Ein Video antippen – es startet.\n"
                   "„Ausschalten“: der Bildschirm wird dunkel. Antippen schaltet ihn wieder ein.\n\n"
                   "Das Menü verschwindet nach " + String(einst.menueMin) + " Minuten von allein.";
    case 2: return "Während ein Video läuft, einmal auf den Bildschirm tippen: Das Video hält an.\n\n"
                   "Dann gibt es drei Knöpfe: „Weiter“ spielt weiter, „Von vorn“ beginnt neu, „Beenden“ führt zurück zur Videoauswahl.";
    case 3: return einst.timerAn
                   ? "Der Rahmen schaltet sich jeden Tag um " + an + " Uhr ein und um " + aus + " Uhr aus.\n\n"
                     "Ist er aus, genügt einmal Antippen: Er geht für " + String(einst.wachMin) + " Minuten an und danach von selbst wieder aus.\n\n"
                     "Die Uhrzeit holt er sich aus dem Internet – auch bei Sommer- und Winterzeit."
                   : "Der Rahmen ist immer eingeschaltet (der Zeitplan ist abgeschaltet).\n\n"
                     "Mit „Ausschalten“ im Menü wird der Bildschirm dunkel. Antippen schaltet ihn wieder ein.";
    case 4: return "";   // Fotos hinzufügen: eigene Seite mit QR-Code
    case 5: return "Bildschirm bleibt dunkel: einmal antippen.\n"
                   "Es hängt etwas: Stecker ziehen, 10 Sekunden warten, wieder einstecken. Es geht nichts verloren.\n"
                   "Neues WLAN (z. B. neuer Router): auf der nächsten Seite „WLAN einrichten“ drücken.\n"
                   "Die Speicherkarte bitte nur tauschen, wenn der Stecker gezogen ist.";
    default: return "";
  }
}
static const char* ANLEITUNG_TITEL[] = {"So funktioniert's", "Das Menü", "Videos ansehen", "Wann ist der Rahmen an?",
                                         "Neue Fotos und Videos", "Wenn etwas nicht klappt", "Technik"};
static constexpr int ANLEITUNG_SEITEN = 7;

static void qr(const String& inhalt, int x, int y, int groesse) {
  anzeige.fillRoundRect(x - 14, y - 14, groesse + 28, groesse + 28, 12, WEISS);
  anzeige.qrcode(inhalt.c_str(), x, y, groesse, 6);
}

static void anleitungZeichnen() {
  knoepfe.clear();
  anzeige.fillScreen(HG);
  char z[16]; snprintf(z, sizeof z, "%d / %d", anleitungSeite + 1, ANLEITUNG_SEITEN);
  kopfzeile(ANLEITUNG_TITEL[anleitungSeite], false);
  text(z, BREITE - 330, 46, GRAU, schrift::Fett30, lgfx::middle_right);
  knopf(BREITE - 290, 12, 250, 72, "Schließen", S_KEIN, K_SCHLIESSEN, KACHEL_HELL);
  anzeige.fillRect(40, 96, BREITE - 80, 3, KACHEL_HELL);
  if (anleitungSeite == 4) {
    String adr = netz::adresse();
    if (netz::verbunden()) {
      absatz("1. Handy oder Computer muss im selben WLAN sein.\n2. Den Code mit der Handy-Kamera scannen oder die Adresse eintippen.\n"
             "3. Auf „Fotos oder Videos hinzufügen“ tippen und auswählen.",
             40, 120, 600, WEISS, schrift::Normal30);
      text("Adresse:", 40, 380, GRAU, schrift::Fett30);
      text(adr, 40, 420, WEISS, schrift::Fett40);
      text("oder " + netz::hostname() + ".local", 40, 470, GRAU, schrift::Normal30);
      qr(adr, 700, 130, 280);
    } else {
      absatz("Der Rahmen ist gerade nicht mit dem WLAN verbunden. Fotos lassen sich erst wieder hinzufügen, wenn die Verbindung steht.\n\n"
             "Ist das WLAN neu? Dann auf der letzten Seite „WLAN einrichten“ drücken.",
             40, 130, BREITE - 80, WEISS, schrift::Normal30);
    }
  } else if (anleitungSeite == 6) {
    String t = "Version " + String(esp_app_get_description()->version) + "\n" + netz::zustandText() + "\n";
    if (netz::verbunden()) t += "Adresse: " + netz::adresse() + "\n";
    t += "Fotos: " + String(medien::anzahl(medien::FOTO)) + "   Videos: " + String(medien::anzahl(medien::VIDEO)) + "\n";
    if (sdOk()) t += "Speicherkarte: " + String((uint32_t)(sdFrei() >> 20)) + " MB frei\n";
    else t += "Speicherkarte: nicht lesbar\n";
    t += "Uhrzeit: " + netz::zeitQuelle();
    absatz(t, 40, 116, BREITE - 80, WEISS, schrift::Normal30);
    knopf(40, 380, 450, 110, "WLAN einrichten", S_WLAN, K_WLAN);
    knopf(530, 380, 450, 110, "Karte neu einlesen", S_KARTE, K_EINLESEN);
  } else {
    absatz(anleitungText(anleitungSeite), 40, 120, BREITE - 80, WEISS, schrift::Normal30, 44);
  }
  if (anleitungSeite > 0) knopf(40, HOEHE - 92, 300, 80, "Zurück", S_LINKS, K_SEITE_ZURUECK);
  if (anleitungSeite < ANLEITUNG_SEITEN - 1) knopf(BREITE - 340, HOEHE - 92, 300, 80, "Weiter", S_RECHTS, K_SEITE_WEITER);
  zeigen();
}

static void einrichtenZeichnen() {
  knoepfe.clear();
  anzeige.fillScreen(HG);
  kopfzeile("WLAN einrichten", false);
  anzeige.fillRect(40, 96, BREITE - 80, 3, KACHEL_HELL);
  String wifiQr = "WIFI:T:WPA;S:" + netz::apName() + ";P:" + netz::apKennwort() + ";;";
  text("1. Mit dem Handy verbinden", 40, 118, WEISS, schrift::Fett30);
  qr(wifiQr, 60, 170, 220);
  text("WLAN: " + netz::apName(), 40, 420, GRAU, schrift::Normal24);
  text("Kennwort: " + netz::apKennwort(), 40, 452, WEISS, schrift::Fett30);
  text("2. Diese Seite öffnen", 540, 118, WEISS, schrift::Fett30);
  qr(netz::apAdresse(), 560, 170, 220);
  text(netz::apAdresse(), 540, 420, WEISS, schrift::Fett30);
  absatz("Code 1 mit der Handy-Kamera scannen und „Verbinden“ tippen. Danach Code 2 scannen und das eigene WLAN auswählen.",
         40, 490, BREITE - 80, GRAU, schrift::Normal24, 30);
  if (netz::wlanEingestellt()) knopf(BREITE - 290, 12, 250, 72, "Fertig", S_KEIN, K_EINRICHTEN_ENDE, KACHEL_HELL);
  zeigen();
}

static void hinweisZeichnen(const String& titel, const String& t, bool mitQr) {
  knoepfe.clear();
  anzeige.fillScreen(HG);
  kopfzeile(titel, true);
  anzeige.fillRect(40, 96, BREITE - 80, 3, KACHEL_HELL);
  int breite = mitQr ? 600 : BREITE - 80;
  absatz(t, 40, 130, breite, WEISS, schrift::Normal30, 42);
  if (mitQr) {
    String adr = netz::adresse();
    if (adr.length()) { qr(adr, 700, 140, 260); text(adr, 830, 450, WEISS, schrift::Fett30, lgfx::top_center); }
  }
  knopf(40, HOEHE - 110, 360, 90, "Anleitung", S_FRAGE, K_ANLEITUNG);
  zeigen();
}

// ======================================================================
// Diashow
// ======================================================================
static void fotoUeberlagerungen() {
  if (einst.datumZeigen && fotoDatum) textSchatten(medien::datumText(fotoDatum), 24, HOEHE - 20, schrift::Fett30, lgfx::bottom_left);
  if (einst.uhrZeigen && netz::zeitOk()) textSchatten(uhrText(), BREITE - 24, HOEHE - 16, schrift::Fett40, lgfx::bottom_right);
  if (einst.lottoAn && lotto::stand().gewonnen) {   // Gewinn nicht übersehen: auf jedem Foto
    anzeige.fillRoundRect(40, 20, BREITE - 80, 92, 16, GELB);
    text("Bitcoin-Lotto: GEWONNEN!", BREITE / 2, 48, rgb(20, 20, 20), schrift::Fett40, lgfx::middle_center);
    text("Bitte gleich in der Familie Bescheid geben.", BREITE / 2, 92, rgb(20, 20, 20), schrift::Normal24, lgfx::middle_center);
  }
}

static bool fotoLaden(const medien::Info& i) {
  size_t frei = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
  size_t maxDatei = frei > 2600000 ? frei - 1400000 : 1200000;
  size_t n;
  uint8_t* d = dateiLesen(i.pfad, n, maxDatei);
  if (!d) { logf("Foto nicht lesbar: %s", i.pfad.c_str()); return false; }
  jpeg::Info ji;
  bool ok = jpeg::info(d, n, ji);
  uint16_t* fb = hinterpuffer();
  if (ok && ji.breite == BREITE && ji.hoehe == HOEHE && ji.ausrichtung == 1) {
    ok = jpeg::dekodierenBlock(d, n, fb, BREITE, HOEHE, gedreht());   // unsere aufbereiteten Fotos: schnellster Weg
  } else if (ok) {
    uint16_t* out = nullptr; int b, h;
    ok = jpeg::dekodieren(d, n, BREITE, HOEHE, gedreht(), &out, b, h);
    if (ok) {
      memset(fb, 0, BREITE * HOEHE * 2);
      bildSetzen(out, b, h, (BREITE - b) / 2, (HOEHE - h) / 2);
      heap_caps_free(out);
    }
  }
  free(d);
  if (!ok) { logf("Foto nicht darstellbar: %s", i.pfad.c_str()); return false; }
  fotoPfad = i.pfad;
  fotoDatum = i.datum;
  fotoUeberlagerungen();
  return true;
}

static void hinweisPruefen();

static void naechstesFoto(int richtung) {
  for (int versuch = 0; versuch < 6; versuch++) {
    medien::Info i;
    if (!medien::naechstesFoto(i, richtung)) { fotoGezeigt = false; hinweisPruefen(); return; }
    esp_task_wdt_reset();
    stelle = 6;
    bool geladen = fotoLaden(i);
    stelle = 7;
    if (geladen) {
      zeigen();
      fotoGezeigt = true;
      naechstesFotoUm = millis() + einst.dauerS * 1000UL;
      return;
    }
    medien::fehlerMerken(i.pfad);
  }
  naechstesFotoUm = millis() + 5000;
}

static bool fotoDirekt(const String& pfad) {
  medien::Info i;
  if (!medien::finden(pfad, i) || i.art != medien::FOTO) return false;
  if (!fotoLaden(i)) return false;
  zeigen();
  fotoGezeigt = true;
  naechstesFotoUm = millis() + einst.dauerS * 1000UL;
  return true;
}

// Was soll statt der Diashow erscheinen? (keine Karte, keine Fotos …) – setzt seite = HINWEIS oder DIASHOW
static void hinweisPruefen() {
  String art, titel, t;
  bool mitQr = false;
  if (!sdOk()) {
    art = sdKarteSteckt() ? "format" : "karte";
    titel = "Speicherkarte";
    t = sdKarteSteckt() ? "Die Speicherkarte kann nicht gelesen werden.\n\nSie muss einmal eingerichtet werden – das geht über die "
                          "Weboberfläche (Einstellungen → Speicherkarte). Dabei wird alles auf der Karte gelöscht."
                        : "Es steckt keine Speicherkarte im Rahmen.\n\nBitte zuerst den Stecker ziehen, dann die Karte einstecken "
                          "und den Stecker wieder einstecken.";
    mitQr = sdKarteSteckt();
  } else if (!medien::eingelesen() || (medien::liestEin() && medien::anzahl(medien::FOTO) == 0)) {
    art = "liest";
    titel = "Einen Moment …";
    t = "Die Fotos auf der Speicherkarte werden eingelesen.";
  } else if (medien::anzahl(medien::FOTO) == 0) {
    art = "leer";
    titel = "Noch keine Fotos";
    t = netz::verbunden() ? "Auf dem Rahmen sind noch keine Fotos.\n\nMit der Handy-Kamera den Code scannen und auf "
                            "„Fotos oder Videos hinzufügen“ tippen. Handy und Rahmen müssen im selben WLAN sein."
                          : "Auf dem Rahmen sind noch keine Fotos.\n\nSobald der Rahmen mit dem WLAN verbunden ist, "
                            "erscheint hier ein Code zum Scannen mit dem Handy.";
    mitQr = netz::verbunden();
  }
  // Ganz neu (kein WLAN, keine Fotos): gleich die WLAN-Einrichtung zeigen
  if (art == "leer" && !netz::wlanEingestellt()) {
    if (!netz::einrichtungAktiv()) netz::einrichtenStarten();
    if (seite != EINRICHTEN) { seite = EINRICHTEN; einrichtenVonSelbst = true; einrichtenZeichnen(); }
    return;
  }
  if (seite == EINRICHTEN) {   // automatisch gezeigt, inzwischen gibt es Fotos: zur Diashow (Einrichtungs-WLAN bleibt an)
    if (!einrichtenVonSelbst) return;
    einrichtenVonSelbst = false;
    seite = DIASHOW;
    naechstesFoto(1);
    return;
  }
  if (art.length()) {
    if (seite != HINWEIS || hinweisArt != art) {
      seite = HINWEIS;
      hinweisArt = art;
      hinweisZeichnen(titel, t, mitQr);
    }
  } else if (seite == HINWEIS) {
    seite = DIASHOW;
    hinweisArt = "";
    naechstesFoto(1);
  }
}

// ======================================================================
// Seitenwechsel
// ======================================================================
static void menueSchliessen() {
  if (menueHg) { heap_caps_free(menueHg); menueHg = nullptr; }
  seite = DIASHOW;
  hinweisPruefen();
  if (seite == DIASHOW) {
    if (fotoGezeigt && fotoPfad.length() && fotoDirekt(fotoPfad)) {}
    else naechstesFoto(1);
  }
}

static void menueOeffnen() {
  seite = MENUE;
  if (!menueHg) menueHg = (uint16_t*)heap_caps_malloc(BREITE * HOEHE * 2, MALLOC_CAP_SPIRAM);
  if (menueHg) {
    memcpy(menueHg, vorderpuffer(), BREITE * HOEHE * 2);
    abdunkeln(menueHg, BREITE * HOEHE);
  }
  menueZeichnen();
}

static String letzterVideoPfad;
static void videoStarten(const String& pfad) {
  letzterVideoPfad = pfad;
  if (video::abspielen(pfad)) { seite = VIDEO; knoepfe.clear(); }
  else { seite = VIDEOS; videosZeichnenMitLeiste(); }
}

static void ausschalten() {
  if (video::laeuft()) video::stopp();
  if (menueHg) { heap_caps_free(menueHg); menueHg = nullptr; }
  licht(false);
  dunkel = true;
  wachAktiv = false;
  if (seite != HINWEIS && seite != EINRICHTEN) seite = DIASHOW;
  logf("Bildschirm aus");
}

static void einschalten() {
  if (!dunkel) return;
  dunkel = false;
  // Beim Einschalten gleich ein neues Foto (wirkt lebendig) – erst zeichnen, dann Licht an
  if (seite == DIASHOW) {
    hinweisPruefen();
    if (seite == DIASHOW) naechstesFoto(1);
  } else if (seite == EINRICHTEN) einrichtenZeichnen();
  else if (seite == HINWEIS) { hinweisArt = ""; hinweisPruefen(); }
  licht(true);
  logf("Bildschirm an");
}

// ======================================================================
// Eingaben
// ======================================================================
static int knopfBei(int x, int y) {
  for (auto& k : knoepfe) if (x >= k.x - 8 && x < k.x + k.b + 8 && y >= k.y - 8 && y < k.y + k.h + 8) return k.id;
  return 0;
}

static void tippVerarbeiten(int x, int y) {
  int k = knopfBei(x, y);
  switch (seite) {
    case DIASHOW: menueOeffnen(); break;
    case MENUE:
      if (k == K_SCHLIESSEN) menueSchliessen();
      else if (k == K_WEITER || k == K_ZURUECK) {
        if (menueHg) { heap_caps_free(menueHg); menueHg = nullptr; }
        seite = DIASHOW;
        naechstesFoto(k == K_WEITER ? 1 : -1);
      } else if (k == K_VIDEOS) { if (menueHg) { heap_caps_free(menueHg); menueHg = nullptr; } seite = VIDEOS; videoSeite = 0; videosZeichnenMitLeiste(); }
      else if (k == K_PAUSE) { diashowPause = !diashowPause; if (!diashowPause) naechstesFotoUm = millis() + einst.dauerS * 1000UL; menueZeichnen(); }
      else if (k == K_ANLEITUNG) { if (menueHg) { heap_caps_free(menueHg); menueHg = nullptr; } seite = ANLEITUNG; anleitungSeite = 0; anleitungZeichnen(); }
      else if (k == K_AUS) {
        // kurze Rückmeldung, dann dunkel
        knoepfe.clear();
        anzeige.fillScreen(HG);
        text("Bildschirm geht aus", BREITE / 2, HOEHE / 2 - 30, WEISS, schrift::Fett56, lgfx::middle_center);
        text("Zum Einschalten einfach antippen", BREITE / 2, HOEHE / 2 + 50, GRAU, schrift::Fett40, lgfx::middle_center);
        zeigen();
        vTaskDelay(pdMS_TO_TICKS(2500));
        manuellAus = true;
        ausschalten();
      } else menueSchliessen();   // daneben getippt: Menü zu (Foto wieder ganz sehen)
      break;
    case VIDEOS:
      if (k == K_SCHLIESSEN) menueSchliessen();
      else if (k == K_SEITE_WEITER) { videoSeite++; videosZeichnenMitLeiste(); }
      else if (k == K_SEITE_ZURUECK) { videoSeite--; videosZeichnenMitLeiste(); }
      else if (k >= K_VIDEO_START && k < K_VIDEO_START + 100 + 10000) {
        medien::Info v;
        if (medien::video(k - K_VIDEO_START, v)) videoStarten(v.pfad);
      }
      break;
    case VIDEO:
      if (!video::pausiert()) { video::pause(true); vTaskDelay(pdMS_TO_TICKS(60)); videoSteuerungZeichnen(); }
      else if (k == K_VIDEO_WEITER) { knoepfe.clear(); video::pause(false); }
      else if (k == K_VIDEO_NEU) {
        // aktuelles Video neu starten
        String p = letzterVideoPfad;
        video::stopp();
        videoStarten(p);
      } else if (k == K_VIDEO_ENDE) { video::stopp(); seite = VIDEOS; videosZeichnenMitLeiste(); }
      break;
    case ANLEITUNG:
      if (k == K_SCHLIESSEN) menueSchliessen();
      else if (k == K_SEITE_WEITER && anleitungSeite < ANLEITUNG_SEITEN - 1) { anleitungSeite++; anleitungZeichnen(); }
      else if (k == K_SEITE_ZURUECK && anleitungSeite > 0) { anleitungSeite--; anleitungZeichnen(); }
      else if (k == K_WLAN) { netz::einrichtenStarten(); seite = EINRICHTEN; einrichtenVonSelbst = false; einrichtenZeichnen(); }
      else if (k == K_EINLESEN) {
        if (!sdOk()) sdStart();
        medien::neuEinlesen();
        menueSchliessen();
      }
      break;
    case EINRICHTEN:
      if (k == K_EINRICHTEN_ENDE) { if (netz::verbunden()) netz::einrichtenBeenden(); seite = DIASHOW; menueSchliessen(); }
      break;
    case HINWEIS:
      if (k == K_ANLEITUNG) { seite = ANLEITUNG; anleitungSeite = (hinweisArt == "leer") ? 4 : 0; anleitungZeichnen(); }
      break;
    default: break;
  }
}

static void wischVerarbeiten(int richtung) {
  if (seite == DIASHOW) naechstesFoto(richtung);
  else if (seite == VIDEOS) {
    int seiten = (medien::videoAnzahl() + 5) / 6;
    int neu = videoSeite + richtung;
    if (neu >= 0 && neu < seiten) { videoSeite = neu; videosZeichnenMitLeiste(); }
  } else if (seite == ANLEITUNG) {
    int neu = anleitungSeite + richtung;
    if (neu >= 0 && neu < ANLEITUNG_SEITEN) { anleitungSeite = neu; anleitungZeichnen(); }
  }
}

// ======================================================================
// Anzeige-Task
// ======================================================================
static void auftragAusfuehren(const Auftrag& a) {
  switch (a.art) {
    case A_FOTO:
      if (dunkel) { wachBis = millis() + einst.wachMin * 60000UL; wachAktiv = !zeitplanAn(); manuellAus = false; einschalten(); }
      if (video::laeuft()) video::stopp();
      if (menueHg) { heap_caps_free(menueHg); menueHg = nullptr; }
      seite = DIASHOW;
      if (!fotoDirekt(a.pfad)) naechstesFoto(1);
      letzteBeruehrung = millis();
      break;
    case A_VIDEO:
      if (dunkel) { wachBis = millis() + einst.wachMin * 60000UL; wachAktiv = !zeitplanAn(); manuellAus = false; einschalten(); }
      if (menueHg) { heap_caps_free(menueHg); menueHg = nullptr; }
      videoStarten(a.pfad);
      letzteBeruehrung = millis();
      break;
    case A_WECKEN:
      if (dunkel) { manuellAus = false; wachBis = millis() + einst.wachMin * 60000UL; wachAktiv = !zeitplanAn(); einschalten(); }
      letzteBeruehrung = millis();
      break;
    case A_EINST: {
      // kürzere Wachzeit gilt sofort
      uint32_t spaetestens = millis() + einst.wachMin * 60000UL;
      if (wachAktiv && (int32_t)(wachBis - spaetestens) > 0) wachBis = spaetestens;
    }
      drehen(einst.gedreht);
      netz::zeitzoneSetzen();
      // Reihenfolge/Drehung sofort sichtbar machen
      if (!dunkel) {
        if (seite == DIASHOW && fotoPfad.length()) fotoDirekt(fotoPfad);
        else if (seite == ANLEITUNG) anleitungZeichnen();
        else if (seite == MENUE) menueZeichnen();
        else if (seite == VIDEOS) videosZeichnenMitLeiste();
        else if (seite == EINRICHTEN) einrichtenZeichnen();
        else if (seite == HINWEIS) { hinweisArt = ""; hinweisPruefen(); }
      }
      break;
    case A_NEU:
      if (!dunkel) {
        if (seite == HINWEIS) { hinweisArt = ""; hinweisPruefen(); }
        else if (seite == EINRICHTEN) einrichtenZeichnen();
      }
      break;
    case A_TIPP:   // (Konsole/Test) wie eine echte Berührung
      if (dunkel) { manuellAus = false; wachBis = millis() + einst.wachMin * 60000UL; wachAktiv = !zeitplanAn(); einschalten(); letzteBeruehrung = millis(); break; }
      if (wachAktiv) wachBis = millis() + einst.wachMin * 60000UL;
      tippVerarbeiten(a.x, a.y); letzteBeruehrung = millis(); break;
    case A_WISCH: wischVerarbeiten(a.x); letzteBeruehrung = millis(); break;
    case A_UPDATE_AN:
      if (video::laeuft()) video::stopp();
      updateLaeuft = true;
      seite = UPDATE;
      licht(false);
      dunkel = true;
      pixeltakt(8000000);   // Flash-Schreiben stört das Panel – dunkel und langsam ist am ruhigsten
      break;
    case A_UPDATE_AUS:
      updateLaeuft = false;
      pixeltakt(30000000);
      seite = DIASHOW;
      if (zeitplanAn()) einschalten();
      break;
  }
}

static void anzeigeTask(void*) {
  esp_task_wdt_add(nullptr);
  bool beruehrt = false, geschluckt = false;
  int sx = 0, sy = 0, lx = 0, ly = 0;
  uint32_t st = 0, letzterZaehler = 0;
  bool planVorher = zeitplanAn();
  uint32_t letzteSdPruefung = millis(), letzteMinute = 0, gestartet = millis();
  bool gueltigGemeldet = false;

  // Start: Zeitplan entscheidet, ob das Licht angeht
  dunkel = true;
  if (planVorher) einschalten();
  else logf("Start in der Ruhezeit – Bildschirm bleibt aus");

  for (;;) {
    esp_task_wdt_reset();
    uint32_t jetzt = millis();

    // --- Aufträge ---
    Auftrag a;
    stelle = 1;
    while (xQueueReceive(auftraege, &a, 0) == pdTRUE) auftragAusfuehren(a);
    stelle = 2;
    jetzt = millis();   // Aufträge setzen Zeitstempel (letzteBeruehrung …) – sonst läuft "jetzt - x" unter Null
    if (updateLaeuft) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }

    // --- Berührungen ---
    Finger f = finger();
    if (f.zaehler != letzterZaehler) {
      letzterZaehler = f.zaehler;
      if (f.n > 0) {
        if (!beruehrt) {
          beruehrt = true; sx = lx = f.x; sy = ly = f.y; st = jetzt; geschluckt = false;
          letzteBeruehrung = jetzt;
          if (dunkel) {   // Aufwecken: diese Berührung nur zum Einschalten
            geschluckt = true;
            manuellAus = false;
            if (!zeitplanAn()) { wachAktiv = true; wachBis = jetzt + einst.wachMin * 60000UL; }
            einschalten();
          } else if (wachAktiv) wachBis = jetzt + einst.wachMin * 60000UL;
        } else { lx = f.x; ly = f.y; }
      } else if (beruehrt) {
        beruehrt = false;
        if (!geschluckt) {
          int dx = lx - sx, dy = ly - sy;
          if (abs(dx) > 120 && abs(dx) > 2 * abs(dy) && jetzt - st < 1200) wischVerarbeiten(dx < 0 ? 1 : -1);
          else if (abs(dx) < 60 && abs(dy) < 60) tippVerarbeiten(sx, sy);
        }
      }
    }

    // --- Zeitplan ---
    bool plan = zeitplanAn();
    if (plan != planVorher) {
      planVorher = plan;
      if (plan) { manuellAus = false; wachAktiv = false; logf("Zeitplan: an"); if (dunkel) einschalten(); }
      else {
        logf("Zeitplan: aus");
        // Läuft gerade ein Video oder hat jemand eben getippt? Dann erst nach der Wachzeit
        if (!dunkel) { wachAktiv = true; wachBis = max(wachBis, letzteBeruehrung + einst.wachMin * 60000UL); if ((int32_t)(wachBis - jetzt) < 0) wachBis = jetzt; }
      }
    }
    if (!dunkel && wachAktiv && !plan && (int32_t)(jetzt - wachBis) > 0 && !video::laeuft()) ausschalten();
    if (!dunkel && wachAktiv && plan) wachAktiv = false;

    // --- Video ---
    if (seite == VIDEO) {
      if (!video::laeuft()) {   // zu Ende
        video::zuEnde();
        seite = VIDEOS;
        videosZeichnenMitLeiste();
        letzteBeruehrung = jetzt;
        if (wachAktiv) wachBis = jetzt + einst.wachMin * 60000UL;
      } else if (video::pausiert() && (int32_t)(jetzt - letzteBeruehrung) > (int32_t)(einst.menueMin * 60000UL)) {
        video::stopp(); menueSchliessen();
      } else if (wachAktiv) wachBis = jetzt + einst.wachMin * 60000UL;   // während des Videos nicht ausgehen
    }

    if (!dunkel) {
      // --- Menüs nach einiger Zeit schließen ---
      if ((seite == MENUE || seite == VIDEOS || seite == ANLEITUNG) &&
          (int32_t)(jetzt - letzteBeruehrung) > (int32_t)(einst.menueMin * 60000UL))
        menueSchliessen();
      if (seite == EINRICHTEN && !netz::einrichtungAktiv()) menueSchliessen();   // Einrichtung fertig
      // --- Diashow ---
      stelle = 3;
      if (seite == DIASHOW || seite == HINWEIS || (seite == EINRICHTEN && einrichtenVonSelbst)) hinweisPruefen();
      stelle = 4;
      if (seite == DIASHOW) {
        if (!fotoGezeigt) naechstesFoto(1);
        else if (!diashowPause && (int32_t)(jetzt - naechstesFotoUm) > 0) naechstesFoto(1);
        else if (einst.uhrZeigen && jetzt / 60000 != letzteMinute) {   // Uhr im Foto aktualisieren
          if (fotoPfad.length()) fotoDirekt(fotoPfad);
        }
      }
      // Uhr im Menü aktualisieren
      if (seite == MENUE && jetzt / 60000 != letzteMinute) menueZeichnen();
      // Neue Medien während der Hinweis-/Videoseite
      if (seite == VIDEOS && medien::stand() != gezeichneterStand) videosZeichnenMitLeiste();
      letzteMinute = jetzt / 60000;
    }
    stelle = 5;
    gezeichneterStand = medien::stand();

    // --- Karte prüfen (Selbstheilung: Karte gewechselt / Lesefehler) ---
    if (!video::laeuft() && jetzt - letzteSdPruefung > (sdOk() ? 30000 : 5000) && !web::beschaeftigt()) {
      letzteSdPruefung = jetzt;
      struct stat s;
      if (!sdOk() || stat("/sd/Fotos", &s) != 0) {
        bool vorher = sdOk();
        if (sdStart()) { logf("Karte (wieder) da – lese neu ein"); medien::neuEinlesen(); }
        else if (vorher) { logf("Karte nicht mehr lesbar"); medien::neuEinlesen(); }
      }
    }

    // --- Nach 60 s stabilem Lauf: neue Firmware als gut markieren (sonst Rückkehr zur alten) ---
    if (!gueltigGemeldet && jetzt - gestartet > 60000) {
      gueltigGemeldet = true;
      esp_ota_mark_app_valid_cancel_rollback();
    }

    // --- Nächtliche Wartung: 3 Uhr, Bildschirm aus, nichts los -> Papierkorb > 30 Tage leeren, Neustart ---
    if (dunkel && netz::zeitOk() && jetzt - gestartet > 3600000UL && !web::beschaeftigt()) {
      time_t t = time(nullptr);
      struct tm z; localtime_r(&t, &z);
      if (z.tm_hour == 3 && z.tm_min < 10) {
        logf("Nächtliche Wartung: Papierkorb aufräumen, Neustart");
        medien::papierkorbLeeren(30);
        vTaskDelay(500);
        esp_restart();
      }
    }

    stelle = 0;
    vTaskDelay(pdMS_TO_TICKS(dunkel ? 40 : 15));
  }
}

// ======================================================================
// Schnittstelle
// ======================================================================
static void senden(uint8_t art, const String& pfad = "", int x = 0, int y = 0) {
  Auftrag a = {};
  a.art = art; a.x = x; a.y = y;
  strlcpy(a.pfad, pfad.c_str(), sizeof a.pfad);
  xQueueSend(auftraege, &a, pdMS_TO_TICKS(100));
}
void fotoZeigen(const String& pfad) { senden(A_FOTO, pfad); }
void videoAbspielen(const String& pfad) { senden(A_VIDEO, pfad); }
void aufwecken() { senden(A_WECKEN); }
void einstellungenGeaendert() { senden(A_EINST); }
void neuZeichnen() { senden(A_NEU); }
void tipp(int x, int y) { senden(A_TIPP, "", x, y); }
void wisch(int r) { senden(A_WISCH, "", r); }
void updateBeginnt() { senden(A_UPDATE_AN); }
void updateEnde(bool ok) { senden(A_UPDATE_AUS); }
bool bildschirmAn() { return !dunkel; }
String aktuellesFoto() { return fotoPfad; }
String zustandText() {
  if (updateLaeuft) return "Firmware-Update";
  if (dunkel) return manuellAus ? "aus (ausgeschaltet)" : "aus (Zeitplan)";
  switch (seite) {
    case DIASHOW: return diashowPause ? "Diashow angehalten" : "Diashow";
    case MENUE: return "Menü";
    case VIDEOS: return "Videoauswahl";
    case VIDEO: return "Video läuft";
    case ANLEITUNG: return "Anleitung";
    case EINRICHTEN: return "WLAN-Einrichtung";
    case HINWEIS: return "Hinweis: " + hinweisArt;
    default: return "";
  }
}

void start() {
  auftraege = xQueueCreate(8, sizeof(Auftrag));
  xTaskCreatePinnedToCore(anzeigeTask, "anzeige", 14336, nullptr, 2, nullptr, 0);
}

}  // namespace ui
