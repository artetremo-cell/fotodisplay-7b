// JPEG-Dekodieren – siehe jpeg.h
#include "jpeg.h"
#include <esp_jpeg_dec.h>
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include "board.h"

namespace jpeg {

// EXIF-Orientation aus APP1 lesen (nur das eine Feld, robust gegen kaputte Daten)
static int exifAusrichtung(const uint8_t* d, size_t n) {
  size_t p = 2;
  while (p + 4 <= n && d[p] == 0xFF) {
    uint8_t m = d[p + 1];
    size_t len = (d[p + 2] << 8) | d[p + 3];
    if (m == 0xDA || m == 0xD9) break;   // Bilddaten beginnen
    if (m == 0xE1 && len >= 16 && p + 2 + len <= n && !memcmp(d + p + 4, "Exif\0\0", 6)) {
      const uint8_t* t = d + p + 10;
      size_t tn = len - 8;
      bool le = t[0] == 'I';
      auto u16 = [&](size_t o) -> uint32_t { return o + 2 > tn ? 0 : le ? (t[o] | (t[o + 1] << 8)) : ((t[o] << 8) | t[o + 1]); };
      auto u32 = [&](size_t o) -> uint32_t {
        return o + 4 > tn ? 0 : le ? (t[o] | (t[o + 1] << 8) | (t[o + 2] << 16) | ((uint32_t)t[o + 3] << 24))
                                    : (((uint32_t)t[o] << 24) | (t[o + 1] << 16) | (t[o + 2] << 8) | t[o + 3]);
      };
      size_t ifd = u32(4);
      uint32_t anz = u16(ifd);
      for (uint32_t i = 0; i < anz && i < 200; i++) {
        size_t e = ifd + 2 + i * 12;
        if (e + 12 > tn) break;
        if (u16(e) == 0x0112) { int o = u16(e + 8); return (o >= 1 && o <= 8) ? o : 1; }
      }
      return 1;
    }
    p += 2 + len;
  }
  return 1;
}

bool info(const uint8_t* d, size_t n, Info& i) {
  if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
  // SOFn-Marker suchen (Größe)
  size_t p = 2;
  while (p + 9 < n) {
    if (d[p] != 0xFF) { p++; continue; }
    uint8_t m = d[p + 1];
    if (m == 0xFF) { p++; continue; }
    size_t len = (d[p + 2] << 8) | d[p + 3];
    if ((m >= 0xC0 && m <= 0xC3) || (m >= 0xC5 && m <= 0xC7) || (m >= 0xC9 && m <= 0xCB) || (m >= 0xCD && m <= 0xCF)) {
      i.hoehe = (d[p + 5] << 8) | d[p + 6];
      i.breite = (d[p + 7] << 8) | d[p + 8];
      i.ausrichtung = exifAusrichtung(d, n);
      return i.breite > 0 && i.hoehe > 0;
    }
    if (m == 0xDA) break;
    p += 2 + len;
  }
  return false;
}

static bool laufen(const uint8_t* d, size_t n, jpeg_dec_config_t& c, uint8_t* aus, int ausGroesse) {
  jpeg_dec_handle_t h = nullptr;
  if (jpeg_dec_open(&c, &h) != JPEG_ERR_OK) return false;
  jpeg_dec_io_t io = {};
  io.inbuf = (uint8_t*)d; io.inbuf_len = n;
  jpeg_dec_header_info_t kopf;
  bool ok = jpeg_dec_parse_header(h, &io, &kopf) == JPEG_ERR_OK;
  int noetig = 0;
  if (ok) ok = jpeg_dec_get_outbuf_len(h, &noetig) == JPEG_ERR_OK && noetig <= ausGroesse;
  if (ok) { io.outbuf = aus; ok = jpeg_dec_process(h, &io) == JPEG_ERR_OK; }
  jpeg_dec_close(h);
  return ok;
}

// Blockweise (8/16 Zeilen) in einen kleinen internen Puffer dekodieren und von dort in den Bildspeicher kopieren
// Blockpuffer je Kern (beide Kerne dekodieren Videos gleichzeitig). Bevorzugt im internen RAM, sonst PSRAM
// (Messung: kaum Unterschied – Kern 0 ist wegen Panel-Interrupt und WLAN ohnehin langsamer).
static uint8_t* blockPufferK[2] = {nullptr, nullptr};
static int blockGroesseK[2] = {0, 0};

bool dekodierenBlock(const uint8_t* d, size_t n, uint16_t* ziel, int b, int h, bool drehung180, int zeilenAbstand) {
  if (zeilenAbstand <= 0) zeilenAbstand = b;
  int kern = xPortGetCoreID();
  uint8_t*& blockPuffer = blockPufferK[kern];
  int& blockGroesse = blockGroesseK[kern];
  jpeg_dec_config_t c = DEFAULT_JPEG_DEC_CONFIG();
  c.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
  c.block_enable = true;
  jpeg_dec_handle_t hd = nullptr;
  if (jpeg_dec_open(&c, &hd) != JPEG_ERR_OK) { logf("JPEG-Block: Dekoder startet nicht (Speicher?)"); return false; }
  jpeg_dec_io_t io = {};
  io.inbuf = (uint8_t*)d; io.inbuf_len = n;
  jpeg_dec_header_info_t kopf;
  int e1 = jpeg_dec_parse_header(hd, &io, &kopf);
  bool ok = e1 == JPEG_ERR_OK && kopf.width == b && kopf.height == h;
  int len = 0, anzahl = 0;
  if (ok) ok = jpeg_dec_get_outbuf_len(hd, &len) == JPEG_ERR_OK && jpeg_dec_get_process_count(hd, &anzahl) == JPEG_ERR_OK;
  if (!ok) logf("JPEG-Block: Kopf %d, %dx%d, len %d, anzahl %d", e1, kopf.width, kopf.height, len, anzahl);
  if (ok && len > blockGroesse) {
    if (blockPuffer) heap_caps_free(blockPuffer);
    // schnell im internen RAM; ist das knapp (WLAN, Webserver), im PSRAM – etwas langsamer, aber sicher
    blockPuffer = (uint8_t*)heap_caps_aligned_alloc(16, len, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!blockPuffer) blockPuffer = (uint8_t*)heap_caps_aligned_alloc(16, len, MALLOC_CAP_SPIRAM);
    blockGroesse = blockPuffer ? len : 0;
    ok = blockPuffer != nullptr;
    if (!ok) logf("JPEG-Block: kein Speicher (%d Byte)", len);
  }
  int zeile = 0;
  for (int i = 0; ok && i < anzahl; i++) {
    io.outbuf = blockPuffer;
    if ((i & 7) == 0 && esp_task_wdt_status(nullptr) == ESP_OK) esp_task_wdt_reset();   // großer Dekodier-Lauf bei vollem Kern 0 (WLAN) – Wächter füttern
    int e2 = jpeg_dec_process(hd, &io);
    if (e2 != JPEG_ERR_OK) { logf("JPEG-Block: Schritt %d/%d Fehler %d (len %d)", i, anzahl, e2, len); ok = false; break; }
    int zeilen = io.out_size / (b * 2);
    const uint16_t* q = (const uint16_t*)blockPuffer;
    for (int z = 0; z < zeilen && zeile < h; z++, zeile++) {
      if (!drehung180) memcpy(ziel + (size_t)zeile * zeilenAbstand, q + z * b, b * 2);
      else {
        uint16_t* zz = ziel + (size_t)(h - 1 - zeile) * zeilenAbstand + b - 1;
        const uint16_t* qq = q + z * b;
        for (int x = 0; x < b; x++) *zz-- = qq[x];
      }
    }
  }
  jpeg_dec_close(hd);
  return ok;
}

bool dekodierenNach(const uint8_t* d, size_t n, uint16_t* ziel, int b, int h, bool drehung180) {
  jpeg_dec_config_t c = DEFAULT_JPEG_DEC_CONFIG();
  c.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
  c.rotate = drehung180 ? JPEG_ROTATE_180D : JPEG_ROTATE_0D;
  return laufen(d, n, c, (uint8_t*)ziel, b * h * 2);
}

// Pixel (Software) drehen: r = 1 (90° rechts), 2 (180°), 3 (270°)
static uint16_t* drehenSw(uint16_t* q, int& b, int& h, int r) {
  if (!r) return q;
  int nb = (r == 2) ? b : h, nh = (r == 2) ? h : b;
  uint16_t* z = (uint16_t*)heap_caps_aligned_alloc(16, (size_t)nb * nh * 2, MALLOC_CAP_SPIRAM);
  if (!z) return q;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < b; x++) {
      int zx, zy;
      if (r == 1) { zx = h - 1 - y; zy = x; }
      else if (r == 2) { zx = b - 1 - x; zy = h - 1 - y; }
      else { zx = y; zy = b - 1 - x; }
      z[zy * nb + zx] = q[y * b + x];
    }
  heap_caps_free(q);
  b = nb; h = nh;
  return z;
}

