// Board-Schicht – siehe board.h. Grundlage: MultiBoot-Bibliothek und FloraSpec Display 7" (gleiches Board),
// dort sind auch die Erkenntnisse zum Flackern gesammelt (Panel-Interrupt auf Kern 0, Zwischenpuffer, Flash-Schreiben).
#include "board.h"
#include <Wire.h>
#include <SPI.h>
#include <sd_diskio.h>
#include <ff.h>
#include <esp_vfs_fat.h>
#include <esp_lcd_panel_rgb.h>
#include <esp_lcd_panel_ops.h>
#include <freertos/semphr.h>
#include <stdarg.h>

// ======================================================================
// Konsole + Protokoll
// ======================================================================
Konsole konsole;
size_t Konsole::write(uint8_t b) { Serial0.write(b); if (Serial) Serial.write(b); return 1; }
size_t Konsole::write(const uint8_t* d, size_t n) { Serial0.write(d, n); if (Serial) Serial.write(d, n); return n; }
int Konsole::lesen() {
  if (Serial0.available()) return Serial0.read();
  if (Serial.available()) return Serial.read();
  return -1;
}

static portMUX_TYPE protMux = portMUX_INITIALIZER_UNLOCKED;
static char* protPuffer = nullptr;            // Ringpuffer im PSRAM
static constexpr size_t PROT_GROESSE = 16384;
static size_t protPos = 0;
static bool protVoll = false;

void logf(const char* fmt, ...) {
  char zeile[240];
  time_t t = time(nullptr);
  int n;
  if (t > 1700000000) {
    struct tm z; localtime_r(&t, &z);
    n = snprintf(zeile, sizeof zeile, "%02d.%02d. %02d:%02d:%02d ", z.tm_mday, z.tm_mon + 1, z.tm_hour, z.tm_min, z.tm_sec);
  } else n = snprintf(zeile, sizeof zeile, "[%lus] ", (unsigned long)(millis() / 1000));
  va_list a; va_start(a, fmt);
  vsnprintf(zeile + n, sizeof zeile - n - 2, fmt, a);
  va_end(a);
  size_t l = strlen(zeile);
  zeile[l++] = '\n'; zeile[l] = 0;
  konsole.write((const uint8_t*)zeile, l);
  if (!protPuffer) protPuffer = (char*)heap_caps_malloc(PROT_GROESSE, MALLOC_CAP_SPIRAM);
  if (!protPuffer) return;
  portENTER_CRITICAL(&protMux);
  for (size_t i = 0; i < l; i++) {
    protPuffer[protPos++] = zeile[i];
    if (protPos >= PROT_GROESSE) { protPos = 0; protVoll = true; }
  }
  portEXIT_CRITICAL(&protMux);
}

String protokoll() {
  String s;
  if (!protPuffer) return s;
  char* kopie = (char*)heap_caps_malloc(PROT_GROESSE + 1, MALLOC_CAP_SPIRAM);
  if (!kopie) return s;
  size_t n;
  portENTER_CRITICAL(&protMux);
  if (protVoll) { n = PROT_GROESSE; memcpy(kopie, protPuffer + protPos, PROT_GROESSE - protPos); memcpy(kopie + PROT_GROESSE - protPos, protPuffer, protPos); }
  else { n = protPos; memcpy(kopie, protPuffer, n); }
  portEXIT_CRITICAL(&protMux);
  kopie[n] = 0;
  char* start = kopie;
  if (protVoll) { char* nl = strchr(kopie, '\n'); if (nl) start = nl + 1; }   // angeschnittene erste Zeile weg
  s = start;
  free(kopie);
  return s;
}

