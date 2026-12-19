// =============================================================================
//  Mach-Logic-Pro 1.0  -  I/O acquisition firmware (Part 1)
//  ESP32-S3-WROOM-1U-N8  |  Arduino-ESP32 core 2.x / 3.x
//
//  * 8 x analog inputs  : MCP3208 (SPI)  -> raw, volts, mA, scaled value, status
//  * 8 x digital inputs : TCA6408A U13 (I2C, INT on GPIO48) -> debounced state
//                         + rising-edge pulse counter
//  * 8 x relay outputs  : TCA6408A U14 (I2C) -> forced OFF at boot, switched from
//                         the cloud (do_cmd.cpp, MQTT <base>/cmd) or the serial console
//  * DS3231 RTC         : timestamp (optional, auto-detected)
//
//  Everything is printed on the USB (CH340 -> UART0) serial monitor @115200.
//  Part 2 (Ethernet / WiFi / GSM upload) will consume the `IoSnapshot` struct.
//
//  PlatformIO: see platformio.ini (USB CDC On Boot disabled via build_flags)
//  Serial goes to UART0 -> CH340G -> USB-C
//
//  Serial commands (type + Enter):  help | table | json | rate <ms> |
//    do <1-8> <0|1> | doall <0|1> | cmd <frame|json> | crc <hex> | scan | reset |
//    time | settime YYYY-MM-DD HH:MM:SS  ... (see printHelp)
//
//  FreeRTOS tasks (who runs what):
//    io      core 1, prio 4  DI (5 ms / INT), AI (100 ms),
//                            BOOT button + LEDs. Nothing else can hold it up.
//    modbus  core 1, prio 3  RS485 polling (modbus_rtu.cpp)
//    loop()  core 1, prio 1  serial console + report, MQTT uplink, cloud relay
//                            commands (do_cmd.cpp), NTP->RTC,
//                            captive-portal DNS, restart after Save
//    httpd   core 0, prio 2  web pages + API (webconfig.cpp, esp_http_server)
//    gsm     core 0, prio 1  GSM mode only: N706 AT commands (uplink.cpp)
//    + the core's own tasks: WiFi / TCP-IP, Ethernet, MQTT client.
//  Shared data: the I/O snapshot `io` and the I2C bus (expanders + RTC) are
//  only touched while holding ioMtx (IoLock); readers take a copy (ioCopy()).
//  The Modbus module has its own lock.
// =============================================================================
#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>

#include "board_pins.h"
#include "config.h"
#include "mcp3208.h"
#include "tca6408.h"
#include "mode_select.h"
#include "uplink.h"
#include "modbus_rtu.h"
#include "settings.h"
#include "webconfig.h"
#include "do_cmd.h"
#include "ai_cfg.h"
#include <Preferences.h>
#include <stdarg.h>
#include <time.h>

// ----------------------------------------------------------------------------
//  Data model (shared with the upload code in part 2)
// ----------------------------------------------------------------------------
enum AiStatus : uint8_t { AI_OK = 0, AI_OPEN, AI_OVER, AI_OFF };

struct AiReading {
  uint16_t raw;       // 0..4095 (averaged)
  float    volts;     // at ADC pin
  float    mA;        // loop current
  float    count;     // 0..100 = 4..20 mA (shown on the Analog tab)
  float    value;     // sensor value: min..max from the Analog tab (sent to MQTT)
  AiStatus status;
};

struct IoSnapshot {
  uint32_t  uptimeMs;
  char      timestamp[20];   // "YYYY-MM-DD HH:MM:SS" or "" if no RTC
  AiReading ai[8];
  bool      di[8];           // true = input energised
  uint32_t  diCount[8];      // rising-edge counts since boot / reset
  bool      doState[8];      // relay commands
  bool      diOk, doOk, adcOk, rtcOk;
};

static IoSnapshot io = {};

// One lock for the I/O data AND the I2C bus (expanders + RTC share it).
// Recursive: a locked function may call another locked function.
static SemaphoreHandle_t ioMtx = nullptr;
struct IoLock {
  IoLock()  { xSemaphoreTakeRecursive(ioMtx, portMAX_DELAY); }
  ~IoLock() { xSemaphoreGiveRecursive(ioMtx); }
};
// Consistent copy of the I/O data for reports, MQTT and the web page
static IoSnapshot ioCopy() { IoLock l; return io; }

// ----------------------------------------------------------------------------
//  Drivers / globals
// ----------------------------------------------------------------------------
static SPIClass adcSPI(FSPI);   // HSPI left free for the W5500 in part 2
static MCP3208  adc;
static TCA6408  diExp;
static TCA6408  doExp;

static volatile bool diIntFlag = false;
static void IRAM_ATTR onDiInt() { diIntFlag = true; }

static float    aiFiltered[8];
static bool     aiFirst = true;

static uint8_t  diStable   = 0x00;  // debounced logical state, bit n = DI(n+1)
static uint8_t  diLastRaw  = 0x00;
static uint8_t  diStableCnt[8] = {0};
static uint8_t  doShadow   = 0x00;  // expander output register image
static uint8_t  doSaved    = 0x00;  // relay states last saved in flash, bit n = DO(n+1)

