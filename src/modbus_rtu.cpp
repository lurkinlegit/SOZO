#include "modbus_rtu.h"
#include <Preferences.h>
#include <math.h>
#include "board_pins.h"
#include "config.h"
#include "fault.h"
#include "settings.h"
#include "uplink.h"                              // TELEMETRY_MAX

// =============================================================================
//  Configurable Modbus RTU master - see modbus_rtu.h for the overview.
// =============================================================================

#define MBCFG_VERSION  1
#define MBCFG_NS       "mbcfg"

static HardwareSerial& mb = Serial2;            // UART2 (UART1 is the GSM modem)
MbConfig gMb;

// One "point" = one address of one group, flattened for the poller
struct MbPoint {
  uint8_t  g, k;          // group index, address index in the group
  uint8_t  fc;            // function code 1 / 2 / 3 / 4
  uint8_t  qty;           // coils/discrete: 1 bit; 16-bit: 1 register; 32-bit: 2 registers
  uint16_t wire;          // address sent on the wire
};
static MbPoint  pts[MB_MAX_POINTS];
static uint8_t  ptCount = 0;
static double   values[MB_MAX_POINTS];
static uint8_t  lastErr[MB_MAX_POINTS];         // 0 ok, 1 timeout, 2 CRC/frame, 3 exception, 4 not a number, 5 not read yet
static uint32_t okCount = 0, errCount = 0;

// ---- poller state machine
enum MbState : uint8_t { ST_IDLE, ST_WAIT, ST_GAP };
static MbState  state = ST_IDLE;
static uint8_t  idx = 0;
static uint32_t tStart = 0, tCycle = 0;
static uint8_t  rx[48];
static uint8_t  rxLen = 0;
static bool     portOpen = false;

static const char* ERR_NAME[] = { "ok", "timeout", "bad reply", "exception", "not a number", "not read yet" };

// ---- FreeRTOS: the poller runs in the Modbus task, the web page (Test read,
// Save) in the web server task, "mb" / "mbread" and the MQTT payload in loop().
// Everything that touches the port, the config or the values holds mbMtx.
static SemaphoreHandle_t mbMtx = nullptr;
struct MbLock {
  bool ok;
  explicit MbLock(TickType_t wait = portMAX_DELAY) {
    if (!mbMtx) mbMtx = xSemaphoreCreateRecursiveMutex();     // first user creates it (setup)
    ok = xSemaphoreTakeRecursive(mbMtx, wait) == pdTRUE;
  }
  ~MbLock() { if (ok) xSemaphoreGiveRecursive(mbMtx); }
};
// Last "modbus" JSON, used while a Test read holds the port (up to 15 s)
static char     jsonCache[TELEMETRY_MAX / 2] = "[]";
#define MB_TEST_MAX_MS  15000                   // Test read gives up after 15 s

// ----------------------------------------------------------------------------
//  Low level
// ----------------------------------------------------------------------------
// Modbus CRC-16 (poly 0xA001, init 0xFFFF), sent low byte first
static uint16_t crc16(const uint8_t* d, uint8_t n) {
  uint16_t c = 0xFFFF;
  for (uint8_t i = 0; i < n; i++) {
    c ^= d[i];
    for (uint8_t b = 0; b < 8; b++) c = (c & 1) ? (c >> 1) ^ 0xA001 : c >> 1;
  }
  return c;
}

static uint8_t fcFor(uint8_t regType) {
  switch (regType) {
    case MB_COIL:     return 0x01;
    case MB_DISCRETE: return 0x02;
    case MB_INPUT:    return 0x04;
    default:          return 0x03;               // holding
  }
}
static bool isBits(uint8_t regType)  { return regType == MB_COIL || regType == MB_DISCRETE; }
static bool is32(uint8_t dataType)   { return dataType == MB_INT32 || dataType == MB_UINT32 || dataType == MB_FLOAT32; }