namespace board {

// ======================================================================
// I2C / Expander
// ======================================================================
static constexpr int I2C_SDA = 8, I2C_SCL = 9, TP_INT = 4;
static constexpr uint8_t GT911 = 0x5D, EXPANDER = 0x24, RTC = 0x51;
static constexpr int SD_SCK = 12, SD_MISO = 13, SD_MOSI = 11, SD_CS_DUMMY = 6;
static constexpr int EX_TP_RST = 1, EX_LICHT = 2, EX_SD_CS = 4, EX_USB = 5, EX_LCD_VDD = 6;

static SemaphoreHandle_t i2cMutex;
static uint8_t expOut = 0xFF;
void i2cSperren() { xSemaphoreTake(i2cMutex, portMAX_DELAY); }
void i2cFreigeben() { xSemaphoreGive(i2cMutex); }

static void expSchreiben() {
  Wire.beginTransmission(EXPANDER); Wire.write(0x02); Wire.write(0xFF); Wire.endTransmission();
  Wire.beginTransmission(EXPANDER); Wire.write(0x03); Wire.write(expOut); Wire.endTransmission();
}
static void expBit(int bit, bool an) {
  i2cSperren();
  if (an) expOut |= (1 << bit); else expOut &= ~(1 << bit);
  expSchreiben();
  i2cFreigeben();
}
static bool istLicht = false;
void licht(bool an) { expBit(EX_LICHT, an); istLicht = an; }
bool lichtAn() { return istLicht; }

// ======================================================================
// Touch (GT911), eigener Task auf Kern 0
// ======================================================================
static int gtMaxX = BREITE, gtMaxY = HOEHE;
static portMUX_TYPE touchMux = portMUX_INITIALIZER_UNLOCKED;
static Finger aktuell = {0, 0, 0, 0};
static bool istGedreht = false;

static bool gtLesen(uint16_t reg, uint8_t* buf, size_t n) {
  Wire.beginTransmission(GT911); Wire.write(reg >> 8); Wire.write(reg & 0xFF);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)GT911, (int)n) != (int)n) return false;
  for (size_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}
static void gtSchreiben8(uint16_t reg, uint8_t v) {
  Wire.beginTransmission(GT911); Wire.write(reg >> 8); Wire.write(reg & 0xFF); Wire.write(v);
  Wire.endTransmission();
}
static bool touchOk = false;
static void touchStart() {
  pinMode(TP_INT, OUTPUT); digitalWrite(TP_INT, LOW);   // INT low beim Reset -> Adresse 0x5D
  expBit(EX_TP_RST, false); delay(20);
  expBit(EX_TP_RST, true); delay(60);
  pinMode(TP_INT, INPUT); delay(50);
  uint8_t c[4];
  i2cSperren();
  touchOk = gtLesen(0x8048, c, 4);
  i2cFreigeben();
  if (touchOk) {
    int mx = c[0] | (c[1] << 8), my = c[2] | (c[3] << 8);
    if (mx > 0 && my > 0) { gtMaxX = mx; gtMaxY = my; }
  }
}

static void touchTask(void*) {
  uint32_t fehler = 0;
  for (;;) {
    uint8_t st, b[8];
    i2cSperren();
    bool ok = gtLesen(0x814E, &st, 1);
    int n = -1;
    if (ok && (st & 0x80)) {
      n = st & 0x0F; if (n > 5) n = 5;
      if (n && !gtLesen(0x814F, b, 8)) n = 0;
      gtSchreiben8(0x814E, 0);
    }
    i2cFreigeben();
    if (!ok) {
      // Touch-Chip antwortet nicht mehr (Störung): nach 2 s neu starten – Selbstheilung
      if (++fehler == 160) { logf("Touch antwortet nicht – starte neu"); touchStart(); logf("Touch GT911 %s", touchOk ? "wieder ok" : "FEHLT"); fehler = 0; }
    } else fehler = 0;
    if (n >= 0) {
      Finger f;
      f.n = n; f.x = aktuell.x; f.y = aktuell.y;
      if (n) {
        f.x = (int32_t)(b[1] | (b[2] << 8)) * BREITE / gtMaxX;
        f.y = (int32_t)(b[3] | (b[4] << 8)) * HOEHE / gtMaxY;
        if (istGedreht) { f.x = BREITE - 1 - f.x; f.y = HOEHE - 1 - f.y; }
        f.x = constrain(f.x, 0, BREITE - 1); f.y = constrain(f.y, 0, HOEHE - 1);
      }
      portENTER_CRITICAL(&touchMux);
      f.zaehler = aktuell.zaehler + 1;
      aktuell = f;
      portEXIT_CRITICAL(&touchMux);
    }
    vTaskDelay(pdMS_TO_TICKS(12));
  }
}
Finger finger() {
  portENTER_CRITICAL(&touchMux);
  Finger f = aktuell;
  portEXIT_CRITICAL(&touchMux);
  return f;
}