static volatile bool jsonMode = false;
static uint32_t printMs    = PRINT_MS_DEFAULT;
static bool     expanderConflict = false;

// ----------------------------------------------------------------------------
//  Helpers
// ----------------------------------------------------------------------------
static const char* aiStatusStr(AiStatus s) {
  switch (s) {
    case AI_OK:   return "OK";
    case AI_OPEN: return "OPEN";
    case AI_OVER: return "OVER";
    default:      return "OFF";
  }
}

static uint8_t bcd2dec(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static uint8_t dec2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

static bool i2cPresent(uint8_t addr) {
  IoLock l;
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

static void i2cScan() {
  Serial.println(F("[I2C] scanning..."));
  uint8_t n = 0;
  for (uint8_t a = 1; a < 127; a++) {
    if (i2cPresent(a)) {
      Serial.printf("[I2C]   found 0x%02X", a);
      if (a == 0x20 || a == 0x21) Serial.print(F("  (TCA6408A)"));
      if (a == 0x68)              Serial.print(F("  (DS3231 RTC)"));
      Serial.println();
      n++;
    }
  }
  if (!n) Serial.println(F("[I2C]   no devices - check SDA=GPIO14 / SCL=GPIO21 / 3V3"));
}

// ----------------------------------------------------------------------------
//  RTC (DS3231)
// ----------------------------------------------------------------------------
static bool rtcRead(char* out /*20*/) {
  IoLock l;
  Wire.beginTransmission(RTC_ADDR);
  Wire.write(0x00);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)RTC_ADDR, 7) != 7) return false;
  uint8_t r[7];
  for (int i = 0; i < 7; i++) r[i] = Wire.read();
  snprintf(out, 20, "%04u-%02u-%02u %02u:%02u:%02u",
           2000 + bcd2dec(r[6]), bcd2dec(r[5] & 0x1F), bcd2dec(r[4] & 0x3F),
           bcd2dec(r[2] & 0x3F), bcd2dec(r[1] & 0x7F), bcd2dec(r[0] & 0x7F));
  return true;
}

static bool rtcSet(int Y, int M, int D, int h, int m, int s) {
  if (Y < 2000 || Y > 2099 || M < 1 || M > 12 || D < 1 || D > 31 ||
      h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) return false;
  IoLock l;
  Wire.beginTransmission(RTC_ADDR);
  Wire.write(0x00);
  Wire.write(dec2bcd(s));
  Wire.write(dec2bcd(m));
  Wire.write(dec2bcd(h));           // 24 h mode
  Wire.write(1);                    // day-of-week (unused)
  Wire.write(dec2bcd(D));
  Wire.write(dec2bcd(M));
  Wire.write(dec2bcd(Y - 2000));
  if (Wire.endTransmission() != 0) return false;
  // clear OSF flag (status reg 0x0F bit 7)
  Wire.beginTransmission(RTC_ADDR);
  Wire.write(0x0F);
  Wire.write(0x00);
  return Wire.endTransmission() == 0;
}

// Days since 1970-01-01 for a civil date (UTC). H. Hinnant's algorithm.
static int32_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int32_t)doe - 719468;
}

// RTC time as Unix seconds (UTC) for the telemetry "timestamp".
// Returns 0 if there is no RTC, its oscillator stopped (OSF) or it was never
// set (year before 2025). Then the NTP clock is used if it has synced.
static uint32_t rtcReadEpoch() {
  IoLock l;
  if (io.rtcOk) {
    Wire.beginTransmission(RTC_ADDR);
    Wire.write(0x0F);                                 // status register
    bool ok = Wire.endTransmission(false) == 0 && Wire.requestFrom((int)RTC_ADDR, 1) == 1
              && !(Wire.read() & 0x80);               // OSF clear = time valid
    if (ok) {
      Wire.beginTransmission(RTC_ADDR);
      Wire.write(0x00);
      if (Wire.endTransmission(false) == 0 && Wire.requestFrom((int)RTC_ADDR, 7) == 7) {
        uint8_t r[7];
        for (int i = 0; i < 7; i++) r[i] = Wire.read();
        int year = 2000 + bcd2dec(r[6]);
        if (year >= 2025) {
          int32_t days = daysFromCivil(year, bcd2dec(r[5] & 0x1F), bcd2dec(r[4] & 0x3F));
          return (uint32_t)days * 86400UL + bcd2dec(r[2] & 0x3F) * 3600UL
                 + bcd2dec(r[1] & 0x7F) * 60UL + bcd2dec(r[0] & 0x7F);
        }
      }
    }
  }
  time_t t = time(nullptr);                           // fallback: NTP clock
  return (t > 1735689600) ? (uint32_t)t : 0;
}

