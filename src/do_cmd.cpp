// =============================================================================
//  Mach-Logic-Pro 1.0  -  Relay (DO) control from the cloud  (see do_cmd.h)
//
//  Flow:
//    MQTT <base>/cmd ──► doCmdReceive()  (esp-mqtt task / gsm task / serial)
//                          │  read "cmd", "ts", "mid"; hex -> bytes; CRC; slave ID;
//                          │  function, address, value; age of "ts"; repeated "mid"
//                          ├─ problem ──► ACK with ret 1 / 2 / 4 / 7 at once
//                          └─ OK ──────► queue (CMD_QUEUE_LEN, full -> ret 6)
//    loop() ──► doCmdService() ──► write relays (one expander write)
//                                 ──► read the expander back ──► ACK ret 0 or 5
// =============================================================================
#include "do_cmd.h"
#include "config.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

#define CMD_MAX_FRAME   16          // longest frame we accept (0F with 1 data byte = 10)
#define MID_MAX         36          // "mid" as written, with quotes if it was a string
#define ACK_MAX         200
#define RECENT_N        8           // remembered "mid"s (repeat detection)

struct Cmd {
  char    mid[MID_MAX];
  uint8_t frame[CMD_MAX_FRAME];
  uint8_t len;
};

struct Recent {
  char   mid[MID_MAX];
  int8_t ret;                       // -1 = still queued
  char   ack[ACK_MAX];
};

static DoCmdHw           hw = {};
static QueueHandle_t     q = nullptr;
static SemaphoreHandle_t lk = nullptr;      // protects recent[]
static Recent            recent[RECENT_N];
static uint8_t           recentNext = 0;

// ----------------------------------------------------------------------------
//  Helpers
// ----------------------------------------------------------------------------
uint16_t modbusCrc16(const uint8_t* p, size_t n) {
  uint16_t c = 0xFFFF;
  while (n--) {
    c ^= *p++;
    for (uint8_t i = 0; i < 8; i++) c = (c & 1) ? (c >> 1) ^ 0xA001 : (c >> 1);
  }
  return c;                                 // sent low byte first
}

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// "01 05 00 12 FF 00 2C 3F" or "01050012FF002C3F" -> bytes. 0 = not valid hex.
size_t hexToBytes(const char* s, uint8_t* out, size_t max) {
  size_t n = 0;
  int hi = -1;
  for (; *s; s++) {
    char c = *s;
    if (c == ' ' || c == ',' || c == ':' || c == '-') {
      if (hi >= 0) return 0;                // a lone nibble before a separator
      continue;
    }
    int v = hexNibble(c);
    if (v < 0) return 0;
    if (hi < 0) { hi = v; continue; }
    if (n >= max) return 0;
    out[n++] = (uint8_t)((hi << 4) | v);
    hi = -1;
  }
  return hi >= 0 ? 0 : n;
}

void bytesToHex(const uint8_t* p, size_t n, char* out, size_t max) {
  size_t k = 0;
  out[0] = 0;
  for (size_t i = 0; i < n && k + 4 <= max; i++)
    k += snprintf(out + k, max - k, i ? " %02X" : "%02X", p[i]);
}

// Finds "key": value in a small, flat JSON object (quotes around the key are
// optional, so {cmd:"..."} is accepted too). The value is copied without its
// quotes; quoted = it was a string. false = key not found.
static bool jsonValue(const char* js, const char* key, char* out, size_t max, bool* quoted = nullptr) {
  size_t kl = strlen(key);
  for (const char* p = strstr(js, key); p; p = strstr(p + 1, key)) {
    char before = (p == js) ? '{' : p[-1];
    if (before != '"' && before != '{' && before != ',' && before != ' ' && before != '\n' && before != '\t')
      continue;                             // part of a longer word
    const char* v = p + kl;
    if (*v == '"') v++;
    while (*v == ' ' || *v == '\t') v++;
    if (*v != ':') continue;
    v++;
    while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r') v++;
    size_t n = 0;
    if (*v == '"') {
      v++;
      while (*v && *v != '"' && n < max - 1) out[n++] = *v++;
      if (*v != '"') return false;          // unterminated or too long
      if (quoted) *quoted = true;
    } else {
      while (*v && *v != ',' && *v != '}' && *v != ' ' && *v != '\r' && *v != '\n' && n < max - 1)
        out[n++] = *v++;
      if (quoted) *quoted = false;
    }
    out[n] = 0;
    return n > 0;
  }
  return false;
}