// Bytes expected in a normal reply: id fc bytecount data... crc crc
static uint8_t replyLen(uint8_t fc, uint8_t qty) {
  return (fc <= 2) ? 5 + (qty + 7) / 8 : 5 + 2 * qty;
}

static uint32_t serialConfig(uint8_t bits, char parity, uint8_t stop) {
  if (bits == 7) {
    if (parity == 'E') return stop == 2 ? SERIAL_7E2 : SERIAL_7E1;
    if (parity == 'O') return stop == 2 ? SERIAL_7O2 : SERIAL_7O1;
    return stop == 2 ? SERIAL_7N2 : SERIAL_7N1;
  }
  if (parity == 'E') return stop == 2 ? SERIAL_8E2 : SERIAL_8E1;
  if (parity == 'O') return stop == 2 ? SERIAL_8O2 : SERIAL_8O1;
  return stop == 2 ? SERIAL_8N2 : SERIAL_8N1;
}

static void openPort(const MbConfig& c) {
  if (portOpen) mb.end();
  mb.begin(c.baud, serialConfig(c.dataBits, c.parity, c.stopBits), PIN_RS485_RX, PIN_RS485_TX);
  portOpen = true;
}

// Silence between frames: >= 3.5 characters (11 bits each), at least 2 ms
static uint32_t gapMs(uint32_t baud) { uint32_t g = 38500UL / baud + 1; return g < 2 ? 2 : g; }

static void sendRequest(uint8_t id, uint8_t fc, uint16_t addr, uint16_t qty) {
  uint8_t f[8] = { id, fc, (uint8_t)(addr >> 8), (uint8_t)addr,
                   (uint8_t)(qty >> 8), (uint8_t)qty, 0, 0 };
  uint16_t c = crc16(f, 6);
  f[6] = c & 0xFF; f[7] = c >> 8;
  while (mb.available()) mb.read();              // drop stale bytes
  digitalWrite(PIN_RS485_DE, HIGH);
  mb.write(f, 8);
  mb.flush();                                    // wait until the last bit has left
  digitalWrite(PIN_RS485_DE, LOW);
  while (mb.available()) mb.read();              // drop our own echo, if RE is not tied to DE
}

// Look at what has arrived. Returns -1 = keep waiting, 0 = good reply, else error code.
static int checkReply(const uint8_t* r, uint8_t n, uint8_t id, uint8_t fc, uint8_t qty) {
  if (n >= 5 && r[1] == (fc | 0x80)) return 3;                  // exception
  uint8_t need = replyLen(fc, qty);
  if (n < need) return -1;
  uint16_t c = crc16(r, need - 2);
  if (r[0] != id || r[1] != fc || r[2] != need - 5 ||
      r[need - 2] != (c & 0xFF) || r[need - 1] != (c >> 8)) return 2;
  return 0;
}

// Reply data -> value, using the group's type, word order and multiplier.
// Returns false when the result is not a usable number (NaN / infinity).
static bool decode(const MbGroup& g, const uint8_t* d, double& out) {
  double v;
  if (isBits(g.regType)) {
    v = d[0] & 1;
  } else if (!is32(g.dataType)) {
    uint16_t w = ((uint16_t)d[0] << 8) | d[1];
    v = (g.dataType == MB_INT16) ? (double)(int16_t)w : (double)w;
  } else {
    uint8_t A, B, C, D;                                         // A = most significant byte
    switch (g.wordOrder) {
      case MB_CDAB: A = d[2]; B = d[3]; C = d[0]; D = d[1]; break;   // low word first
      case MB_BADC: A = d[1]; B = d[0]; C = d[3]; D = d[2]; break;
      case MB_DCBA: A = d[3]; B = d[2]; C = d[1]; D = d[0]; break;
      default:      A = d[0]; B = d[1]; C = d[2]; D = d[3]; break;   // ABCD
    }
    uint32_t u = ((uint32_t)A << 24) | ((uint32_t)B << 16) | ((uint32_t)C << 8) | D;
    if (g.dataType == MB_FLOAT32) { float f; memcpy(&f, &u, 4); v = f; }
    else if (g.dataType == MB_INT32) v = (double)(int32_t)u;
    else v = (double)u;
  }
  if (isBits(g.regType)) { out = v; return true; }               // 0/1: no multiplier
  v *= g.mf;
  if (isnan(v) || isinf(v)) return false;
  out = v;
  return true;
}