// ======================================================================
// Panel
// ======================================================================
LGFX_Sprite anzeige;
static esp_lcd_panel_handle_t panel;
static uint16_t* fbs[3] = {nullptr, nullptr, nullptr};
static volatile int sichtbarIdx = 0;
static int hinten = 1;
static SemaphoreHandle_t vsyncSem;
static SemaphoreHandle_t zeigMutex;

static bool IRAM_ATTR vsyncCb(esp_lcd_panel_handle_t, const esp_lcd_rgb_panel_event_data_t*, void*) {
  BaseType_t w = pdFALSE;
  xSemaphoreGiveFromISR(vsyncSem, &w);
  return w == pdTRUE;
}

static void panelStart() {
  esp_lcd_rgb_panel_config_t c = {};
  c.clk_src = LCD_CLK_SRC_DEFAULT;
  c.timings.pclk_hz = 30000000;
  c.timings.h_res = BREITE; c.timings.v_res = HOEHE;
  c.timings.hsync_pulse_width = 162; c.timings.hsync_back_porch = 152; c.timings.hsync_front_porch = 48;
  c.timings.vsync_pulse_width = 45;  c.timings.vsync_back_porch = 13;  c.timings.vsync_front_porch = 3;
  c.timings.flags.pclk_active_neg = 1;
  c.data_width = 16;
  c.in_color_format = LCD_COLOR_FMT_RGB565;
  c.out_color_format = LCD_COLOR_FMT_RGB565;
  c.num_fbs = 3;   // drei: zwei Videobilder werden gleichzeitig (auf beiden Kernen) dekodiert
  // Zwischenpuffer im internen RAM. Die Bildhöhe muss eine GERADE Anzahl davon ergeben (Teiler von 300),
  // sonst steht oben ein fester Streifen mit altem Inhalt.
  int zeilen = 20;
  c.bounce_buffer_size_px = BREITE * zeilen;
  c.dma_burst_size = 64;
  c.hsync_gpio_num = GPIO_NUM_46; c.vsync_gpio_num = GPIO_NUM_3;
  c.de_gpio_num = GPIO_NUM_5; c.pclk_gpio_num = GPIO_NUM_7; c.disp_gpio_num = GPIO_NUM_NC;
  const int d[16] = {14, 38, 18, 17, 10, 39, 0, 45, 48, 47, 21, 1, 2, 42, 41, 40};  // B0-4, G0-5, R0-4
  for (int i = 0; i < 16; i++) c.data_gpio_nums[i] = (gpio_num_t)d[i];
  c.flags.fb_in_psram = 1;
  esp_err_t fe = esp_lcd_new_rgb_panel(&c, &panel);
  while (fe != ESP_OK && zeilen > 5) {
    zeilen = zeilen == 20 ? 15 : zeilen == 15 ? 10 : 5;
    c.bounce_buffer_size_px = BREITE * zeilen;
    fe = esp_lcd_new_rgb_panel(&c, &panel);
  }
  ESP_ERROR_CHECK(fe);
  vsyncSem = xSemaphoreCreateBinary();
  zeigMutex = xSemaphoreCreateMutex();
  esp_lcd_rgb_panel_event_callbacks_t cbs = {};
  cbs.on_vsync = vsyncCb;
  esp_lcd_rgb_panel_register_event_callbacks(panel, &cbs, nullptr);
  ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
  ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
  void *f0 = nullptr, *f1 = nullptr, *f2 = nullptr;
  esp_lcd_rgb_panel_get_frame_buffer(panel, 3, &f0, &f1, &f2);
  fbs[0] = (uint16_t*)f0; fbs[1] = (uint16_t*)f1; fbs[2] = (uint16_t*)f2;
  for (int i = 0; i < 3; i++) memset(fbs[i], 0, BREITE * HOEHE * 2);
  sichtbarIdx = 0;
  hinten = 1;
  anzeige.setColorDepth(lgfx::rgb565_nonswapped);
  anzeige.setBuffer(fbs[hinten], BREITE, HOEHE);
  anzeige.setRotation(istGedreht ? 2 : 0);
  logf("Panel 30 MHz, Zwischenpuffer %d Zeilen", zeilen);
}