// "mid" for the ACK: a plain number stays a number, anything else becomes a
// JSON string ("001" -> "001", abc -> "abc"). Only safe characters are kept.
static void midForAck(const char* raw, bool quoted, char* out, size_t max) {
  char clean[MID_MAX - 2];
  size_t n = 0;
  for (const char* p = raw; *p && n < sizeof(clean) - 1; p++)
    if (isalnum((unsigned char)*p) || *p == '-' || *p == '_' || *p == '.' || *p == ':') clean[n++] = *p;
  clean[n] = 0;
  bool number = !quoted && n > 0 && (n == 1 || clean[0] != '0');
  for (size_t i = 0; number && i < n; i++) if (!isdigit((unsigned char)clean[i])) number = false;
  if (n == 0)      strlcpy(out, "null", max);
  else if (number) strlcpy(out, clean, max);
  else             snprintf(out, max, "\"%s\"", clean);
}

// ACK published to <base>/cmd/ack: only {"mid":..,"ret":..}
static void buildAck(char* out, size_t max, const char* mid, CmdRet ret, const char* extra = nullptr) {
  // extra (read commands only): ,"DO":[...] / ,"DI":[...]
  snprintf(out, max, "{\"mid\":%s,\"ret\":%u%s}", mid, (unsigned)ret, extra ? extra : "");
}

// ,"DO":[1,0,null,...] - 8 states, bit n = channel n+1; channels not in use
// (switched off on the Digital tab, bit clear in "used") are null
static void addStates(char* out, size_t max, const char* key, uint8_t s, uint8_t used) {
  size_t n = strlen(out);
  n += snprintf(out + n, max - n, ",\"%s\":[", key);
  for (uint8_t i = 0; i < 8 && n < max; i++)
    n += snprintf(out + n, max - n, "%s%s", i ? "," : "", !((used >> i) & 1) ? "null" : ((s >> i) & 1) ? "1" : "0");
  if (n < max) snprintf(out + n, max - n, "]");
}

// Bit n set = channel n+1 in use (Digital tab); all when no callback
static uint8_t usedMask(bool (*en)(uint8_t)) {
  uint8_t m = 0;
  for (uint8_t i = 0; i < 8; i++) if (!en || en(i)) m |= 1 << i;
  return m;
}

// Details for the serial log only (not sent): Modbus reply frame and relay states
static void printDetails(const uint8_t* resp, size_t rlen, bool haveDo, uint8_t doStates) {
  char hex[CMD_MAX_FRAME * 3 + 1];
  bytesToHex(resp, rlen, hex, sizeof(hex));
  Serial.printf("[CMD]   reply \"%s\"", hex);
  if (haveDo) Serial.printf("  DO1-8 [%u,%u,%u,%u,%u,%u,%u,%u]",
                            doStates & 1, (doStates >> 1) & 1, (doStates >> 2) & 1, (doStates >> 3) & 1,
                            (doStates >> 4) & 1, (doStates >> 5) & 1, (doStates >> 6) & 1, (doStates >> 7) & 1);
  Serial.println();
}

// Modbus exception reply: ID, function | 0x80, code, CRC
static size_t exceptionFrame(uint8_t* r, uint8_t id, uint8_t fc, uint8_t code) {
  r[0] = id; r[1] = fc | 0x80; r[2] = code;
  uint16_t c = modbusCrc16(r, 3);
  r[3] = c & 0xFF; r[4] = c >> 8;
  return 5;
}

static size_t addCrc(uint8_t* r, size_t n) {
  uint16_t c = modbusCrc16(r, n);
  r[n] = c & 0xFF; r[n + 1] = c >> 8;
  return n + 2;
}

