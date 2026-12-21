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
  char     mqttPrefix[33];   // first topic level, e.g. "Org_sozo" (letters, digits, _ - .)
  char     location[32];
  char     name[32];
  uint8_t  mbId;             // legacy (before the Modbus tab): only seeds its first-boot defaults
  uint32_t mbBaud;
  char     apPass[65];       // WPA2 password of the configuration access point (>= 8 chars)
  char     adminPass[33];    // login for the settings page (user "admin")
  uint8_t  ethStatic;        // Ethernet: 0 = DHCP (default), 1 = static IP below
  char     ethIp[16];        // static IP,    e.g. "192.168.1.50"
  char     ethMask[16];      // subnet mask,  e.g. "255.255.255.0"
  char     ethGw[16];        // gateway,      e.g. "192.168.1.1"
  char     ethDns[16];       // DNS server,   e.g. "8.8.8.8" (empty = gateway)
};

extern Settings gSet;

void settingsLoad();          // call once in setup(), before the uplink / Modbus start
bool settingsSave();
void settingsFactoryReset();  // erase saved values -> secrets.h defaults
void settingsPrint();         // serial "settings" command (passwords masked)

// MQTT topic prefix check: 1-32 chars, only A-Z a-z 0-9 _ - .  (no / + # or spaces).
// Returns nullptr if valid, otherwise an error message for the web page.
const char* mqttPrefixError(const char* p);

// Ethernet static IP check (dotted IPv4). dns may be empty. nullptr if valid,
// otherwise an error message for the web page.
const char* ethStaticError(const char* ip, const char* mask, const char* gw, const char* dns);
// "192.168.1.50" -> 0xC0A80132 (host order). false if not a valid IPv4 address.
bool        parseIpv4(const char* s, uint32_t& out);