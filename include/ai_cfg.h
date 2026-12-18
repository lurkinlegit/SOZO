// =============================================================================
//  Mach-Logic-Pro 1.0  -  Analog input settings (web page "Analog" tab)
//
//  Per channel the customer sets, from the sensor's datasheet:
//    enabled   on / off
//    min       sensor value at  4 mA   (e.g. -50)
//    max       sensor value at 20 mA   (e.g.  70)
//  The firmware then gives, for every enabled channel:
//    count  0..100 = position between 4 mA (0) and 20 mA (100)  -> sent to MQTT
//    value  min..max = the sensor reading in its own unit          -> web page
//  e.g. min -50, max 70: 4 mA = -50 = count 0, 12 mA = 10 = count 50,
//  20 mA = 70 = count 100. Below AI_OPEN_MA = wire break (not sent).
//
//  Stored in flash (NVS namespace "aicfg"), used at once - no restart.
//  Defaults (first boot, "factory"): AI_DEFAULT_* in config.h.
// =============================================================================
#pragma once
#include <Arduino.h>

struct AiUserCfg {
  bool  en;
  float min;      // sensor value at 4 mA
  float max;      // sensor value at 20 mA
};

void        aiCfgLoad();                         // setup(): flash -> RAM (defaults if none)
AiUserCfg   aiCfgGet(uint8_t ch);                // copy for channel 0..7 (any task)
// Check and store all 8 channels. nullptr = OK, else a message for the web page.
const char* aiCfgSave(const AiUserCfg* c);
void        aiCfgReset();                        // back to the defaults (serial "factory")
String      aiCfgJson();                         // {"ch":[{"en":1,"min":0,"max":100},...]}
void        aiCfgPrint();                        // serial "ai"