// ---- remembered "mid"s ----
static int findRecent(const char* mid) {
  for (int i = 0; i < RECENT_N; i++) if (recent[i].mid[0] && !strcmp(recent[i].mid, mid)) return i;
  return -1;
}
static void rememberMid(const char* mid, int8_t ret, const char* ack) {
  if (!strcmp(mid, "null")) return;         // no mid: nothing to compare later
  xSemaphoreTake(lk, portMAX_DELAY);
  int i = findRecent(mid);
  if (i < 0) { i = recentNext; recentNext = (recentNext + 1) % RECENT_N; }
  strlcpy(recent[i].mid, mid, MID_MAX);
  recent[i].ret = ret;
  strlcpy(recent[i].ack, ack ? ack : "", ACK_MAX);
  xSemaphoreGive(lk);
}

static void answer(const char* mid, CmdRet ret, const uint8_t* resp, size_t rlen,
                   bool haveDo, uint8_t doStates, const char* extra = nullptr) {
  char ack[ACK_MAX];
  buildAck(ack, sizeof(ack), mid, ret, extra);
  rememberMid(mid, (int8_t)ret, ack);
  if (rlen || haveDo) printDetails(resp, rlen, haveDo, doStates);
  Serial.printf("[CMD] ack %s\n", ack);
  if (hw.publishAck) hw.publishAck(ack);
}

// Checks function, address range and value. 0 = OK, else Modbus exception code
// (1 illegal function, 2 illegal address, 3 illegal value).
static uint8_t checkFrame(const uint8_t* f, size_t n) {
  uint8_t fc = f[1];
  uint16_t a = (f[2] << 8) | f[3];
  uint16_t v = (n >= 6) ? ((f[4] << 8) | f[5]) : 0;
  // coil functions: address CMD_DO_COIL_BASE + 0..7 = DO1..DO8 (writable),
  // CMD_DI_COIL_BASE + 0..7 = DI1..DI8 (read only, right after the relays)
  bool coilOk = a >= CMD_DO_COIL_BASE && a <= CMD_DO_COIL_BASE + 7;
  uint16_t o = a - CMD_DO_COIL_BASE;                   // 0..7 when coilOk
  switch (fc) {
    case 0x05:                                          // write single coil
      if (n != 8) return 3;
      if (!coilOk) return 2;
      if (v != 0xFF00 && v != 0x0000) return 3;
      return 0;
    case 0x06:                                          // write single register: base + 0..7
      if (n != 8) return 3;
      if (a < CMD_DO_REG_BASE || a > CMD_DO_REG_BASE + 7) return 2;
      if (v > 1) return 3;
      return 0;
    case 0x01:                                          // read coils           } DO1..8 + DI1..8,
    case 0x02:                                          // read discrete inputs } 0x10..0x1F, 1..16
      if (n != 8) return 3;
      if (v < 1 || v > 16) return 3;
      if (a < CMD_DO_COIL_BASE || (uint32_t)a + v > CMD_DI_COIL_BASE + 8) return 2;
      return 0;
    case 0x0F: {                                        // write multiple coils (v = quantity)
      if (n < 10) return 3;
      uint8_t bc = f[6];
      if (v < 1 || v > 8 || bc != 1 || n != (size_t)(7 + bc + 2)) return 3;
      if (!coilOk || o + v > 8) return 2;
      return 0;
    }
    default:
      return 1;
  }
}

// ----------------------------------------------------------------------------
//  Public
// ----------------------------------------------------------------------------
void doCmdBegin(const DoCmdHw& h) {
  hw = h;
  if (!q)  q  = xQueueCreate(CMD_QUEUE_LEN, sizeof(Cmd));
  if (!lk) lk = xSemaphoreCreateMutex();
  memset(recent, 0, sizeof(recent));
}

