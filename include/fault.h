// =============================================================================
//  Mach-Logic-Pro 1.0  -  Fault register
//
//  One bit per board fault. The detectors (Modbus, analog, I2C expanders, RTC,
//  boot) report what they see; the LED task (status_led.cpp) shows the result
//  on LED2, the Status page lists it and MQTT sends it as "fault":<bits>.
//
//    bit  fault                                   LED2
//     0   RS485 COM-ERROR (a device not replying) 1 blink
//     1   ADC (MCP3208) not answering             2 blinks
//     2   DI/DO I2C expander (TCA6408)            3 blinks
//     3   RTC missing / time lost (coin cell)     4 blinks
//     8   repeated restarts                       steady ON
//     9   storage error (NVS / LittleFS)          steady ON
//    10   firmware rolled back (reserved)         steady ON
//
//  A detector reports every check with faultObserve(): the fault is raised only
//  after FAULT_*_RAISE bad checks in a row and cleared after the set number of
//  good ones, so a single glitch never lights the LED. Safe from any task.
//
//  "Ficus-GW LED fault indication" (the document) describes the whole scheme.
// =============================================================================
#pragma once
#include <stdint.h>
#include <stddef.h>

enum FaultId : uint8_t {
  FAULT_RS485    = 0,
  FAULT_ADC      = 1,
  FAULT_IOEXP    = 2,
  FAULT_RTC      = 3,
  FAULT_RESTARTS = 8,
  FAULT_STORAGE  = 9,
  FAULT_ROLLBACK = 10,
};
#define FAULT_BLINK_MASK   0x000Fu   // bits 0..3 = blink codes 1..4
#define FAULT_SYSTEM_MASK  0x0700u   // bits 8..10 = LED2 steady ON

// Counts bad / good checks in a row. feed() returns the debounced state.
struct FaultDebounce {
  uint8_t bad = 0, good = 0;
  bool    active = false;
  bool feed(bool isBad, uint8_t raiseN, uint8_t clearN) {
    if (isBad) { good = 0; if (bad < 255) bad++; if (bad >= raiseN) active = true; }
    else       { bad = 0;  if (good < 255) good++; if (good >= clearN) active = false; }
    return active;
  }
};

void        faultObserve(FaultId f, bool bad);   // one check result (debounced)
void        faultSet(FaultId f, bool on);        // set / clear at once
uint32_t    faultMask();                         // active bits (+ serial "fault test")
uint32_t    faultRealMask();                     // active bits without the test override
bool        faultActive(FaultId f);
const char* faultText(FaultId f);                // "RS485 COM-ERROR - a Modbus device does not reply"
size_t      faultJson(char* out, size_t len);    // ["RS485 COM-ERROR - ...", ...]  ([] = none)
void        faultTest(uint32_t mask);            // serial: force bits on (0 = off)
void        faultPrint();                        // serial "fault"

// Restarts: counter kept in flash across reboots.
//   abnormal restart (crash, watchdog, brownout) -> count + 1, anything else -> 0
uint8_t     faultNextRestartCount(uint8_t stored, bool abnormal);
void        faultBootBegin();                    // setup(): reset reason, counter, flash check
void        faultService(uint32_t nowMs);        // loop(): forget old restarts after a while