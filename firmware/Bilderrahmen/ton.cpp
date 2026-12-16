// Ton – siehe ton.h. Ein Ringpuffer im PSRAM, ein Task schiebt ihn (mit Lautstärke) in den I2S-Ausgang.
#include "ton.h"
#include "board.h"
#include "einstellungen.h"
#include <ESP_I2S.h>
#include <freertos/stream_buffer.h>

namespace ton {

static I2SClass i2s;
static StreamBufferHandle_t puffer = nullptr;
static TaskHandle_t task = nullptr;
static volatile bool laeuft = false, angehalten = false;
static uint16_t kan = 1, bit = 16;

// Freie Pins auf diesem Board: 43/44 (Stecker "UART", dann ohne Konsole dort), 15/16 (RS485-Leitungen, nur ohne RS485).
// Alles andere belegen Display, Touch, SD und USB.
static bool pinOk(int p) { return p == 15 || p == 16 || p == 43 || p == 44; }

bool konfiguriert() {
  return einst.tonAn && pinOk(einst.pinBclk) && pinOk(einst.pinLrc) && pinOk(einst.pinDout) &&
         einst.pinBclk != einst.pinLrc && einst.pinBclk != einst.pinDout && einst.pinLrc != einst.pinDout;
}

static void tonTask(void*) {
  static int16_t block[512];
  for (;;) {
    if (!laeuft || angehalten) { vTaskDelay(20); continue; }
    size_t n = xStreamBufferReceive(puffer, block, sizeof block, pdMS_TO_TICKS(50));
    if (!n) continue;
    int v = einst.lautstaerke;   // 0..100 -> quadratisch (klingt gleichmäßiger)
    int faktor = v * v * 256 / 10000;
    for (size_t i = 0; i < n / 2; i++) block[i] = (int16_t)((block[i] * faktor) >> 8);
    i2s.write((const uint8_t*)block, n);
  }
}

bool starten(uint32_t rate, uint16_t kanaele, uint16_t bits) {
  stopp();
  if (!konfiguriert() || bits != 16 || kanaele < 1 || kanaele > 2 || rate < 8000 || rate > 48000) return false;
  if (!puffer) puffer = xStreamBufferCreateWithCaps(64 * 1024, 1, MALLOC_CAP_SPIRAM);
  if (!puffer) return false;
  xStreamBufferReset(puffer);
  i2s.setPins(einst.pinBclk, einst.pinLrc, einst.pinDout);
  if (!i2s.begin(I2S_MODE_STD, rate, I2S_DATA_BIT_WIDTH_16BIT, kanaele == 1 ? I2S_SLOT_MODE_MONO : I2S_SLOT_MODE_STEREO)) {
    logf("Ton: I2S-Start fehlgeschlagen");
    return false;
  }
  kan = kanaele; bit = bits;
  if (!task) xTaskCreatePinnedToCore(tonTask, "ton", 4096, nullptr, 5, &task, 1);
  angehalten = false;
  laeuft = true;
  logf("Ton: %lu Hz, %u Kanal/Kanäle", (unsigned long)rate, kanaele);
  return true;
}

bool aktiv() { return laeuft; }

void schreiben(const uint8_t* d, size_t n, volatile bool* abbrechen) {
  if (!laeuft) return;
  while (n && !*abbrechen && laeuft) {
    size_t g = xStreamBufferSend(puffer, d, n, pdMS_TO_TICKS(50));
    d += g; n -= g;
  }
}

void pause(bool an) { angehalten = an; }

void stopp() {
  if (!laeuft) return;
  laeuft = false;
  vTaskDelay(60);
  i2s.end();
}

void testton() {
  if (!konfiguriert()) { logf("Ton: nicht eingerichtet (Ton an + Pins)"); return; }
  if (!starten(16000, 1, 16)) return;
  static int16_t s[1600];
  for (int k = 0; k < 10; k++) {   // 1 s, 440 Hz
    for (int i = 0; i < 1600; i++) s[i] = (int16_t)(8000 * sinf(2 * PI * 440 * (k * 1600 + i) / 16000.0f));
    bool nein = false;
    schreiben((const uint8_t*)s, sizeof s, &nein);
  }
  vTaskDelay(1200);
  stopp();
}

}  // namespace ton