void doCmdReceive(const char* payload, size_t len) {
  if (!q || !lk) return;

  char msg[320];
  bool tooLong = len >= sizeof(msg);
  size_t n = tooLong ? sizeof(msg) - 1 : len;
  memcpy(msg, payload, n);
  msg[n] = 0;
  Serial.printf("[CMD] received %s\n", msg);

  char raw[MID_MAX], mid[MID_MAX];
  bool quoted = false;
  if (!jsonValue(msg, "mid", raw, sizeof(raw), &quoted)) raw[0] = 0;
  midForAck(raw, quoted, mid, sizeof(mid));

  // repeated mid (QoS 1 re-delivery): don't run it again, repeat the first answer
  if (strcmp(mid, "null")) {
    char again[ACK_MAX] = "";
    bool pending = false;
    xSemaphoreTake(lk, portMAX_DELAY);
    int i = findRecent(mid);
    if (i >= 0) { pending = recent[i].ret < 0; strlcpy(again, recent[i].ack, sizeof(again)); }
    xSemaphoreGive(lk);
    if (i >= 0) {
      Serial.printf("[CMD] mid %s seen before - %s\n", mid, pending ? "still queued, ignored" : "ACK repeated");
      if (!pending && again[0] && hw.publishAck) hw.publishAck(again);
      return;
    }
  }

  // 1: payload
  char hex[3 * CMD_MAX_FRAME + 8];
  uint8_t f[CMD_MAX_FRAME];
  size_t fl = 0;
  if (tooLong || !jsonValue(msg, "cmd", hex, sizeof(hex)) ||
      (fl = hexToBytes(hex, f, sizeof(f))) < 4) {
    answer(mid, RET_PAYLOAD, nullptr, 0, false, 0);
    return;
  }
  // 2: Modbus CRC (last two bytes, low byte first)
  uint16_t crc = modbusCrc16(f, fl - 2);
  if (f[fl - 2] != (crc & 0xFF) || f[fl - 1] != (crc >> 8)) {
    answer(mid, RET_CRC, nullptr, 0, false, 0);
    return;
  }
  // 7: too old
  char ts[16];
  if (jsonValue(msg, "ts", ts, sizeof(ts))) {
    uint32_t t = strtoul(ts, nullptr, 10);
    uint32_t now = hw.nowUnix ? hw.nowUnix() : 0;
    if (t && now && now > t + CMD_MAX_AGE_S) {
      Serial.printf("[CMD] command is %lu s old (limit %u s)\n", (unsigned long)(now - t), (unsigned)CMD_MAX_AGE_S);
      answer(mid, RET_BUSY, nullptr, 0, false, 0);
      return;
    }
  }
  // 4: slave ID, function, address, value
  uint8_t resp[8];
  if (f[0] != CMD_SLAVE_ID) {
    Serial.printf("[CMD] slave ID %u is not this board (%u)\n", f[0], (unsigned)CMD_SLAVE_ID);
    answer(mid, RET_EXCEPTION, nullptr, 0, false, 0);
    return;
  }
  uint8_t exc = checkFrame(f, fl);
  if (exc) {
    answer(mid, RET_EXCEPTION, resp, exceptionFrame(resp, f[0], f[1], exc), false, 0);
    return;
  }
  // 6: queue
  Cmd c = {};
  strlcpy(c.mid, mid, sizeof(c.mid));
  memcpy(c.frame, f, fl);
  c.len = fl;
  rememberMid(mid, -1, nullptr);
  if (xQueueSend(q, &c, 0) != pdTRUE) answer(mid, RET_QUEUE_FULL, nullptr, 0, false, 0);
}

