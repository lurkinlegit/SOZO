// =============================================================================
//  Mach-Logic-Pro 1.0  -  site settings stored in flash (NVS)
//
//  Defaults come from secrets.h (and config.h for Modbus). Anything changed on
//  the AP web page is saved in flash and survives power cycles and re-flashing.
//  "factory" on the serial console restores the secrets.h defaults.
// =============================================================================
#pragma once
#include <Arduino.h>

struct Settings {
  char     wifiSsid[33];
  char     wifiPass[65];
  char     apn[48];
  char     simPin[9];
  char     mqttUri[96];
  char     mqttUser[48];
  char     mqttPass[64];
  char     location[32];
  char     name[32];
  uint8_t  mbId;             // legacy (before the Modbus tab): only seeds its first-boot defaults
  uint32_t mbBaud;
  char     apPass[65];       // WPA2 password of the configuration access point (>= 8 chars)
  char     adminPass[33];    // login for the settings page (user "admin")
};

extern Settings gSet;

void settingsLoad();          // call once in setup(), before the uplink / Modbus start
bool settingsSave();
void settingsFactoryReset();  // erase saved values -> secrets.h defaults
void settingsPrint();         // serial "settings" command (passwords masked)