uint16_t* hinterpuffer() { return fbs[hinten]; }
uint16_t* vorderpuffer() { return fbs[sichtbarIdx]; }
uint16_t* puffer(int i) { return fbs[i]; }
int sichtbar() { return sichtbarIdx; }

void zeigeIndex(int i) {
  xSemaphoreTake(zeigMutex, portMAX_DELAY);
  xSemaphoreTake(vsyncSem, 0);
  esp_lcd_panel_draw_bitmap(panel, 0, 0, BREITE, HOEHE, fbs[i]);
  xSemaphoreTake(vsyncSem, pdMS_TO_TICKS(120));   // erst nach dem Umschalten weiterzeichnen
  sichtbarIdx = i;
  if (hinten == i) {   // (nach dem Video) nie in den sichtbaren Puffer zeichnen
    hinten = (i + 1) % 3;
    anzeige.setBuffer(fbs[hinten], BREITE, HOEHE);
    anzeige.setRotation(istGedreht ? 2 : 0);
  }
  xSemaphoreGive(zeigMutex);
}

void zeigen() {
  zeigeIndex(hinten);
  hinten = (sichtbarIdx + 1) % 3;
  anzeige.setBuffer(fbs[hinten], BREITE, HOEHE);
  anzeige.setRotation(istGedreht ? 2 : 0);
}

void sichtbarNachHinten() { memcpy(fbs[hinten], fbs[sichtbarIdx], BREITE * HOEHE * 2); }

static uint32_t aktTakt = 30000000;
void pixeltakt(uint32_t hz) {
  if (!panel || hz == aktTakt) return;
  if (esp_lcd_rgb_panel_set_pclk(panel, hz) == ESP_OK) aktTakt = hz;
}
uint32_t pixeltakt() { return aktTakt; }
void drehen(bool g) { istGedreht = g; anzeige.setRotation(g ? 2 : 0); }
bool gedreht() { return istGedreht; }