// Keep the RTC on UTC from internet time (NTP is started by the uplink once
// the link has an IP). First sync as soon as NTP answers, then every 6 h.
static void serviceTimeSync() {
  static uint32_t lastCheck = 0, lastSync = 0;
  static bool synced = false;
  uint32_t now = millis();
  if (now - lastCheck < 10000) return;
  lastCheck = now;
  if (!io.rtcOk || (synced && now - lastSync < 6UL * 3600UL * 1000UL)) return;

  time_t t = time(nullptr);
  if (t < 1735689600) return;                         // NTP not answered yet (< 2025)
  struct tm g;
  gmtime_r(&t, &g);
  if (rtcSet(g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec)) {
    synced = true;
    lastSync = now;
    Serial.printf("[RTC] set from NTP: %04d-%02d-%02d %02d:%02d:%02d UTC\n",
                  g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec);
  }
}

// ----------------------------------------------------------------------------
//  Digital outputs
// ----------------------------------------------------------------------------
static bool setDO(uint8_t idx /*0..7*/, bool on) {
  IoLock l;
  if (!io.doOk || idx > 7) return false;
  uint8_t img = doShadow;
  if (on) img |=  (1 << DO_BIT[idx]);
  else    img &= ~(1 << DO_BIT[idx]);
  if (!doExp.writeOutputs(img)) return false;
  doShadow = img;
  io.doState[idx] = on;
  return true;
}

static void setAllDO(bool on) {
  for (uint8_t i = 0; i < 8; i++) setDO(i, on);
}

// ---- For the cloud commands (do_cmd.cpp) ----
// Several relays in ONE expander write: for every bit set in mask,
// DO(n+1) = bit n of values. bit 0 = DO1.
static bool writeDoMask(uint8_t mask, uint8_t values) {
  IoLock l;
  if (!io.doOk) return false;
  uint8_t img = doShadow;
  for (uint8_t i = 0; i < 8; i++) {
    if (!((mask >> i) & 1)) continue;
    if ((values >> i) & 1) img |=  (1 << DO_BIT[i]);
    else                   img &= ~(1 << DO_BIT[i]);
  }
  if (!doExp.writeOutputs(img)) return false;
  doShadow = img;
  for (uint8_t i = 0; i < 8; i++) if ((mask >> i) & 1) io.doState[i] = (values >> i) & 1;
  return true;
}

// Relay states read back from the expander's output register (bit 0 = DO1)
static bool readDoStates(uint8_t& states) {
  IoLock l;
  if (!io.doOk) return false;
  uint8_t img;
  if (!doExp.readReg(TCA6408::OUTPUT_PORT, img)) return false;
  states = 0;
  for (uint8_t i = 0; i < 8; i++) if ((img >> DO_BIT[i]) & 1) states |= (1 << i);
  return true;
}

// ---- Relay state kept over a power cut (DO_RESTORE_AT_BOOT) ----
// Flash namespace "dostate", key "do": bit n = DO(n+1). Written from loop()
// only when the relays changed, so a cloud / serial command costs one write.
#define DO_NVS_NS  "dostate"

static uint8_t doStateLoad() {
  Preferences p;
  uint8_t v = 0;
  if (p.begin(DO_NVS_NS, true)) { v = p.getUChar("do", 0); p.end(); }
  return v;
}

static void serviceDoSave() {
  if (!DO_RESTORE_AT_BOOT) return;
  uint8_t now = 0;
  {
    IoLock l;
    if (!io.doOk) return;
    for (uint8_t i = 0; i < 8; i++) if (io.doState[i]) now |= (1 << i);
  }
  if (now == doSaved) return;                       // nothing changed
  Preferences p;
  if (p.begin(DO_NVS_NS, false)) {
    if (p.putUChar("do", now) == 1) doSaved = now;  // retried next loop if it failed
    p.end();
  }
}

static void doStateClear() {
  Preferences p;
  if (p.begin(DO_NVS_NS, false)) { p.clear(); p.end(); }
}

// ----------------------------------------------------------------------------
//  Digital inputs  (poll + INT, per-channel debounce, rising-edge counter)
// ----------------------------------------------------------------------------
// Read expander and remap to logical DI1..DI8 (bit0 = DI1), true = energised
static bool readDiLogical(uint8_t& logical) {
  IoLock l;
  uint8_t port;
  if (!diExp.readInputs(port)) return false;
  logical = 0;
  for (uint8_t i = 0; i < 8; i++) {
    bool level  = (port >> DI_BIT[i]) & 1;
    bool active = DI_ACTIVE_LOW ? !level : level;
    if (active) logical |= (1 << i);
  }
  return true;
}

static void serviceDigitalInputs(bool force) {
  static uint32_t last = 0;
  uint32_t now = millis();
  if (!force && (now - last) < DI_POLL_MS) return;
  last = now;
  IoLock l;
  if (!io.diOk) return;

  uint8_t logical;
  if (!readDiLogical(logical)) {        // reading also clears the INT line
    static uint32_t lastErr = 0;
    if (now - lastErr > 2000) { Serial.println(F("[DI] I2C read failed")); lastErr = now; }
    return;
  }

  for (uint8_t i = 0; i < 8; i++) {
    bool rawBit    = (logical   >> i) & 1;
    bool lastBit   = (diLastRaw >> i) & 1;
    bool stableBit = (diStable  >> i) & 1;

    if (rawBit != lastBit) { diStableCnt[i] = 0; continue; }
    if (rawBit == stableBit) continue;

    if (++diStableCnt[i] >= DI_DEBOUNCE_SAMPLES) {
      diStableCnt[i] = 0;
      if (rawBit) { diStable |= (1 << i); io.diCount[i]++; }
      else        { diStable &= ~(1 << i); }
      io.di[i] = rawBit;
      if (!jsonMode)
        Serial.printf("[DI] DI%u -> %s  (count %lu)\n", i + 1, rawBit ? "ON" : "OFF",
                      (unsigned long)io.diCount[i]);
    }
  }
  diLastRaw = logical;
}

