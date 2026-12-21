// =============================================================================
//  Mach-Logic-Pro 1.0  -  Modbus RTU master on RS485 (ADM3485)
//  UART2: RX 17, TX 11, DE 18 (driven HIGH while transmitting)
//
//  What to read is set on the web page (Modbus tab) and saved in flash:
//    - the RS485 line: baud, data bits, parity, stop bits, poll interval, timeout
//    - up to MB_MAX_GROUPS register groups. Each group = one slave ID, one
//      register type, one data type, word order, multiplier, address style
//      and a list of addresses (e.g. "2008, 2026, 2129-2133").
//
//  Non-blocking: one request at a time, stepped from the Modbus FreeRTOS task
//  (main.cpp). Every address is read once per poll interval. All functions are
//  safe to call from other tasks (web server, loop): they share one lock. Results go into the MQTT "modbus" array, one
//  object per slave ID, keyed by the address exactly as the customer typed it:
//      "modbus":[{"id":10,"2008":231.5,"2026":229.8,"10021":1}]
//  null = no valid reply for that address.
// =============================================================================
#pragma once
#include <Arduino.h>

#define MB_MAX_GROUPS   8      // register groups
#define MB_MAX_ADDR     32     // addresses in one group
#define MB_MAX_POINTS   64     // addresses in all groups together

// Register type = the PLC prefix digit (0xxxx coils ... 4xxxx holding registers)
enum MbRegType  : uint8_t { MB_COIL = 0, MB_DISCRETE = 1, MB_INPUT = 3, MB_HOLDING = 4 };
enum MbDataType : uint8_t { MB_INT16 = 0, MB_UINT16, MB_INT32, MB_UINT32, MB_FLOAT32 };
// Order of the 4 bytes of a 32-bit value as they arrive (A = most significant)
enum MbWordOrder: uint8_t { MB_ABCD = 0, MB_CDAB, MB_BADC, MB_DCBA };

struct MbGroup {
  uint8_t  id;                 // slave ID 1-247
  uint8_t  regType;            // MbRegType
  uint8_t  dataType;           // MbDataType (ignored for coils / discrete inputs)
  uint8_t  wordOrder;          // MbWordOrder (32-bit types only)
  uint8_t  isPlc;              // 1 = PLC numbering (40001 / 1-based), 0 = raw wire address
  uint8_t  count;              // number of addresses used
  float    mf;                 // multiplying factor applied to the value (1 = none)
  uint32_t addr[MB_MAX_ADDR];  // addresses as typed (also the MQTT keys)
};

struct MbConfig {
  uint16_t version;
  uint32_t baud;
  uint8_t  dataBits;           // 7 or 8
  char     parity;             // 'N', 'E', 'O'
  uint8_t  stopBits;           // 1 or 2
  uint16_t pollMs;             // read everything every pollMs
  uint16_t timeoutMs;          // max wait for one reply
  uint8_t  groupCount;
  MbGroup  g[MB_MAX_GROUPS];
};

extern MbConfig gMb;           // active configuration

void     modbusBegin();                         // loads the saved config, opens the port
void     modbusService();                       // call often (Modbus task, every 1 ms)
bool     modbusApply(const MbConfig& c);        // validate, save to flash, use at once
void     modbusConfigReset();                   // back to the config.h defaults
const char* modbusCheck(const MbConfig& c);     // nullptr = OK, else a message for the user

// "modbus" array for the payload: [{"id":10,"2008":231.5,...}]. Returns length.
size_t   modbusJson(char* out, size_t len);   // value / null (no value) / "COM-ERROR" per address
// Configuration as JSON for the web page
String   modbusConfigJson();
// Blocking test read of a (not yet saved) config, for the web page's Test read
// button. Reads at most MB_MAX_ADDR addresses and stops after 15 s (stopped =
// true then). Returns a JSON array of results.
String   modbusTestRead(const MbConfig& c, bool& stopped);

uint32_t modbusOkCount();
uint32_t modbusErrCount();
void     modbusPrint();                         // serial "mb" command
void     modbusReadRaw(uint8_t id, uint16_t reg, uint8_t count);  // serial "mbread", blocking

// Helpers (also used by the web page code)
bool     modbusParseAddrList(const char* text, uint32_t* out, uint8_t max, uint8_t& n);
bool     modbusWireAddr(const MbGroup& g, uint32_t typed, uint16_t& wire);