// ======================================================================
// RTC PCF85063 (0x51): Register 0x04.. Sekunden (Bit 7 = OS: Zeit ungültig), Minuten, Stunden, Tag, Wochentag, Monat, Jahr
// ======================================================================
static bool rtcVorhanden = false;
static uint8_t bcd2(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static uint8_t zuBcd(int v) { return ((v / 10) << 4) | (v % 10); }

bool rtcDa() { return rtcVorhanden; }

bool rtcLesen(time_t& t) {
  if (!rtcVorhanden) return false;
  uint8_t r[7];
  i2cSperren();
  Wire.beginTransmission(RTC); Wire.write(0x04);
  bool ok = Wire.endTransmission(false) == 0 && Wire.requestFrom((int)RTC, 7) == 7;
  if (ok) for (int i = 0; i < 7; i++) r[i] = Wire.read();
  i2cFreigeben();
  if (!ok || (r[0] & 0x80)) return false;            // OS-Bit: Uhr stand still (Strom weg ohne Knopfzelle)
  struct tm z = {};
  z.tm_sec = bcd2(r[0] & 0x7F); z.tm_min = bcd2(r[1] & 0x7F); z.tm_hour = bcd2(r[2] & 0x3F);
  z.tm_mday = bcd2(r[3] & 0x3F); z.tm_mon = bcd2(r[5] & 0x1F) - 1; z.tm_year = bcd2(r[6]) + 100;
  // Der Chip läuft in UTC (unabhängig von Sommer-/Winterzeit)
  int jahr = z.tm_year + 1900;
  if (jahr < 2025 || jahr > 2099) return false;
  // timegm ohne Zeitzone: Tage seit 1970 selbst rechnen
  static const int vorTage[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
  long tage = (jahr - 1970) * 365L + ((jahr - 1969) / 4) - ((jahr - 1901) / 100) + ((jahr - 1601) / 400);
  tage += vorTage[z.tm_mon] + z.tm_mday - 1;
  if (z.tm_mon > 1 && ((jahr % 4 == 0 && jahr % 100 != 0) || jahr % 400 == 0)) tage++;
  t = (time_t)tage * 86400 + z.tm_hour * 3600 + z.tm_min * 60 + z.tm_sec;
  return true;
}

bool rtcSchreiben(time_t t) {
  if (!rtcVorhanden) return false;
  struct tm z; gmtime_r(&t, &z);
  uint8_t r[7] = {zuBcd(z.tm_sec), zuBcd(z.tm_min), zuBcd(z.tm_hour), zuBcd(z.tm_mday), (uint8_t)z.tm_wday,
                  zuBcd(z.tm_mon + 1), zuBcd(z.tm_year % 100)};
  i2cSperren();
  Wire.beginTransmission(RTC); Wire.write(0x04);
  for (int i = 0; i < 7; i++) Wire.write(r[i]);
  bool ok = Wire.endTransmission() == 0;
  i2cFreigeben();
  return ok;
}

static void rtcStart() {
  i2cSperren();
  Wire.beginTransmission(RTC);
  rtcVorhanden = Wire.endTransmission() == 0;
  if (rtcVorhanden) {   // Control_1: normaler Betrieb, 24 h; Control_2: keine Ausgänge
    Wire.beginTransmission(RTC); Wire.write(0x00); Wire.write(0x00); Wire.endTransmission();
  }
  i2cFreigeben();
  time_t t = 0;
  bool gueltig = rtcLesen(t);
  logf("Uhr-Chip %s%s", rtcVorhanden ? "ok" : "fehlt", rtcVorhanden ? (gueltig ? ", Zeit gültig" : ", Zeit ungültig") : "");
}

// ======================================================================
// SD
// ======================================================================
static SPIClass sdSpi(FSPI);
static uint8_t pdrv = 0xFF;
static bool sdBereit = false;

// CS hängt am Expander und behält seinen Zustand über Neustarts: vor jedem Init abwählen und >= 74 Takte schicken.
static void sdAufwecken() {
  expBit(EX_SD_CS, true);
  sdSpi.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  for (int i = 0; i < 20; i++) sdSpi.transfer(0xFF);
  sdSpi.endTransaction();
  expBit(EX_SD_CS, false);   // danach dauerhaft ausgewählt (einziges Gerät am Bus)
  delay(2);
}

void sdEnde() {
  if (pdrv != 0xFF) { sdcard_unmount(pdrv); sdcard_uninit(pdrv); pdrv = 0xFF; }
  sdBereit = false;
}

static bool sdKarteAn(uint32_t takt) {
  sdAufwecken();
  pdrv = sdcard_init(SD_CS_DUMMY, &sdSpi, takt);
  return pdrv != 0xFF;
}

static bool sdLetzteKarteDa = false;   // Karte antwortet, aber Dateisystem unlesbar (z. B. exFAT)
bool sdStart() {
  sdEnde();
  static bool spiDa = false;
  if (!spiDa) { sdSpi.begin(SD_SCK, SD_MISO, SD_MOSI, -1); spiDa = true; }
  sdLetzteKarteDa = false;
  for (uint32_t takt : {40000000u, 20000000u, 10000000u, 4000000u}) {
    if (!sdKarteAn(takt)) continue;
    sdLetzteKarteDa = true;
    if (sdcard_mount(pdrv, "/sd", 8, false)) {
      sdBereit = true;
      logf("SD-Karte ok (%lu MHz, %llu MB)", (unsigned long)(takt / 1000000),
           (unsigned long long)((uint64_t)sdcard_num_sectors(pdrv) * sdcard_sector_size(pdrv) >> 20));
      return true;
    }
    sdcard_uninit(pdrv); pdrv = 0xFF;
  }
  logf(sdLetzteKarteDa ? "SD-Karte steckt, ist aber nicht lesbar (Format?)" : "keine SD-Karte");
  return false;
}
bool sdOk() { return sdBereit; }
static volatile uint32_t vorrangSeit = 0;
void sdVorrang(bool an) { vorrangSeit = an ? (millis() | 1) : 0; }
void sdVortrittLassen() {
  // höchstens 3 s warten – ein Foto ist in unter einer Sekunde gelesen
  while (vorrangSeit && millis() - vorrangSeit < 3000) vTaskDelay(pdMS_TO_TICKS(5));
}
const char* sdLaufwerk() { static char d[3] = "0:"; d[0] = '0' + (pdrv == 0xFF ? 0 : pdrv); return d; }
bool sdKarteSteckt() { return sdBereit || sdLetzteKarteDa; }

static bool groessen(uint64_t& gesamt, uint64_t& frei) {
  if (!sdBereit) return false;
  FATFS* fs; DWORD freiCl;
  char drv[3] = {(char)('0' + pdrv), ':', 0};
  if (f_getfree(drv, &freiCl, &fs) != FR_OK) return false;
  uint64_t cl = (uint64_t)fs->csize * 512;
  gesamt = cl * (fs->n_fatent - 2);
  frei = cl * freiCl;
  return true;
}
uint64_t sdGesamt() { uint64_t g = 0, f = 0; groessen(g, f); return g; }
uint64_t sdFrei() { uint64_t g = 0, f = 0; groessen(g, f); return f; }

bool sdFormatieren() {
  sdEnde();
  if (!sdKarteAn(20000000)) { logf("Formatieren: keine Karte"); return false; }
  // Dateisystem nur anmelden (nicht mounten), dann FAT32 anlegen (große Cluster: schnell, viel Platz für Fotos)
  char drv[3] = {(char)('0' + pdrv), ':', 0};
  FATFS* fs = nullptr;
  esp_vfs_fat_conf_t conf = {.base_path = "/sd", .fat_drive = drv, .max_files = 8};
  esp_err_t e = esp_vfs_fat_register(&conf, &fs);
  if (e != ESP_OK) { logf("Formatieren: VFS %d", e); sdcard_uninit(pdrv); pdrv = 0xFF; return false; }
  const size_t ARBEIT = 32768;
  void* arbeit = heap_caps_malloc(ARBEIT, MALLOC_CAP_DMA);
  MKFS_PARM opt = {(BYTE)FM_FAT32, 0, 0, 0, 32768};
  FRESULT r = arbeit ? f_mkfs(drv, &opt, arbeit, ARBEIT) : FR_NOT_ENOUGH_CORE;
  free(arbeit);
  esp_vfs_fat_unregister_path("/sd");
  sdcard_uninit(pdrv); pdrv = 0xFF;
  logf("Formatieren: %s (%d)", r == FR_OK ? "ok" : "FEHLER", (int)r);
  return sdStart() && r == FR_OK;
}

// ======================================================================
// Start
// ======================================================================
void start() {
  i2cMutex = xSemaphoreCreateMutex();
  Wire.begin(I2C_SDA, I2C_SCL, 400000);
  Wire.setTimeOut(50);
  expOut = 0xFF;
  expOut &= ~(1 << EX_USB);     // USB statt CAN
  expOut &= ~(1 << EX_LICHT);   // Licht erst an, wenn ein Bild steht
  i2cSperren(); expSchreiben(); i2cFreigeben();
  rtcStart();
  touchStart();
  panelStart();
  expBit(EX_LCD_VDD, true);
  // Nach dem Einschalten ist der Touch-Chip manchmal noch nicht bereit: bis zu 3 weitere Versuche
  int versuche = 1;
  for (; versuche < 4 && !touchOk; versuche++) { delay(100); touchStart(); }
  logf("Touch GT911 %s (%dx%d, Versuch %d)", touchOk ? "ok" : "FEHLT", gtMaxX, gtMaxY, versuche);
  xTaskCreatePinnedToCore(touchTask, "touch", 4096, nullptr, 3, nullptr, 0);
}

}  // namespace board