// ----------------------------------------------------------------------------
//  Analog inputs
// ----------------------------------------------------------------------------
static void serviceAnalogInputs() {
  static uint32_t last = 0;
  uint32_t now = millis();
  if ((now - last) < AI_SAMPLE_MS) return;
  last = now;
  IoLock l;                                  // ~4 ms for 8 x 16 conversions

  for (uint8_t ch = 0; ch < 8; ch++) {
    const AiUserCfg c = aiCfgGet(ch);              // enable / min / max from the Analog tab
    AiReading& r = io.ai[ch];

    if (!c.en) { r = { 0, 0, 0, 0, 0, AI_OFF }; continue; }

    uint16_t sample = adc.readAvg(ch, AI_OVERSAMPLE);
    aiFiltered[ch] = aiFirst ? sample
                             : aiFiltered[ch] + AI_FILTER_ALPHA * (sample - aiFiltered[ch]);

    r.raw    = (uint16_t)(aiFiltered[ch] + 0.5f);
    r.volts  = aiFiltered[ch] * ADC_VREF / ADC_FULL_SCALE;
    r.mA     = r.volts / AI_SHUNT_OHMS * 1000.0f;

    // 4 mA -> count 0 -> min,  20 mA -> count 100 -> max  (straight line, kept in range)
    float t = constrain((r.mA - 4.0f) / 16.0f, 0.0f, 1.0f);
    r.count = t * 100.0f;
    r.value = c.min + t * (c.max - c.min);

    r.status = AI_OK;
    if (r.mA < AI_OPEN_MA)     r.status = AI_OPEN;   // no sensor / wire break
    if (sample >= AI_SAT_RAW)  r.status = AI_OVER;   // above ~20 mA
  }
  aiFirst = false;
}

// ----------------------------------------------------------------------------
//  Reporting
// ----------------------------------------------------------------------------
static void printTable(const IoSnapshot& io) {   // a copy, printed without holding the lock
  Serial.println();
  Serial.printf("=== Mach-Logic-Pro I/O | up %lu s", (unsigned long)(io.uptimeMs / 1000));
  if (io.rtcOk) Serial.printf(" | %s", io.timestamp);
  Serial.println(F(" ==="));

  Serial.println(F("CH   RAW    VOLT     mA    COUNT      VALUE  STATUS"));
  for (uint8_t i = 0; i < 8; i++) {
    const AiReading& r = io.ai[i];
    Serial.printf("AI%u  %4u  %6.3f  %6.2f  %6.2f  %9.2f  %s\n",
                  i + 1, r.raw, r.volts, r.mA, r.count, r.value, aiStatusStr(r.status));
  }

  Serial.print(F("DI   : "));
  for (uint8_t i = 0; i < 8; i++) Serial.printf("%u:%s ", i + 1, io.di[i] ? "ON " : "off");
  Serial.println(io.diOk ? "" : "  [EXPANDER NOT FOUND]");

  Serial.print(F("CNT  : "));
  for (uint8_t i = 0; i < 8; i++) Serial.printf("%u:%-4lu ", i + 1, (unsigned long)io.diCount[i]);
  Serial.println();

  Serial.print(F("DO   : "));
  for (uint8_t i = 0; i < 8; i++) Serial.printf("%u:%s ", i + 1, io.doState[i] ? "ON " : "off");
  Serial.println(io.doOk ? "" : "  [DISABLED]");
}

// Append formatted text to buf at offset o (never overruns)
static void jadd(char* buf, size_t len, size_t& o, const char* fmt, ...) {
  if (o >= len) return;
  va_list ap;
  va_start(ap, fmt);
  int w = vsnprintf(buf + o, len - o, fmt, ap);
  va_end(ap);
  if (w > 0) o = (o + w < len) ? o + w : len - 1;
}

