#pragma once
// WLAN, Einrichtungs-WLAN (mit Umleitung auf die Einrichtungsseite), Netzwerkname, Internetzeit.
// Selbstheilung: Verbindung wird ohne Ende neu versucht (mit Pausen), der WLAN-Treiber nach langer Störung neu
// gestartet, die Uhrzeit stündlich abgeglichen. Ohne Internet läuft die Uhr intern weiter (auch über Neustarts).
#include <Arduino.h>

namespace netz {
void start();
bool wlanEingestellt();
bool verbunden();
String ip();
int rssi();
String hostname();                 // z. B. "bilderrahmen"
String adresse();                  // "http://192.168.178.23" (oder die Einrichtungsadresse)
String zustandText();              // für Anzeige/Weboberfläche
void hostnameNeu();                // Name geändert: Netzwerkname (mDNS) neu anmelden

// Einrichtungs-WLAN
void einrichtenStarten();
void einrichtenBeenden();
bool einrichtungAktiv();
String apName();
String apKennwort();
String apAdresse();                // http://192.168.4.1

// WLAN wechseln (aus der Weboberfläche): speichert und verbindet neu
void wlanSetzen(const String& ssid, const String& pw);
String suchergebnisJson();         // [{"ssid":..,"rssi":..,"offen":bool}] (sucht, wenn nötig; dauert ~3 s)

// Uhrzeit
bool zeitOk();                     // Uhrzeit bekannt (Internet, Browser oder vom letzten Neustart)
bool zeitVomInternet();            // in den letzten 48 h mit dem Internet abgeglichen
void zeitVomBrowser(time_t t);     // nur genutzt, wenn keine Internetzeit da ist
String zeitQuelle();
void zeitzoneSetzen();
}  // namespace netz