// Number for JSON: integers without decimals, others with up to 3 decimals
static void fmtNum(char* s, size_t n, double v) {
  if (fabs(v) < 1e15 && v == (double)(long long)v) { snprintf(s, n, "%lld", (long long)v); return; }
  snprintf(s, n, "%.3f", v);
  char* e = s + strlen(s) - 1;                                  // trim trailing zeros
  while (e > s && *e == '0') *e-- = 0;
  if (*e == '.') *e = 0;
}

// ----------------------------------------------------------------------------
//  Addresses
// ----------------------------------------------------------------------------
// Typed address -> address on the wire.
// PLC numbering (isPlc = 1): 40100 -> 99, 400100 -> 99, and short numbers are
// 1-based (2008 -> 2007). The prefix digit must match the register type
// (4xxxx holding, 3xxxx input, 1xxxx discrete). Raw (isPlc = 0): sent as typed.
bool modbusWireAddr(const MbGroup& g, uint32_t typed, uint16_t& wire) {
  if (!g.isPlc) {
    if (typed > 65535) return false;
    wire = (uint16_t)typed;
    return true;
  }
  uint32_t a = typed, p = g.regType;
  if (p > 0 && a > p * 100000UL && a <= p * 100000UL + 65536UL) a -= p * 100000UL;   // 6-digit
  else if (p > 0 && a > p * 10000UL && a <= p * 10000UL + 9999UL) a -= p * 10000UL;  // 5-digit
  if (a < 1 || a > 65536) return false;
  wire = (uint16_t)(a - 1);
  return true;
}

// "2008, 2026, 2129-2133" -> list. Spaces, commas, semicolons or new lines separate.
bool modbusParseAddrList(const char* text, uint32_t* out, uint8_t max, uint8_t& n) {
  n = 0;
  const char* p = text;
  while (*p) {
    while (*p == ' ' || *p == ',' || *p == ';' || *p == '\n' || *p == '\r' || *p == '\t') p++;
    if (!*p) break;
    if (!isdigit((unsigned char)*p)) return false;
    uint32_t a = strtoul(p, (char**)&p, 10);
    uint32_t b = a;
    while (*p == ' ') p++;
    if (*p == '-') {
      p++;
      while (*p == ' ') p++;
      if (!isdigit((unsigned char)*p)) return false;
      b = strtoul(p, (char**)&p, 10);
      if (b < a || b - a > MB_MAX_ADDR) return false;
    }
    for (uint32_t v = a; v <= b; v++) {
      if (n >= max) return false;
      out[n++] = v;
    }
  }
  return n > 0;
}

// ----------------------------------------------------------------------------
//  Configuration
// ----------------------------------------------------------------------------
static void defaults(MbConfig& c) {
  memset(&c, 0, sizeof(c));
  c.version   = MBCFG_VERSION;
  c.baud      = gSet.mbBaud ? gSet.mbBaud : MB_BAUD;   // value from the old settings page, if any
  c.dataBits  = 8;
  c.parity    = 'N';
  c.stopBits  = 1;
  c.pollMs    = MB_POLL_MS;
  c.timeoutMs = MB_TIMEOUT_MS;
  static const uint32_t def[] = MB_DEFAULT_ADDRS;
  c.groupCount = 1;
  MbGroup& g = c.g[0];
  g.id        = gSet.mbId ? gSet.mbId : MB_SLAVE_ID;
  g.regType   = MB_DEFAULT_REG_TYPE;
  g.dataType  = MB_DEFAULT_DATA_TYPE;
  g.wordOrder = MB_DEFAULT_WORD_ORDER;
  g.isPlc     = 1;
  g.mf        = 1.0f;
  g.count     = sizeof(def) / sizeof(def[0]);
  for (uint8_t i = 0; i < g.count; i++) g.addr[i] = def[i];
}