// Shared by the serial "json" report and the MQTT telemetry message.
// Telemetry payload - FIXED format agreed with the back-end database. Key order
// matters to the parser: do not reorder, rename or add keys without agreement.
//   {"location":"Pune","name":"sozo","deviceID":"98c377a1678c","type":"Ficus-GW",
//    "timestamp":1796730038,"ip":"192.168.1.43","mac":"98:c3:77:a1:67:8c",
//    "imei":"","simnumber":"","sigQ":"","modbus":[{"id":1,"40100":230.12,...},...],
//    "AI1":12.00,...,"AI8":0.00,"DI1":0,...,"DI8":0,"DO1":0,...,"DO8":0}
// Only what is being read is sent (config.h PAYLOAD_SKIP_*, all on by default):
//   AIn only with a sensor connected, DIn / DOn only when ON (1). A missing key
//   means: no sensor / OFF. Modbus: all configured addresses (value / null /
//   "COM-ERROR"), key left out when none configured. Example with AI1, AI3, AI6
//   and DO1 active and no Modbus configured:
//   {...,"sigQ":"","AI1":11.13,"AI3":53.13,"AI6":93.13,"DO1":1}
// AIn = count 0..100 (4..20 mA; min/max on the Analog tab only change the web
// page value). DIn / DOn = 0 or 1. timestamp = Unix seconds, UTC,
// from the RTC (0 = time not set yet). imei / simnumber are read from the modem
// in GSM mode, "" otherwise. sigQ is a placeholder. modbus = the addresses set
// on the web page's Modbus tab, keyed by address, null when not read.
size_t buildTelemetryJson(char* buf, size_t len, uint32_t seq) {
  (void)seq;                                         // msgCounter not in this format
  const IoSnapshot io = ioCopy();                    // runs in the loop and web server tasks
  size_t o = 0;
  jadd(buf, len, o,
       "{\"location\":\"%s\",\"name\":\"%s\",\"deviceID\":\"%s\",\"type\":\"%s\","
       "\"timestamp\":%lu,\"ip\":\"%s\",\"mac\":\"%s\",\"imei\":\"%s\",\"simnumber\":\"%s\","
       "\"sigQ\":\"\"",
       uplinkLocation(), uplinkDeviceName(), uplinkDeviceId(), uplinkDeviceType(),
       (unsigned long)rtcReadEpoch(), uplinkIp().c_str(), uplinkMac(),
       uplinkImei(), uplinkSimId());
  // modbus: [{"id":10,"2008":231.5,"2026":null,"2042":"COM-ERROR"}] - one object
  // per slave ID, every address configured on the Modbus page: value, null (device
  // answered, register has no value) or "COM-ERROR" (could not be read). Left out
  // only when no Modbus is configured.
  if (o < len) {
    size_t start = o;
    jadd(buf, len, o, ",\"modbus\":");
    if (o < len) o += modbusJson(buf + o, len - o);
    if (o >= len) o = len - 1;
    if (!strcmp(buf + start, ",\"modbus\":[]")) { o = start; buf[o] = 0; }
  }
  // Leave out what is not being read (config.h PAYLOAD_SKIP_*): an AI with no
  // sensor, a DI / DO that is OFF. The back-end treats a missing key as such.
  for (uint8_t i = 0; i < 8; i++) {
    bool noSensor = io.ai[i].status == AI_OPEN || io.ai[i].status == AI_OFF;
    if (PAYLOAD_SKIP_OPEN_AI && noSensor) continue;
    jadd(buf, len, o, ",\"AI%u\":%.2f", i + 1, io.ai[i].value);   // sensor value, min..max
  }
  for (uint8_t i = 0; i < 8; i++) {
    if (PAYLOAD_SKIP_OFF_DI && !io.di[i]) continue;
    jadd(buf, len, o, ",\"DI%u\":%u", i + 1, io.di[i] ? 1 : 0);
  }
  for (uint8_t i = 0; i < 8; i++) {
    if (PAYLOAD_SKIP_OFF_DO && !io.doState[i]) continue;
    jadd(buf, len, o, ",\"DO%u\":%u", i + 1, io.doState[i] ? 1 : 0);
  }
  jadd(buf, len, o, "}");
  return o;
}

// Analog channels for the web pages (Status + Analog tab), all 8 channels:
//   [{"en":1,"mA":12.00,"count":50.00,"value":10.00,"min":-50,"max":70,"status":"OK"},...]
// count = 0..100 (4..20 mA), value = sensor reading between min and max (what MQTT sends).
size_t buildAiScaledJson(char* buf, size_t len) {
  const IoSnapshot io = ioCopy();
  size_t o = 0;
  jadd(buf, len, o, "[");
  for (uint8_t i = 0; i < 8; i++) {
    const AiUserCfg c = aiCfgGet(i);
    const AiReading& r = io.ai[i];
    jadd(buf, len, o, "%s{\"en\":%u,\"mA\":%.2f,\"count\":%.2f,\"value\":%.2f,\"min\":%g,\"max\":%g,\"status\":\"%s\"}",
         i ? "," : "", c.en ? 1 : 0, r.mA, r.count, r.value, (double)c.min, (double)c.max, aiStatusStr(r.status));
  }
  jadd(buf, len, o, "]");
  return o;
}

static void printJson() {
  static char buf[TELEMETRY_MAX];
  buildTelemetryJson(buf, sizeof(buf), 0);
  Serial.println(buf);
}

static void serviceReport() {
  static uint32_t last = 0;
  uint32_t now = millis();
  if ((now - last) < printMs) return;
  last = now;

  IoSnapshot snap;
  {
    IoLock l;
    io.uptimeMs = now;
    io.timestamp[0] = '\0';
    if (io.rtcOk && !rtcRead(io.timestamp)) io.timestamp[0] = '\0';
    snap = io;
  }
  if (jsonMode) printJson(); else printTable(snap);
}

