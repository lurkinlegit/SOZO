// =============================================================================
//  Mach-Logic-Pro 1.0  -  Digital input / relay selection  (see dio_cfg.h)
// =============================================================================
#include "dio_cfg.h"
#include "config.h"
#include <Preferences.h>

#define DIO_CFG_VERSION 1                        // bump if DioStore changes

struct DioStore {                                // what is saved in flash
  uint8_t version;
  uint8_t diMask;                                // bit n = DI(n+1) enabled
  uint8_t doMask;                                // bit n = DO(n+1) enabled
};

// One byte each: written by the web server task, read by others. A byte is
// read / written in one step, so no lock is needed.
static volatile uint8_t diEn = DIO_DEFAULT_DI_MASK;
static volatile uint8_t doEn = DIO_DEFAULT_DO_MASK;

void dioCfgLoad() {
  DioStore s = {};
  Preferences p;
  bool ok = false;
  if (p.begin("diocfg", true)) {
    ok = p.getBytes("cfg", &s, sizeof(s)) == sizeof(s) && s.version == DIO_CFG_VERSION;
    p.end();
  }
  diEn = ok ? s.diMask : DIO_DEFAULT_DI_MASK;
  doEn = ok ? s.doMask : DIO_DEFAULT_DO_MASK;
  Serial.printf("[DIO] channel selection %s (DI 0x%02X, DO 0x%02X)\n",
                ok ? "loaded from flash" : "= defaults (none saved yet)", diEn, doEn);
}

bool dioDiEnabled(uint8_t ch) { return (diEn >> (ch & 7)) & 1; }
bool dioDoEnabled(uint8_t ch) { return (doEn >> (ch & 7)) & 1; }

const char* dioCfgSave(uint8_t diMask, uint8_t doMask) {
  DioStore s = { DIO_CFG_VERSION, diMask, doMask };
  Preferences p;
  if (!p.begin("diocfg", false)) return "Saving to flash failed";
  bool ok = p.putBytes("cfg", &s, sizeof(s)) == sizeof(s);
  p.end();
  if (!ok) return "Saving to flash failed";
  diEn = diMask;                                 // used from the next message on
  doEn = doMask;
  Serial.printf("[DIO] channel selection saved (DI 0x%02X, DO 0x%02X)\n", diMask, doMask);
  return nullptr;
}

void dioCfgReset() {
  Preferences p;
  if (p.begin("diocfg", false)) { p.clear(); p.end(); }
  diEn = DIO_DEFAULT_DI_MASK;
  doEn = DIO_DEFAULT_DO_MASK;
}

String dioCfgJson() {
  String j = "{\"di\":[";
  for (uint8_t i = 0; i < 8; i++) { if (i) j += ','; j += dioDiEnabled(i) ? '1' : '0'; }
  j += "],\"do\":[";
  for (uint8_t i = 0; i < 8; i++) { if (i) j += ','; j += dioDoEnabled(i) ? '1' : '0'; }
  j += "]}";
  return j;
}

void dioCfgPrint() {
  Serial.print(F("DI enabled :"));
  for (uint8_t i = 0; i < 8; i++) Serial.printf(" DI%u=%s", i + 1, dioDiEnabled(i) ? "on" : "off");
  Serial.print(F("\nDO enabled :"));
  for (uint8_t i = 0; i < 8; i++) Serial.printf(" DO%u=%s", i + 1, dioDoEnabled(i) ? "on" : "off");
  Serial.println(F("\n(enabled = shown on the Status page and sent to MQTT as 0/1; disabled relays refuse cloud commands)"));
}