const char* modbusCheck(const MbConfig& c) {
  static char msg[96];
  if (c.baud < 1200 || c.baud > 115200)           return "Baud rate must be 1200 to 115200";
  if (c.dataBits != 7 && c.dataBits != 8)         return "Data bits must be 7 or 8";
  if (c.parity != 'N' && c.parity != 'E' && c.parity != 'O') return "Parity must be None, Even or Odd";
  if (c.stopBits != 1 && c.stopBits != 2)         return "Stop bits must be 1 or 2";
  if (c.pollMs < 200 || c.pollMs > 60000)         return "Poll interval must be 0.2 to 60 s";
  if (c.timeoutMs < 50 || c.timeoutMs > 2000)     return "Reply timeout must be 50 to 2000 ms";
  if (c.groupCount > MB_MAX_GROUPS)               return "Too many register groups";
  uint16_t total = 0;
  for (uint8_t i = 0; i < c.groupCount; i++) {
    const MbGroup& g = c.g[i];
    if (g.id < 1 || g.id > 247) { snprintf(msg, sizeof(msg), "Group %u: slave ID must be 1 to 247", i + 1); return msg; }
    if (g.regType != MB_COIL && g.regType != MB_DISCRETE && g.regType != MB_INPUT && g.regType != MB_HOLDING)
      { snprintf(msg, sizeof(msg), "Group %u: unknown register type", i + 1); return msg; }
    if (g.dataType > MB_FLOAT32 || g.wordOrder > MB_DCBA)
      { snprintf(msg, sizeof(msg), "Group %u: unknown data type or word order", i + 1); return msg; }
    if (!(g.mf == g.mf) || g.mf == 0 || isinf(g.mf))
      { snprintf(msg, sizeof(msg), "Group %u: multiplier must be a number other than 0", i + 1); return msg; }
    if (g.count < 1 || g.count > MB_MAX_ADDR)
      { snprintf(msg, sizeof(msg), "Group %u: enter 1 to %u addresses", i + 1, MB_MAX_ADDR); return msg; }
    total += g.count;
    for (uint8_t k = 0; k < g.count; k++) {
      uint16_t w;
      if (!modbusWireAddr(g, g.addr[k], w) || (!isBits(g.regType) && is32(g.dataType) && w == 65535)) {
        snprintf(msg, sizeof(msg), "Group %u: address %lu is not valid for this register type", i + 1,
                 (unsigned long)g.addr[k]);
        return msg;
      }
      // the address is the key in the MQTT object of this slave: it must be unique there
      for (uint8_t j = 0; j <= i; j++) {
        const MbGroup& h = c.g[j];
        if (h.id != g.id) continue;
        for (uint8_t m = 0; m < (j == i ? k : h.count); m++)
          if (h.addr[m] == g.addr[k]) {
            snprintf(msg, sizeof(msg), "Address %lu is listed twice for slave %u", (unsigned long)g.addr[k], g.id);
            return msg;
          }
      }
    }
  }
  if (total > MB_MAX_POINTS) { snprintf(msg, sizeof(msg), "Too many addresses (%u, max %u)", total, MB_MAX_POINTS); return msg; }
  return nullptr;
}

static void buildPoints() {
  ptCount = 0;
  for (uint8_t i = 0; i < gMb.groupCount; i++) {
    const MbGroup& g = gMb.g[i];
    for (uint8_t k = 0; k < g.count && ptCount < MB_MAX_POINTS; k++) {
      MbPoint& p = pts[ptCount];
      p.g = i; p.k = k;
      p.fc  = fcFor(g.regType);
      p.qty = isBits(g.regType) ? 1 : (is32(g.dataType) ? 2 : 1);
      modbusWireAddr(g, g.addr[k], p.wire);
      lastErr[ptCount] = 5;                       // nothing read yet
      ptCount++;
    }
  }
  idx = 0; state = ST_IDLE; tCycle = millis() - gMb.pollMs;      // start a cycle at once
  faultSet(FAULT_RS485, false);                   // new setup: judged again from its own polls
}

