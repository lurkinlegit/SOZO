// =============================================================================
//  Mach-Logic-Pro 1.0  -  Analog input settings  (see ai_cfg.h)
// =============================================================================
#include "ai_cfg.h"
#include "config.h"
#include <Preferences.h>
#include <math.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#define AI_CFG_VERSION 1                         // bump if AiUserCfg changes

struct AiStore {                                 // what is saved in flash
  uint8_t   version;
  AiUserCfg ch[8];
};

static AiUserCfg         cfg[8];
static SemaphoreHandle_t mtx = nullptr;          // io task reads, web server writes

static void lock()   { if (!mtx) mtx = xSemaphoreCreateMutex(); xSemaphoreTake(mtx, portMAX_DELAY); }
static void unlock() { xSemaphoreGive(mtx); }

static void defaults(AiUserCfg* c) {
  for (uint8_t i = 0; i < 8; i++) c[i] = { AI_DEFAULT_ENABLED != 0, AI_DEFAULT_MIN, AI_DEFAULT_MAX };
}

void aiCfgLoad() {
  AiStore s = {};
  Preferences p;
  bool ok = false;
  if (p.begin("aicfg", true)) {
    ok = p.getBytes("cfg", &s, sizeof(s)) == sizeof(s) && s.version == AI_CFG_VERSION;
    p.end();
  }
  lock();
  if (ok) memcpy(cfg, s.ch, sizeof(cfg)); else defaults(cfg);
  unlock();
  Serial.printf("[AI] channel settings %s\n", ok ? "loaded from flash" : "= defaults (none saved yet)");
}

AiUserCfg aiCfgGet(uint8_t ch) {
  lock();
  AiUserCfg c = cfg[ch & 7];
  unlock();
  return c;
}

const char* aiCfgSave(const AiUserCfg* c) {
  static char msg[80];
  for (uint8_t i = 0; i < 8; i++) {
    if (!c[i].en) continue;                      // a disabled channel's numbers don't matter
    if (isnan(c[i].min) || isnan(c[i].max) || isinf(c[i].min) || isinf(c[i].max)) {
      snprintf(msg, sizeof(msg), "AI%u: min and max must be numbers", i + 1); return msg;
    }
    if (fabsf(c[i].min) > 1e6f || fabsf(c[i].max) > 1e6f) {
      snprintf(msg, sizeof(msg), "AI%u: min / max too large (limit 1000000)", i + 1); return msg;
    }
    if (c[i].min == c[i].max) {
      snprintf(msg, sizeof(msg), "AI%u: min and max must be different", i + 1); return msg;
    }
  }
  AiStore s = {};
  s.version = AI_CFG_VERSION;
  memcpy(s.ch, c, sizeof(s.ch));
  Preferences p;
  if (!p.begin("aicfg", false)) return "Saving to flash failed";
  bool ok = p.putBytes("cfg", &s, sizeof(s)) == sizeof(s);
  p.end();
  if (!ok) return "Saving to flash failed";
  lock();
  memcpy(cfg, c, sizeof(cfg));                   // used from the next reading on
  unlock();
  Serial.println(F("[AI] channel settings saved"));
  return nullptr;
}

void aiCfgReset() {
  Preferences p;
  if (p.begin("aicfg", false)) { p.clear(); p.end(); }
  lock();
  defaults(cfg);
  unlock();
}

static String num(float v) {                     // 1.5 -> "1.5", -50 -> "-50"
  char b[24];
  snprintf(b, sizeof(b), "%g", (double)v);
  return String(b);
}

String aiCfgJson() {
  AiUserCfg c[8];
  lock(); memcpy(c, cfg, sizeof(c)); unlock();
  String j = "{\"ch\":[";
  for (uint8_t i = 0; i < 8; i++) {
    if (i) j += ",";
    j += "{\"en\":" + String(c[i].en ? 1 : 0) + ",\"min\":" + num(c[i].min) + ",\"max\":" + num(c[i].max) + "}";
  }
  return j + "]}";
}

void aiCfgPrint() {
  Serial.println(F("AI   EN   MIN (4 mA)   MAX (20 mA)"));
  for (uint8_t i = 0; i < 8; i++) {
    AiUserCfg c = aiCfgGet(i);
    Serial.printf("AI%u  %-3s  %10g   %10g\n", i + 1, c.en ? "on" : "off", (double)c.min, (double)c.max);
  }
}