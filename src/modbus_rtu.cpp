#include "modbus_rtu.h"
#include "board_pins.h"
#include "config.h"
#include "settings.h"

static HardwareSerial& mb = Serial2;            // UART2 (UART1 is the GSM modem)

static float    values[MB_REG_COUNT];
static bool     valid[MB_REG_COUNT];
static uint32_t okCount = 0, errCount = 0;
static uint8_t  lastErr[MB_REG_COUNT];          // 0 ok, 1 timeout, 2 CRC, 3 exception

// ---- state machine
enum MbState : uint8_t { MB_IDLE, MB_WAIT, MB_GAP };
static MbState  state = MB_IDLE;
static uint8_t  idx = 0;                        // register being read
static uint32_t tStart = 0, tCycle = 0;
static uint8_t  rx[16];
static uint8_t  rxLen = 0;

// Modbus CRC-16 (poly 0xA001, init 0xFFFF), sent low byte first
static uint16_t crc16(const uint8_t* d, uint8_t n) {
  uint16_t c = 0xFFFF;
  for (uint8_t i = 0; i < n; i++) {
    c ^= d[i];
    for (uint8_t b = 0; b < 8; b++) c = (c & 1) ? (c >> 1) ^ 0xA001 : c >> 1;
  }
  return c;
}

static void sendRead(uint8_t id, uint16_t addr, uint16_t count) {
  uint8_t f[8] = { id, 0x03, (uint8_t)(addr >> 8), (uint8_t)addr,
                   (uint8_t)(count >> 8), (uint8_t)count, 0, 0 };
  uint16_t c = crc16(f, 6);
  f[6] = c & 0xFF; f[7] = c >> 8;
  while (mb.available()) mb.read();              // drop stale bytes
  digitalWrite(PIN_RS485_DE, HIGH);
  mb.write(f, 8);
  mb.flush();                                    // wait until the last bit has left
  digitalWrite(PIN_RS485_DE, LOW);
  while (mb.available()) mb.read();              // drop our own echo, if RE is not tied to DE
}

// Two registers -> float, honouring the word order in config.h
static float wordsToFloat(const uint8_t* d) {
  uint16_t w0 = (d[0] << 8) | d[1], w1 = (d[2] << 8) | d[3];
  uint32_t raw = MB_FLOAT_LOW_WORD_FIRST ? ((uint32_t)w1 << 16) | w0 : ((uint32_t)w0 << 16) | w1;
  float f;
  memcpy(&f, &raw, 4);
  return f;
}

void modbusBegin() {
  if (!MB_ENABLED) return;
  pinMode(PIN_RS485_DE, OUTPUT);
  digitalWrite(PIN_RS485_DE, LOW);               // receive by default
  mb.begin(gSet.mbBaud, MB_SERIAL_CONFIG, PIN_RS485_RX, PIN_RS485_TX);
  for (uint8_t i = 0; i < MB_REG_COUNT; i++) { valid[i] = false; lastErr[i] = 1; }
  Serial.printf("[MB] RS485 %u baud, slave %u, %u registers every %u ms\n",
                (unsigned)gSet.mbBaud, gSet.mbId, (unsigned)MB_REG_COUNT, MB_POLL_MS);
}

void modbusService() {
  if (!MB_ENABLED) return;
  uint32_t now = millis();

  switch (state) {
    case MB_IDLE:
      if (idx == 0 && now - tCycle < MB_POLL_MS) return;   // wait for next cycle
      if (idx == 0) tCycle = now;
      sendRead(gSet.mbId, MB_REGS[idx].reg - MB_REG_OFFSET, 2);
      rxLen = 0; tStart = millis(); state = MB_WAIT;
      break;

    case MB_WAIT: {
      while (mb.available() && rxLen < sizeof(rx)) rx[rxLen++] = mb.read();
      uint8_t err = 0;
      bool done = false;
      if (rxLen >= 5 && rx[1] == 0x83) {                       // exception reply
        err = 3; done = true;
      } else if (rxLen >= 9) {                                 // normal reply: id 03 04 d0..d3 crc
        uint16_t c = crc16(rx, 7);
        if (rx[0] != gSet.mbId || rx[1] != 0x03 || rx[2] != 4 ||
            rx[7] != (c & 0xFF) || rx[8] != (c >> 8)) err = 2;
        else { values[idx] = wordsToFloat(&rx[3]); }
        done = true;
      } else if (now - tStart >= MB_TIMEOUT_MS) {
        err = 1; done = true;
      }
      if (!done) break;
      valid[idx] = (err == 0);
      lastErr[idx] = err;
      if (err) errCount++; else okCount++;
      idx = (idx + 1) % MB_REG_COUNT;
      tStart = now; state = MB_GAP;
      break;
    }

    case MB_GAP:                                               // >= 3.5 char silence
      if (now - tStart >= 10) state = MB_IDLE;
      break;
  }
}

bool modbusValue(uint8_t i, float& out) {
  if (i >= MB_REG_COUNT || !valid[i]) return false;
  out = values[i];
  return true;
}
uint32_t modbusOkCount()  { return okCount; }
uint32_t modbusErrCount() { return errCount; }

void modbusPrint() {
  static const char* errName[] = { "OK", "TIMEOUT", "CRC", "EXCEPTION" };
  Serial.printf("Modbus slave %u @ %lu baud | ok %lu, errors %lu\n", gSet.mbId, (unsigned long)gSet.mbBaud,
                (unsigned long)okCount, (unsigned long)errCount);
  for (uint8_t i = 0; i < MB_REG_COUNT; i++) {
    if (valid[i]) Serial.printf("  %u  %-5s %10.3f %s\n", MB_REGS[i].reg, MB_REGS[i].name,
                                values[i], MB_REGS[i].unit);
    else          Serial.printf("  %u  %-5s %10s  (%s)\n", MB_REGS[i].reg, MB_REGS[i].name,
                                "--", errName[lastErr[i]]);
  }
}

// Manual register dump (a small built-in "ModScan"). Blocks up to MB_TIMEOUT_MS.
void modbusReadRaw(uint8_t id, uint16_t reg, uint8_t count) {
  if (count < 1 || count > 20) { Serial.println(F("ERR count 1..20")); return; }
  while (state == MB_WAIT) modbusService();         // let the current request finish
  sendRead(id, reg - MB_REG_OFFSET, count);
  uint8_t buf[5 + 2 * 20];
  uint8_t n = 0, need = 5 + 2 * count;
  uint32_t t0 = millis();
  while (millis() - t0 < MB_TIMEOUT_MS && n < need) {
    if (mb.available()) buf[n++] = (uint8_t)mb.read();
    if (n >= 5 && buf[1] == 0x83) break;
  }
  if (n >= 5 && buf[1] == 0x83) { Serial.printf("exception code %u\n", buf[2]); return; }
  if (n < need)                 { Serial.println(F("timeout - no reply")); return; }
  uint16_t c = crc16(buf, need - 2);
  if (buf[need - 2] != (c & 0xFF) || buf[need - 1] != (c >> 8)) { Serial.println(F("CRC error")); return; }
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