static bool loadConfig(MbConfig& c) {
  Preferences p;
  if (!p.begin(MBCFG_NS, true)) return false;
  bool ok = p.getBytesLength("cfg") == sizeof(MbConfig) && p.getBytes("cfg", &c, sizeof(MbConfig)) == sizeof(MbConfig);
  p.end();
  return ok && c.version == MBCFG_VERSION && modbusCheck(c) == nullptr;
}

static bool saveConfig(const MbConfig& c) {
  Preferences p;
  if (!p.begin(MBCFG_NS, false)) return false;
  bool ok = p.putBytes("cfg", &c, sizeof(MbConfig)) == sizeof(MbConfig);
  p.end();
  return ok;
}

bool modbusApply(const MbConfig& c) {
  if (modbusCheck(c)) return false;
  MbLock l;
  MbConfig n = c;
  n.version = MBCFG_VERSION;
  if (!saveConfig(n)) return false;
  while (state == ST_WAIT) modbusService();       // let a running request finish
  gMb = n;
  openPort(gMb);
  buildPoints();
  Serial.printf("[MB] new settings: %lu %u%c%u, %u addresses every %u ms\n", (unsigned long)gMb.baud,
                gMb.dataBits, gMb.parity, gMb.stopBits, ptCount, gMb.pollMs);
  return true;
}

void modbusConfigReset() {
  Preferences p;
  if (p.begin(MBCFG_NS, false)) { p.clear(); p.end(); }
}

// ----------------------------------------------------------------------------
//  Public
// ----------------------------------------------------------------------------
void modbusBegin() {
  if (!MB_ENABLED) return;
  MbLock l;
  pinMode(PIN_RS485_DE, OUTPUT);
  digitalWrite(PIN_RS485_DE, LOW);               // receive by default
  if (!loadConfig(gMb)) defaults(gMb);
  openPort(gMb);
  buildPoints();
  Serial.printf("[MB] RS485 %lu %u%c%u, %u groups, %u addresses every %u ms\n", (unsigned long)gMb.baud,
                gMb.dataBits, gMb.parity, gMb.stopBits, gMb.groupCount, ptCount, gMb.pollMs);
}

// Fault LED code 1: some configured slave ID did not answer ANY of its
// addresses in the last poll cycle (timeout or bad / garbled reply).
// A Modbus exception or "not a number" is an answer, so it does not count.
static bool anyDeviceSilent() {
  for (uint8_t a = 0; a < ptCount; a++) {
    uint8_t id = gMb.g[pts[a].g].id;
    bool silent = true;
    for (uint8_t q = 0; q < ptCount && silent; q++)
      if (gMb.g[pts[q].g].id == id && lastErr[q] != 1 && lastErr[q] != 2) silent = false;
    if (silent) return true;
  }
  return false;
}

void modbusService() {
  if (!MB_ENABLED) return;
  MbLock l;
  if (ptCount == 0) return;
  uint32_t now = millis();

  switch (state) {
    case ST_IDLE: {
      if (idx == 0 && now - tCycle < gMb.pollMs) return;   // wait for next cycle
      if (idx == 0) tCycle = now;
      const MbPoint& p = pts[idx];
      sendRequest(gMb.g[p.g].id, p.fc, p.wire, p.qty);
      rxLen = 0; tStart = millis(); state = ST_WAIT;
      break;
    }

    case ST_WAIT: {
      while (mb.available() && rxLen < sizeof(rx)) rx[rxLen++] = mb.read();
      const MbPoint& p = pts[idx];
      const MbGroup& g = gMb.g[p.g];
      int r = checkReply(rx, rxLen, g.id, p.fc, p.qty);
      if (r < 0) {
        if (now - tStart < gMb.timeoutMs) break;            // keep waiting
        r = 1;                                              // timeout
      }
      if (r == 0) {
        double v;
        if (decode(g, &rx[3], v)) values[idx] = v; else r = 4;
      }
      lastErr[idx] = (uint8_t)r;
      if (r) errCount++; else okCount++;
      idx = (idx + 1) % ptCount;
      if (idx == 0) faultObserve(FAULT_RS485, anyDeviceSilent());   // one full poll cycle done
      tStart = now; state = ST_GAP;
      break;
    }

    case ST_GAP:
      if (now - tStart >= gapMs(gMb.baud)) state = ST_IDLE;
      break;
  }
}