// ----------------------------------------------------------------------------
//  Serial command line
// ----------------------------------------------------------------------------
static void printHelp() {
  Serial.println(F(
    "Commands:\n"
    "  table                 human-readable report\n"
    "  json                  one JSON line per report (for logging / part 2)\n"
    "  rate <ms>             report period (100..60000)\n"
    "  do <1-8> <0|1>        switch a relay\n"
    "  doall <0|1>           switch all relays\n"
    "  cmd <frame>           run a cloud relay command locally, e.g. cmd 01 05 00 12 FF 00 2C 3F\n"
    "  cmd {json}            same, with the full MQTT message, e.g. cmd {\"cmd\":\"01 05 00 12 FF 00 2C 3F\",\"mid\":7}\n"
    "  crc <hex>             append the Modbus CRC, e.g. crc 01 05 00 12 FF 00\n"
    "  reset                 clear DI pulse counters\n"
    "  scan                  I2C bus scan\n"
    "  time                  read RTC\n"
    "  settime YYYY-MM-DD HH:MM:SS   set RTC in UTC (IST - 5:30)\n"
    "  mode                  show link mode\n"
    "  mode <eth|wifi|gsm>   set link mode (same as BOOT button, restarts)\n"
    "  mqtt                  show link / MQTT status\n"
    "  at <command>          send an AT command to the GSM modem (GSM mode)\n"
    "  gsmprobe              find the modem's UART wiring and speed (GSM mode)\n"
    "  gsmraw <0|1>          print every line the GSM modem sends ([RAW] ...)\n"
    "  mb                    Modbus settings, readings and errors\n"
    "  mbread <id> <reg> <n> read n registers, e.g. mbread 1 40100 4 (shows all formats)\n"
    "  settings              show stored settings (passwords hidden)\n"
    "  ai                    analog channel settings (enable, min, max - set on the Analog tab)\n"
    "  factory               erase stored settings -> secrets.h defaults, restart"));
}

