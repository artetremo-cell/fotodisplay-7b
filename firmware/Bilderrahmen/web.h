#pragma once
// Weboberfläche + Schnittstelle (esp_http_server, Kern 1).
#include <Arduino.h>

namespace web {
void start();
bool beschaeftigt();   // gerade Übertragung/Update (keine Wartung, kein Kartentest)
}  // namespace web