// [{"id":10,"2008":231.5,"2026":null,"2042":"COM-ERROR"},{"id":11,...}] -
// one object per slave ID, in the order the IDs first appear in the groups.
// Every configured address is listed:
//   number       read OK
//   null         device answered, but the register has no value (Modbus
//                exception, e.g. illegal address), or not read yet after boot
//   "COM-ERROR"  could not be read: no answer (timeout), CRC / frame error, or
//                the data is not a valid number (wrong format)
// No Modbus configured -> "[]".
size_t modbusJson(char* out, size_t len) {
  MbLock l(pdMS_TO_TICKS(200));
  if (!l.ok) {                                     // a Test read holds the port: last values
    strlcpy(out, jsonCache, len);
    return strlen(out);
  }
  size_t o = 0;
  auto add = [&](const char* s) { size_t l = strlen(s); if (o + l < len) { memcpy(out + o, s, l); o += l; } };
  add("[");
  uint8_t done[MB_MAX_GROUPS] = { 0 };
  bool firstObj = true;
  for (uint8_t i = 0; i < gMb.groupCount; i++) {
    uint8_t id = gMb.g[i].id;
    bool seen = false;
    for (uint8_t j = 0; j < i; j++) if (done[j] && gMb.g[j].id == id) seen = true;
    if (seen) continue;
    done[i] = 1;
    char t[48];
    snprintf(t, sizeof(t), "%s{\"id\":%u", firstObj ? "" : ",", id);
    add(t);
    firstObj = false;
    // Every address of this slave ID could not be read (timeout / bad reply / not
    // a number) -> one entry for the whole device instead of one per address:
    //   {"id":1,"ERROR":"RS485, COM-ERROR"}
    bool anyPt = false, allCom = true;
    for (uint8_t q = 0; q < ptCount; q++) {
      if (gMb.g[pts[q].g].id != id) continue;
      anyPt = true;
      if (lastErr[q] == 0 || lastErr[q] == 3 || lastErr[q] == 5) { allCom = false; break; }
    }
    if (anyPt && allCom) { add(",\"ERROR\":\"RS485, COM-ERROR\"}"); continue; }
    for (uint8_t q = 0; q < ptCount; q++) {
      const MbPoint& p = pts[q];
      if (gMb.g[p.g].id != id) continue;
      char num[32];
      if (lastErr[q] == 0)                         fmtNum(num, sizeof(num), values[q]);
      else if (lastErr[q] == 3 || lastErr[q] == 5) strcpy(num, "null");
      else                                         strcpy(num, "\"COM-ERROR\"");
      snprintf(t, sizeof(t), ",\"%lu\":%s", (unsigned long)gMb.g[p.g].addr[p.k], num);
      add(t);
    }
    add("}");
  }
  add("]");
  out[o < len ? o : len - 1] = 0;
  strlcpy(jsonCache, out, sizeof(jsonCache));
  return o;
}

static String addrText(const MbGroup& g) {
  String s;
  for (uint8_t k = 0; k < g.count; ) {
    uint8_t e = k;
    while (e + 1 < g.count && g.addr[e + 1] == g.addr[e] + 1) e++;
    if (s.length()) s += ", ";
    s += String((unsigned long)g.addr[k]);
    if (e - k >= 2) { s += "-"; s += String((unsigned long)g.addr[e]); k = e + 1; }   // 3+ in a row
    else k++;
  }
  return s;
}

