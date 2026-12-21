// =============================================================================
//  Mach-Logic-Pro 1.0  -  Relay (DO) control from the cloud
//
//  The cloud sends a Modbus RTU frame inside a small JSON message; the board
//  acts as Modbus slave CMD_SLAVE_ID (config.h) for its own 8 relays. Nothing
//  goes out on RS485 - the frame only describes what to do with DO1..DO8.
//
//  Topics (per board, <base> = <prefix>/<group>/<deviceID>):
//    <base>/cmd       cloud -> board   {"cmd":"01 05 00 10 FF 00 8D FF","ts":1797400000,"mid":1}
//    <base>/cmd/ack   board -> cloud   {"mid":1,"ret":0}
//                     (Modbus reply and relay states are printed on serial only;
//                      the relay states reach the cloud in the normal telemetry)
//
//  Supported frames:
//  Coil functions, coil aa = CMD_DO_COIL_BASE (0x10) + 0..7 = DO1..DO8:
//    05 Write Single Coil       ID 05 00 aa FF 00 / 00 00 CRC   ON / OFF   (agreed format)
//                               01 05 00 10 FF 00 8D FF = DO1 ON, 01 05 00 17 00 00 7D CE = DO8 OFF
//    0F Write Multiple Coils    ID 0F 00 aa 00 qq 01 bb CRC     bit 0 of bb = coil aa
//    01 Read Coils              ID 01 00 aa 00 qq CRC           reply carries the states
//  and (older format, still accepted):
//    06 Write Single Register   ID 06 00 rr 00 01 / 00 00 CRC   ON / OFF
//                               rr = CMD_DO_REG_BASE (0x10) + 0..7 = DO1..DO8
//
//  "ret" codes:
//    0 Success            relay(s) switched and read back from the expander
//    1 Payload error      not JSON / "cmd" missing / "cmd" not hex
//    2 Invalid Modbus CRC
//    3 RS485 Timeout      (not used: this path does not use RS485)
//    4 Modbus Exception   wrong slave ID, unsupported function, address or value
//    5 UART Error         used for: DO expander (I2C) did not respond / read-back differs
//    6 Queue Full         more than CMD_QUEUE_LEN commands waiting
//    7 Gateway Busy       used for: command older than CMD_MAX_AGE_S ("ts")
//
//  A repeated "mid" (MQTT QoS 1 can deliver a message twice) is not executed
//  again; the board re-sends the ACK it gave the first time.
// =============================================================================
#pragma once
#include <Arduino.h>

enum CmdRet : uint8_t {
  RET_OK = 0, RET_PAYLOAD = 1, RET_CRC = 2, RET_RS485_TIMEOUT = 3, RET_EXCEPTION = 4,
  RET_HW = 5, RET_QUEUE_FULL = 6, RET_BUSY = 7
};

// What the command module needs from the rest of the firmware
struct DoCmdHw {
  // Write the relays: for every bit set in mask, DO(n+1) = bit n of values.
  // One expander write. false = expander missing / I2C error.
  bool     (*writeDo)(uint8_t mask, uint8_t values);
  // Read the relay states back from the expander (bit 0 = DO1). false = I2C error.
  bool     (*readDo)(uint8_t& states);
  // Current time, Unix seconds UTC (0 = unknown)
  uint32_t (*nowUnix)();
  // Send an ACK (JSON text) to <base>/cmd/ack on the active link
  void     (*publishAck)(const char* json);
  // Relay allowed to be switched from the cloud? ch 0..7 = DO1..DO8 (Digital tab).
  // nullptr = all allowed. A write touching a disabled relay is refused:
  // ret 4, Modbus exception 02, nothing is switched.
  bool     (*doEnabled)(uint8_t ch);
  // Read the digital inputs: bit n = DI(n+1) ON (debounced). nullptr = no DI.
  bool     (*readDi)(uint8_t& states);
  // DI in use? ch 0..7 = DI1..DI8 (Digital tab). nullptr = all. A read reports
  // a channel switched off on the Digital tab as null (ACK) / 0 (Modbus reply).
  bool     (*diEnabled)(uint8_t ch);
};

void doCmdBegin(const DoCmdHw& hw);

// A message arrived on <base>/cmd (or from the serial "cmd" command).
// Safe to call from any task (esp-mqtt task, gsm task, loop): it only checks
// the frame and queues it; errors are answered at once.
void doCmdReceive(const char* payload, size_t len);

// Call from loop(): runs queued commands one at a time and sends their ACKs.
void doCmdService();

// Helpers (also used by the serial "crc" command)
uint16_t modbusCrc16(const uint8_t* p, size_t n);
size_t   hexToBytes(const char* s, uint8_t* out, size_t max);        // 0 = not hex
void     bytesToHex(const uint8_t* p, size_t n, char* out, size_t max);