// =============================================================================
//  Mach-Logic-Pro 1.0  -  Fault register  (see fault.h)
// =============================================================================
#include "fault.h"
#include <Arduino.h>
#include <string.h>
#include "config.h"

#if defined(ESP_PLATFORM)
#include <Preferences.h>
#include <esp_system.h>
static portMUX_TYPE fmux = portMUX_INITIALIZER_UNLOCKED;
#define FLOCK()   portENTER_CRITICAL(&fmux)
#define FUNLOCK() portEXIT_CRITICAL(&fmux)
#else                                   // host tests
#define FLOCK()
#define FUNLOCK()
#endif

static volatile uint32_t mask     = 0;
static volatile uint32_t testMask = 0;
static FaultDebounce     deb[4];        // the four blink faults

static uint8_t raiseN(FaultId f) {
  switch (f) {
    case FAULT_RS485: return FAULT_RS485_RAISE;
    case FAULT_ADC:   return FAULT_ADC_RAISE;
    case FAULT_IOEXP: return FAULT_IOEXP_RAISE;
    case FAULT_RTC:   return FAULT_RTC_RAISE;
    default:          return 1;
  }
}
static uint8_t clearN(FaultId f) { return f == FAULT_ADC ? FAULT_ADC_CLEAR : 1; }

void faultSet(FaultId f, bool on) {
  FLOCK();
  if (on) mask |= (1u << f); else mask &= ~(1u << f);
  if (f <= FAULT_RTC) { deb[f] = FaultDebounce(); deb[f].active = on; }
  FUNLOCK();
}

void faultObserve(FaultId f, bool bad) {
  if (f > FAULT_RTC) { faultSet(f, bad); return; }
  bool was, now;
  FLOCK();
  was = (mask >> f) & 1;
  now = deb[f].feed(bad, raiseN(f), clearN(f));
  if (now) mask |= (1u << f); else mask &= ~(1u << f);
  FUNLOCK();
  if (now != was) Serial.printf("[FAULT] %s %s\n", now ? "RAISED:" : "cleared:", faultText(f));
}

uint32_t faultRealMask()       { return mask; }
uint32_t faultMask()           { return mask | testMask; }
bool     faultActive(FaultId f){ return (faultMask() >> f) & 1; }
void     faultTest(uint32_t m) { testMask = m; }

const char* faultText(FaultId f) {
  switch (f) {
    case FAULT_RS485:    return "RS485 COM-ERROR - a Modbus device does not reply";
    case FAULT_ADC:      return "ADC (MCP3208) not answering";
    case FAULT_IOEXP:    return "DI/DO expander (TCA6408, I2C) not answering";
    case FAULT_RTC:      return "RTC fault or RTC coin cell empty";
    case FAULT_RESTARTS: return "System fault - repeated restarts";
    case FAULT_STORAGE:  return "System fault - storage error";
    case FAULT_ROLLBACK: return "System fault - firmware rolled back";
  }
  return "unknown fault";
}

static const FaultId ALL[] = { FAULT_RS485, FAULT_ADC, FAULT_IOEXP, FAULT_RTC,
                               FAULT_RESTARTS, FAULT_STORAGE, FAULT_ROLLBACK };

size_t faultJson(char* out, size_t len) {
  if (len < 3) { if (len) out[0] = 0; return 0; }
  uint32_t m = faultMask();
  size_t o = 0;
  out[o++] = '[';
  bool first = true;
  for (FaultId f : ALL) {
    if (!((m >> f) & 1)) continue;
    const char* t = faultText(f);
    size_t need = strlen(t) + 3 + (first ? 0 : 1);
    if (o + need + 1 >= len) break;
    if (!first) out[o++] = ',';
    out[o++] = '"';
    memcpy(out + o, t, strlen(t)); o += strlen(t);
    out[o++] = '"';
    first = false;
  }
  out[o++] = ']';
  out[o] = 0;
  return o;
}

void faultPrint() {
  uint32_t m = faultMask();
  Serial.printf("faults    : 0x%03lX%s\n", (unsigned long)m, testMask ? "  (includes TEST bits - 'fault test off')" : "");
  if (!m) { Serial.println(F("            none")); return; }
  for (FaultId f : ALL) if ((m >> f) & 1) Serial.printf("            - %s\n", faultText(f));
}

uint8_t faultNextRestartCount(uint8_t stored, bool abnormal) {
  if (!abnormal) return 0;
  return stored < 250 ? stored + 1 : stored;
}

// ----------------------------------------------------------------------------
//  Restarts + flash check (board only)
// ----------------------------------------------------------------------------
#if defined(ESP_PLATFORM)
#define FAULT_NVS_NS "fault"
static uint8_t restartCount = 0;
static bool    countForgotten = false;

static const char* resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_EXT:       return "reset pin";
    case ESP_RST_SW:        return "software restart";
    case ESP_RST_PANIC:     return "CRASH";
    case ESP_RST_INT_WDT:   return "INTERRUPT WATCHDOG";
    case ESP_RST_TASK_WDT:  return "TASK WATCHDOG";
    case ESP_RST_WDT:       return "WATCHDOG";
    case ESP_RST_BROWNOUT:  return "BROWNOUT (supply dip)";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    default:                return "other";
  }
}

void faultBootBegin() {
  esp_reset_reason_t r = esp_reset_reason();
  bool abnormal = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT ||
                  r == ESP_RST_WDT   || r == ESP_RST_BROWNOUT;
  Preferences p;
  if (!p.begin(FAULT_NVS_NS, false)) {             // settings flash cannot be opened
    faultSet(FAULT_STORAGE, true);
    Serial.printf("[FAULT] restart reason: %s - settings flash (NVS) NOT usable\n", resetName(r));
    return;
  }
  restartCount = faultNextRestartCount(p.getUChar("rst", 0), abnormal);
  p.putUChar("rst", restartCount);
  p.end();
  if (restartCount >= FAULT_RESTART_LIMIT) faultSet(FAULT_RESTARTS, true);
  Serial.printf("[FAULT] restart reason: %s (abnormal restarts in a row: %u)\n", resetName(r), restartCount);
}

void faultService(uint32_t nowMs) {
  // Ran long enough: the last restart was not part of a crash loop.
  if (!countForgotten && nowMs >= FAULT_RESTART_OK_MIN * 60000UL) {
    countForgotten = true;
    if (restartCount) {
      Preferences p;
      if (p.begin(FAULT_NVS_NS, false)) { p.putUChar("rst", 0); p.end(); }
      restartCount = 0;
    }
  }
  if (nowMs >= FAULT_RESTART_CLEAR_MIN * 60000UL && (faultRealMask() >> FAULT_RESTARTS) & 1) {
    faultSet(FAULT_RESTARTS, false);
    Serial.printf("[FAULT] cleared: no crash for %u min\n", (unsigned)FAULT_RESTART_CLEAR_MIN);
  }
}
#else
void faultBootBegin() {}
void faultService(uint32_t) {}
#endif