String modbusConfigJson() {
  MbLock l;
  const char par[2] = { gMb.parity, 0 };
  String j = "{\"baud\":" + String((unsigned long)gMb.baud) +
             ",\"data_bits\":" + String(gMb.dataBits) +
             ",\"parity\":\"" + String(par) + "\"" +
             ",\"stop_bits\":" + String(gMb.stopBits) +
             ",\"poll_ms\":" + String(gMb.pollMs) +
             ",\"timeout_ms\":" + String(gMb.timeoutMs) +
             ",\"max_groups\":" MB_STR(MB_MAX_GROUPS) ",\"max_addr\":" MB_STR(MB_MAX_ADDR) +
             ",\"groups\":[";
  for (uint8_t i = 0; i < gMb.groupCount; i++) {
    const MbGroup& g = gMb.g[i];
    char mf[24];
    fmtNum(mf, sizeof(mf), g.mf);
    if (i) j += ",";
    j += "{\"id\":" + String(g.id) + ",\"type\":" + String(g.regType) +
         ",\"data_type\":" + String(g.dataType) + ",\"word_order\":" + String(g.wordOrder) +
         ",\"plc\":" + String(g.isPlc) + ",\"mf\":" + String(mf) +
         ",\"addr\":\"" + addrText(g) + "\"}";
  }
  j += "]}";
  return j;
}

// Blocking request on the open port with the given line settings
static int transact(const MbConfig& c, uint8_t id, uint8_t fc, uint16_t wire, uint8_t qty, uint8_t* buf) {
  sendRequest(id, fc, wire, qty);
  uint8_t n = 0;
  uint32_t t0 = millis();
  int r;
  while ((r = checkReply(buf, n, id, fc, qty)) < 0) {
    if (millis() - t0 >= c.timeoutMs) { r = 1; break; }
    if (mb.available() && n < 48) buf[n++] = (uint8_t)mb.read();
    else delay(1);
  }
  delay(gapMs(c.baud));
  return r;
}

String modbusTestRead(const MbConfig& c, bool& stopped) {
  MbLock l;                                        // the poller waits until the test is done
  while (state == ST_WAIT) modbusService();       // let the poller's request finish
  openPort(c);                                     // try the new line settings
  String j = "[";
  uint8_t done = 0;
  uint32_t t0 = millis();
  bool outOfTime = false;
  for (uint8_t i = 0; i < c.groupCount && done < MB_MAX_ADDR && !outOfTime; i++) {
    const MbGroup& g = c.g[i];
    for (uint8_t k = 0; k < g.count && done < MB_MAX_ADDR; k++, done++) {
      // The board does nothing else meanwhile (I/O, web page): stop after MB_TEST_MAX_MS
      if (millis() - t0 > MB_TEST_MAX_MS) { outOfTime = true; break; }
      uint16_t wire = 0;
      modbusWireAddr(g, g.addr[k], wire);
      uint8_t fc = fcFor(g.regType);
      uint8_t qty = isBits(g.regType) ? 1 : (is32(g.dataType) ? 2 : 1);
      uint8_t buf[48];
      int r = transact(c, g.id, fc, wire, qty, buf);
      char raw[24] = "", num[32] = "null";
      double v;
      if (r == 0) {
        uint8_t nb = buf[2];
        char* q = raw;
        for (uint8_t b = 0; b < nb && b < 4; b++) q += sprintf(q, "%02X", buf[3 + b]);
        if (decode(g, &buf[3], v)) fmtNum(num, sizeof(num), v); else r = 4;
      } else if (r == 3) {
        snprintf(raw, sizeof(raw), "code %u", buf[2]);
      }
      if (done) j += ",";
      j += "{\"group\":" + String(i + 1) + ",\"id\":" + String(g.id) +
           ",\"addr\":" + String((unsigned long)g.addr[k]) + ",\"wire\":" + String(wire) +
           ",\"fc\":" + String(fc) + ",\"raw\":\"" + raw + "\",\"value\":" + num +
           ",\"error\":\"" + (r ? ERR_NAME[r] : "") + "\"}";
    }
  }
  j += "]";
  uint16_t total = 0;
  for (uint8_t i = 0; i < c.groupCount; i++) total += c.g[i].count;
  stopped = outOfTime || done < total;            // time limit, or more than MB_MAX_ADDR addresses
  openPort(gMb);                                   // back to the saved line settings
  state = ST_IDLE;
  return j;
}