// Nächster-Nachbar-Verkleinerung (nur falls der Dekoder allein nicht weit genug verkleinern kann)
static uint16_t* verkleinern(uint16_t* q, int& b, int& h, int zb, int zh) {
  uint16_t* z = (uint16_t*)heap_caps_aligned_alloc(16, (size_t)zb * zh * 2, MALLOC_CAP_SPIRAM);
  if (!z) return q;
  for (int y = 0; y < zh; y++) {
    const uint16_t* zeile = q + (size_t)(y * h / zh) * b;
    for (int x = 0; x < zb; x++) z[y * zb + x] = zeile[x * b / zb];
  }
  heap_caps_free(q);
  b = zb; h = zh;
  return z;
}

bool dekodieren(const uint8_t* d, size_t n, int zielB, int zielH, bool drehung180, uint16_t** aus, int& b, int& h) {
  *aus = nullptr;
  Info i;
  if (!info(d, n, i)) return false;
  if (i.breite > 16384 || i.hoehe > 16384) return false;
  // Drehung gesamt (im Uhrzeigersinn, Vierteldrehungen): EXIF 3 = 180°, 6 = 90°, 8 = 270° (Spiegelungen 2/4/5/7 selten -> ohne)
  int r = 0;
  if (i.ausrichtung == 3) r = 2; else if (i.ausrichtung == 6 || i.ausrichtung == 5) r = 1; else if (i.ausrichtung == 8 || i.ausrichtung == 7) r = 3;
  if (drehung180) r = (r + 2) & 3;
  bool quer = r & 1;
  // Zielgröße VOR der Drehung (Dekoder skaliert zuerst, dreht danach)
  int maxB = quer ? zielH : zielB, maxH = quer ? zielB : zielH;
  float f = fminf(1.0f, fminf((float)maxB / i.breite, (float)maxH / i.hoehe));
  int sb = (int)(i.breite * f) & ~7, sh = (int)(i.hoehe * f) & ~7;
  if (sb < 8) sb = 8;
  if (sh < 8) sh = 8;
  bool skalieren = sb != i.breite || sh != i.hoehe;
  // Der Dekoder verkleinert höchstens auf 1/8
  int db = sb, dh = sh;
  if (skalieren && (sb * 8 < i.breite || sh * 8 < i.hoehe)) {
    db = ((i.breite + 7) / 8 + 7) & ~7; dh = ((i.hoehe + 7) / 8 + 7) & ~7;
  }
  jpeg_dec_config_t c = DEFAULT_JPEG_DEC_CONFIG();
  c.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
  int ob = i.breite, oh = i.hoehe;
  if (skalieren) { c.scale.width = db; c.scale.height = dh; ob = db; oh = dh; }
  bool dekoderDreht = r && (ob % 8 == 0) && (oh % 8 == 0) && db == sb && dh == sh;
  if (dekoderDreht) c.rotate = (jpeg_rotate_t)r;
  size_t groesse = (size_t)ob * oh * 2;
  uint16_t* puffer = (uint16_t*)heap_caps_aligned_alloc(16, groesse + 64, MALLOC_CAP_SPIRAM);
  if (!puffer) return false;
  if (!laufen(d, n, c, (uint8_t*)puffer, groesse + 64)) {
    // Fallback: ohne Dekoder-Drehung (falls die Kombination nicht unterstützt wird)
    if (!dekoderDreht) { heap_caps_free(puffer); return false; }
    c.rotate = JPEG_ROTATE_0D; dekoderDreht = false;
    if (!laufen(d, n, c, (uint8_t*)puffer, groesse + 64)) { heap_caps_free(puffer); return false; }
  }
  int pb = ob, ph = oh;
  if (dekoderDreht && (r & 1)) { pb = oh; ph = ob; }
  if (db != sb || dh != sh) puffer = verkleinern(puffer, pb, ph, sb, sh);
  if (!dekoderDreht && r) puffer = drehenSw(puffer, pb, ph, r);
  *aus = puffer; b = pb; h = ph;
  return true;
}

}  // namespace jpeg