void doCmdService() {
  if (!q) return;
  Cmd c;
  if (xQueueReceive(q, &c, 0) != pdTRUE) return;

  const uint8_t* f = c.frame;
  uint8_t fc = f[1];
  uint16_t a = (f[2] << 8) | f[3];
  uint16_t v = (f[4] << 8) | f[5];
  uint8_t o = (uint8_t)(a - CMD_DO_COIL_BASE);          // coil functions: 0..7 = DO1..DO8
  uint8_t resp[CMD_MAX_FRAME];
  size_t rl = 0;
  uint8_t states = 0;
  bool haveStates = false;
  CmdRet ret = RET_OK;

  if (fc == 0x01 || fc == 0x02) {                       // read DO and / or DI (0x10..0x1F)
    bool wantDo = o < 8, wantDi = o + v > 8;            // which part the range touches
    uint8_t di = 0;
    if (wantDo && (!hw.readDo || !(haveStates = hw.readDo(states)))) ret = RET_HW;
    if (wantDi && (!hw.readDi || !hw.readDi(di)))                    ret = RET_HW;
    if (ret == RET_OK) {
      uint8_t doUsed = usedMask(hw.doEnabled), diUsed = usedMask(hw.diEnabled);
      uint16_t all  = (uint16_t)(states & doUsed) | ((uint16_t)(di & diUsed) << 8);  // not in use -> 0
      uint16_t bits = (uint16_t)((all >> o) & ((1UL << v) - 1));
      uint8_t  nb   = (v + 7) / 8;
      resp[0] = f[0]; resp[1] = fc; resp[2] = nb;
      resp[3] = bits & 0xFF;
      if (nb == 2) resp[4] = bits >> 8;
      rl = addCrc(resp, 3 + nb);
      char extra[96] = "";                              // states in the ACK (reads only)
      if (wantDo) addStates(extra, sizeof(extra), "DO", states, doUsed);
      if (wantDi) addStates(extra, sizeof(extra), "DI", di, diUsed);
      char hex[3 * CMD_MAX_FRAME + 1];
      bytesToHex(f, c.len, hex, sizeof(hex));
      Serial.printf("[CMD] %s -> read\n", hex);
      answer(c.mid, ret, resp, rl, haveStates, states, extra);
      return;
    }
  } else {
    uint8_t mask = 0, values = 0;
    if (fc == 0x05)      { mask = 1 << o; values = (v == 0xFF00) ? mask : 0; }
    else if (fc == 0x06) { mask = 1 << (a - CMD_DO_REG_BASE); values = v ? mask : 0; }
    else {                                              // 0x0F
      mask   = (uint8_t)(((1u << v) - 1) << o);
      values = (uint8_t)(f[7] << o) & mask;
    }
    uint8_t blocked = 0;                                // relays switched off on the Digital tab
    if (hw.doEnabled)
      for (uint8_t i = 0; i < 8; i++) if (((mask >> i) & 1) && !hw.doEnabled(i)) blocked |= 1 << i;
    if (blocked) {
      ret = RET_EXCEPTION;                              // nothing switched, not even the enabled ones
      rl = exceptionFrame(resp, f[0], fc, 2);           // 02 = illegal data address
      char hex[3 * CMD_MAX_FRAME + 1];
      bytesToHex(f, c.len, hex, sizeof(hex));
      Serial.printf("[CMD] %s -> refused: DO", hex);
      for (uint8_t i = 0, n = 0; i < 8; i++) if ((blocked >> i) & 1) Serial.printf("%s%u", n++ ? ",DO" : "", i + 1);
      Serial.println(F(" disabled on the Digital tab"));
      answer(c.mid, ret, resp, rl, false, 0);
      return;
    }
    if (!hw.writeDo || !hw.writeDo(mask, values))          ret = RET_HW;
    else if (!hw.readDo || !(haveStates = hw.readDo(states))) ret = RET_HW;
    else if ((states & mask) != values)                    ret = RET_HW;   // read-back differs
    if (ret == RET_OK) { memcpy(resp, f, 6); rl = addCrc(resp, 6); }      // normal Modbus echo
  }
  if (ret == RET_HW) rl = exceptionFrame(resp, f[0], fc, 4);             // 04 = slave device failure

  char hex[3 * CMD_MAX_FRAME + 1];
  bytesToHex(f, c.len, hex, sizeof(hex));
  Serial.printf("[CMD] %s -> %s\n", hex, ret == RET_OK ? "done" : "DO expander error");
  answer(c.mid, ret, resp, rl, haveStates, states);
}