uint32_t modbusOkCount()  { return okCount; }
uint32_t modbusErrCount() { return errCount; }

void modbusPrint() {
  MbLock l;
  static const char* typeName[] = { "coil", "discrete", "?", "input", "holding" };
  static const char* dtName[]   = { "int16", "uint16", "int32", "uint32", "float32" };
  static const char* woName[]   = { "ABCD", "CDAB", "BADC", "DCBA" };
  Serial.printf("Modbus %lu %u%c%u, poll %u ms, timeout %u ms | ok %lu, errors %lu\n",
                (unsigned long)gMb.baud, gMb.dataBits, gMb.parity, gMb.stopBits, gMb.pollMs, gMb.timeoutMs,
                (unsigned long)okCount, (unsigned long)errCount);
  for (uint8_t q = 0; q < ptCount; q++) {
    const MbPoint& p = pts[q];
    const MbGroup& g = gMb.g[p.g];
    if (p.k == 0)
      Serial.printf(" group %u: slave %u, %s (fc %u), %s, %s, x%g, %s addresses\n", p.g + 1, g.id,
                    typeName[g.regType], p.fc, isBits(g.regType) ? "bit" : dtName[g.dataType],
                    woName[g.wordOrder], g.mf, g.isPlc ? "PLC" : "raw");
    char num[32];
    if (lastErr[q] == 0) fmtNum(num, sizeof(num), values[q]); else strcpy(num, "--");
    Serial.printf("   %7lu (wire %5u)  %14s  %s\n", (unsigned long)g.addr[p.k], p.wire, num,
                  lastErr[q] ? ERR_NAME[lastErr[q]] : "");
  }
}

// Manual register dump (a small built-in "ModScan"): holding registers, PLC
// numbering (40100 -> wire 99). Blocks up to the reply timeout.
void modbusReadRaw(uint8_t id, uint16_t reg, uint8_t count) {
  if (count < 1 || count > 20) { Serial.println(F("ERR count 1..20")); return; }
  MbLock l;
  while (state == ST_WAIT) modbusService();         // let the current request finish
  uint8_t buf[48];
  int r = transact(gMb, id, 0x03, reg - MB_REG_OFFSET, count, buf);
  state = ST_IDLE;
  if (r == 3) { Serial.printf("exception code %u\n", buf[2]); return; }
  if (r == 1) { Serial.println(F("timeout - no reply")); return; }
  if (r)      { Serial.println(F("bad reply (CRC / frame)")); return; }
  for (uint8_t i = 0; i < count; i++) {
    uint16_t w = (buf[3 + 2 * i] << 8) | buf[4 + 2 * i];
    Serial.printf("  %u  0x%04X  u16 %5u  i16 %6d", reg + i, w, w, (int16_t)w);
    if (i + 1 < count) {
      uint8_t d[4] = { buf[3 + 2 * i], buf[4 + 2 * i], buf[5 + 2 * i], buf[6 + 2 * i] };
      uint32_t ab = ((uint32_t)((d[0] << 8) | d[1]) << 16) | ((d[2] << 8) | d[3]);
      uint32_t cd = ((uint32_t)((d[2] << 8) | d[3]) << 16) | ((d[0] << 8) | d[1]);
      float fab, fcd; memcpy(&fab, &ab, 4); memcpy(&fcd, &cd, 4);
      Serial.printf("  | float(%u,%u) ABCD %.4g  CDAB %.4g", reg + i, reg + i + 1, fab, fcd);
    }
    Serial.println();
  }
}