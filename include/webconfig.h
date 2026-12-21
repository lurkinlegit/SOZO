// =============================================================================
//  Mach-Logic-Pro 1.0  -  configuration access point + web page
//
//  The board always runs its own WiFi network while powered:
//     SSID  Ficus-GW-<last 6 MAC digits>     password: settings "ap_pass" (WPA2)
//     page  http://192.168.4.1  (opens by itself on most phones - captive portal)
//  The pages are files in data/ (index.html, settings.html, login.html,
//  style.css, app.js), uploaded to flash with "pio run -t uploadfs".
//  JSON API used by the pages:
//     GET  /api/status     live values                     (no login)
//     POST /api/login      user=admin, pass -> session cookie
//     POST /api/logout
//     GET  /api/settings   current settings, no passwords  (login)
//     POST /api/settings   save -> restart in 3 s          (login)
//  Runs alongside Ethernet / WiFi / GSM; telemetry keeps flowing.
// =============================================================================
#pragma once
#include <Arduino.h>
#include "mode_select.h"

void        webconfigBegin(LinkMode mode);   // call in setup(), before uplinkBegin()
bool        webconfigFsOk();                  // web pages (LittleFS) mounted - else storage fault
void        webconfigService();              // call every loop()
const char* webconfigSsid();