static void handleCommand(char* line) {
  int a, b, Y, M, D, h, m, s;
  if (!strcmp(line, "help") || !strcmp(line, "?")) printHelp();
  else if (!strcmp(line, "table")) { jsonMode = false; Serial.println(F("OK table mode")); }
  else if (!strcmp(line, "json"))  { jsonMode = true;  Serial.println(F("OK json mode")); }
  else if (sscanf(line, "rate %d", &a) == 1 && a >= 100 && a <= 60000) {
    printMs = a; Serial.printf("OK rate %d ms\n", a);
  }
  else if (sscanf(line, "do %d %d", &a, &b) == 2 && a >= 1 && a <= 8) {
    Serial.println(setDO(a - 1, b != 0) ? "OK" : "ERR (DO expander not available)");
  }
  else if (sscanf(line, "doall %d", &a) == 1) { setAllDO(a != 0); Serial.println(F("OK")); }
  else if (sscanf(line, "gsmraw %d", &a) == 1) uplinkGsmRaw(a != 0);
  else if (!strncmp(line, "cmd ", 4)) {
    const char* arg = line + 4;
    while (*arg == ' ') arg++;
    if (*arg == '{') doCmdReceive(arg, strlen(arg));
    else {
      static uint32_t serialMid = 0;
      char js[200];
      int n = snprintf(js, sizeof(js), "{\"cmd\":\"%s\",\"mid\":\"serial-%lu\"}", arg, (unsigned long)++serialMid);
      doCmdReceive(js, n);
    }
  }
  else if (!strncmp(line, "crc ", 4)) {
    uint8_t f[32];
    size_t n = hexToBytes(line + 4, f, sizeof(f) - 2);
    if (n < 2) Serial.println(F("ERR give hex bytes, e.g. crc 01 05 00 12 FF 00"));
    else {
      uint16_t c = modbusCrc16(f, n);
      f[n] = c & 0xFF; f[n + 1] = c >> 8;
      char hex[100];
      bytesToHex(f, n + 2, hex, sizeof(hex));
      Serial.printf("%s\n", hex);
    }
  }
  else if (!strcmp(line, "reset")) { { IoLock l; memset(io.diCount, 0, sizeof(io.diCount)); } Serial.println(F("OK counters cleared")); }
  else if (!strcmp(line, "scan"))  i2cScan();
  else if (!strcmp(line, "time")) {
    char t[20];
    if (rtcRead(t)) Serial.println(t); else Serial.println(F("ERR RTC not found"));
  }
  else if (sscanf(line, "settime %d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &m, &s) == 6) {
    if (rtcSet(Y, M, D, h, m, s)) { { IoLock l; io.rtcOk = true; } Serial.println(F("OK time set")); }
    else Serial.println(F("ERR bad value or RTC not found"));
  }
  else if (!strcmp(line, "mqtt")) uplinkPrintStatus();
  else if (!strncmp(line, "at ", 3)) uplinkModemCmd(line + 3);
  else if (!strcmp(line, "gsmprobe")) uplinkGsmProbe();
  else if (!strcmp(line, "mb")) modbusPrint();
  else if (!strcmp(line, "settings")) { settingsPrint(); Serial.printf("access point: %s\n", webconfigSsid()); }
  else if (!strcmp(line, "ai")) aiCfgPrint();
  else if (!strcmp(line, "factory")) {
    settingsFactoryReset();
    modbusConfigReset();                           // Modbus tab back to config.h defaults
    aiCfgReset();                                  // Analog tab back to config.h defaults
    doStateClear();                                // relays start OFF after the restart
    Serial.println(F("settings reset to secrets.h defaults - restarting"));
    Serial.flush(); delay(200); ESP.restart();
  }
  else if (sscanf(line, "mbread %d %d %d", &a, &b, &Y) == 3) modbusReadRaw(a, b, Y);
  else if (!strcmp(line, "mode")) Serial.printf("link mode = %s\n", linkModeName(modeSelectGet()));
  else if (!strncmp(line, "mode ", 5)) {
    for (char* c = line + 5; *c; c++) *c = (char)tolower((unsigned char)*c);
    LinkMode lm;
    if (linkModeFromString(line + 5, lm)) modeSelectSet(lm);
    else Serial.println(F("ERR use: mode eth | mode wifi | mode gsm"));
  }
  else if (line[0]) Serial.println(F("ERR unknown command, type 'help'"));
}

static void serviceSerial() {
  static char buf[256];
  static uint16_t len = 0;
  static bool inFirstWord = true;          // only the command word is lowercased,
  while (Serial.available()) {             // arguments (AT commands, APN) keep case
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { buf[len] = 0; handleCommand(buf); len = 0; inFirstWord = true; continue; }
    if (c == ' ') inFirstWord = false;
    if (len < sizeof(buf) - 1) buf[len++] = inFirstWord ? (char)tolower((unsigned char)c) : c;
  }
}

// ----------------------------------------------------------------------------
//  Link mode change (TEST BUILD: LED1/LED2 now show the link mode, see
//  mode_select.h). Stage 2 will restart networking on the new link here.
// ----------------------------------------------------------------------------
static void onLinkModeChanged(LinkMode m) {
  // Simplest clean switch: the mode is already saved, so restart and let
  // uplinkBegin() start only the newly selected link.
  Serial.printf("[MODE] switching to %s - restarting...\n", linkModeName(m));
  Serial.flush();
  delay(200);
  ESP.restart();
}

// ----------------------------------------------------------------------------
//  Setup
// ----------------------------------------------------------------------------
static void setupExpanders() {
  diExp.begin(Wire, DI_EXP_ADDR);
  doExp.begin(Wire, DO_EXP_ADDR);

  bool diFound = diExp.present();
  bool doFound = doExp.present();

  // Both chips strapped to the same (undefined) address -> only one address answers.
  if (diFound != doFound) {
    expanderConflict = true;
    Serial.println(F("!! Only ONE TCA6408A address answers (0x20/0x21)."));
    Serial.println(F("!! Both expanders probably share an address (ADDR on 10k/10k divider)."));
    Serial.println(F("!! Fix: U13 remove R178 (DI=0x20), U14 remove R212 (DO=0x21)."));
    Serial.println(F("!! Relays DISABLED for safety. DI read is attempted but may be invalid."));
    // read DI from whichever address responded, never drive outputs
    diExp.begin(Wire, diFound ? DI_EXP_ADDR : DO_EXP_ADDR);
    diFound = true;
    doFound = false;
  }

  // ---- DI expander: all inputs, no inversion ----
  if (diFound) {
    bool ok = diExp.writeReg(TCA6408::POLARITY, 0x00) && diExp.setDirection(0xFF);
    uint8_t initial = 0;
    ok = ok && readDiLogical(initial);           // also clears pending INT
    io.diOk = ok;
    // Seed debounce state so inputs already ON at boot are not counted as pulses
    diStable = diLastRaw = initial;
    for (uint8_t i = 0; i < 8; i++) io.di[i] = (initial >> i) & 1;
  }
  Serial.printf("[DI] TCA6408A @0x%02X : %s\n", diExp.address(), io.diOk ? "OK" : "NOT FOUND");

  // ---- DO expander: outputs (write output reg BEFORE direction, so no glitch) ----
  // Relays start in the state saved before the power cut, or all OFF
  // (DO_RESTORE_AT_BOOT 0, nothing saved yet, or "factory").
  uint8_t start = DO_RESTORE_AT_BOOT ? doStateLoad() : 0x00;
  if (doFound) {
    uint8_t img = 0x00;
    for (uint8_t i = 0; i < 8; i++) if ((start >> i) & 1) img |= (1 << DO_BIT[i]);
    bool ok = doExp.writeOutputs(img) && doExp.writeReg(TCA6408::POLARITY, 0x00)
              && doExp.setDirection(0x00);
    io.doOk = ok;
    doShadow = ok ? img : 0x00;
    for (uint8_t i = 0; i < 8; i++) io.doState[i] = ok && ((start >> i) & 1);
    doSaved = ok ? start : 0x00;
  }
  if (io.doOk) {
    Serial.printf("[DO] TCA6408A @0x%02X : OK, relays ", DO_EXP_ADDR);
    if (!start) Serial.println(F("all OFF"));
    else {
      Serial.print(F("restored ON:"));
      for (uint8_t i = 0; i < 8; i++) if ((start >> i) & 1) Serial.printf(" DO%u", i + 1);
      Serial.println();
    }
  } else {
    Serial.printf("[DO] TCA6408A @0x%02X : %s\n", DO_EXP_ADDR, expanderConflict ? "DISABLED" : "NOT FOUND");
  }

  pinMode(PIN_DI_INT, INPUT_PULLUP);              // R177 already pulls up
  attachInterrupt(digitalPinToInterrupt(PIN_DI_INT), onDiInt, FALLING);
}

static void setupAdc() {
  adcSPI.begin(PIN_ADC_CLK, PIN_ADC_MISO, PIN_ADC_MOSI, PIN_ADC_CS);
  adc.begin(adcSPI, PIN_ADC_CS, ADC_SPI_HZ);

  // Sanity: a missing/unsoldered MCP3208 usually reads all-0 or all-4095
  uint8_t zeros = 0, full = 0;
  for (uint8_t ch = 0; ch < 8; ch++) {
    uint16_t v = adc.read(ch);
    if (v == 0) zeros++;
    if (v == 4095) full++;
  }
  io.adcOk = !(full == 8);
  Serial.printf("[AI] MCP3208 on SPI CLK%u MISO%u MOSI%u CS%u : %s\n",
                PIN_ADC_CLK, PIN_ADC_MISO, PIN_ADC_MOSI, PIN_ADC_CS,
                full == 8 ? "SUSPECT (all 4095 - check MISO/CS)"
                : zeros == 8 ? "OK (all channels 0 - no loops connected?)" : "OK");
}

// ----------------------------------------------------------------------------
//  FreeRTOS tasks
// ----------------------------------------------------------------------------
#define IO_TASK_PRIO      4
#define MODBUS_TASK_PRIO  3
#define TASK_STACK        4096

// I/O: digital inputs, analog inputs, BOOT button + LEDs.
// Wakes every 1 ms; the services keep their own timing (DI 5 ms, AI 100 ms).
static void ioTask(void*) {
  for (;;) {
    bool intHit = false;
    if (diIntFlag) { diIntFlag = false; intHit = true; }
    serviceDigitalInputs(intHit);
    serviceAnalogInputs();
    modeSelectService();                   // BOOT button + mode LEDs
    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

// Modbus RTU polling: one request at a time, steps every 1 ms
static void modbusTask(void*) {
  for (;;) {
    modbusService();
    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

void setup() {
  ioMtx = xSemaphoreCreateRecursiveMutex();  // before anything touches I2C or io
  Serial.begin(SERIAL_BAUD);
  delay(300);
  Serial.println(F("\n\n=== Mach-Logic-Pro 1.0 | I/O + MQTT uplink | stage 2 dev ==="));

  pinMode(PIN_LED1, OUTPUT);
  pinMode(PIN_LED2, OUTPUT);
  digitalWrite(PIN_LED1, LOW);
  digitalWrite(PIN_LED2, LOW);

  settingsLoad();                          // site settings from flash (or secrets.h defaults)
  aiCfgLoad();                             // Analog tab: enable / min / max per channel

  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, I2C_FREQ_HZ);
  i2cScan();

  setupExpanders();                        // relays: saved state (or OFF)
  setupAdc();

  io.rtcOk = i2cPresent(RTC_ADDR) && rtcRead(io.timestamp);
  Serial.printf("[RTC] DS3231 : %s %s\n", io.rtcOk ? "OK" : "not found", io.rtcOk ? io.timestamp : "");

  modeSelectBegin(onLinkModeChanged);
  modbusBegin();                           // before the web server: it serves the Modbus tab

  DoCmdHw cmdHw = {};                      // relay commands from the cloud (do_cmd.cpp)
  cmdHw.writeDo    = writeDoMask;
  cmdHw.readDo     = readDoStates;
  cmdHw.nowUnix    = rtcReadEpoch;
  cmdHw.publishAck = uplinkPublishAck;
  doCmdBegin(cmdHw);
  webconfigBegin(modeSelectGet());         // configuration access point + web server task
  uplinkBegin(modeSelectGet());

  serviceDigitalInputs(true);

  xTaskCreatePinnedToCore(ioTask,     "io",     TASK_STACK, nullptr, IO_TASK_PRIO,     nullptr, 1);
  xTaskCreatePinnedToCore(modbusTask, "modbus", TASK_STACK, nullptr, MODBUS_TASK_PRIO, nullptr, 1);
  Serial.println(F("[RTOS] tasks: io (prio 4), modbus (prio 3), loop (prio 1), web server (prio 2)"));
  Serial.println(F("Type 'help' for commands.\n"));
}

// ----------------------------------------------------------------------------
//  Loop = the network / console task (I/O and Modbus run in their own tasks)
// ----------------------------------------------------------------------------
void loop() {
  serviceReport();                         // serial table / json
  serviceSerial();                         // serial commands
  uplinkService();                         // MQTT telemetry, GSM bring-up
  doCmdService();                          // relay commands from the cloud -> ACK
  serviceDoSave();                         // relay states -> flash (kept over a power cut)
  serviceTimeSync();                       // NTP -> RTC (UTC)
  webconfigService();                      // captive-portal DNS, restart after Save
  delay(2);                                // let lower-priority work run
}