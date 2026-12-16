#pragma once
// JPEG-Dekodieren mit esp_new_jpeg (SIMD-optimiert für den S3), direkt in RGB565 (little endian = Framebuffer-Format).
#include <Arduino.h>

namespace jpeg {
struct Info { int breite = 0, hoehe = 0, ausrichtung = 1; };   // ausrichtung = EXIF-Orientation 1..8

// Kopf lesen (Größe + EXIF-Ausrichtung). false = kein lesbares JPEG.
bool info(const uint8_t* d, size_t n, Info& i);

// Bild so dekodieren, dass es in zielB x zielH passt (verkleinert, nie vergrößert), Seitenverhältnis bleibt.
// drehung180: zusätzlich um 180° drehen (Anzeige steht auf dem Kopf). EXIF-Ausrichtung wird berücksichtigt.
// Ergebnis in *aus (mit heap_caps_aligned_alloc im PSRAM angelegt, Aufrufer gibt mit heap_caps_free frei), Größe in b/h.
bool dekodieren(const uint8_t* d, size_t n, int zielB, int zielH, bool drehung180, uint16_t** aus, int& b, int& h);

// Schnellweg für Videobilder: Bild hat genau die Größe b x h, Ausgabe direkt nach ziel (16-Byte-ausgerichtet).
bool dekodierenNach(const uint8_t* d, size_t n, uint16_t* ziel, int b, int h, bool drehung180);
// Wie dekodierenNach, aber blockweise über einen kleinen internen Puffer (fast doppelt so schnell);
// zeilenAbstand = Breite des Ziels in Pixeln (z. B. 1024 beim Schreiben mitten in den Bildspeicher).
// Breite und Höhe müssen Vielfache von 8 sein. Darf gleichzeitig auf beiden Kernen laufen.
bool dekodierenBlock(const uint8_t* d, size_t n, uint16_t* ziel, int b, int h, bool drehung180, int zeilenAbstand = 0);
}  // namespace jpeg
