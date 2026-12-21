// =============================================================================
//  Mach-Logic-Pro 1.0  -  LED pattern logic (no hardware access, testable)
//
//  Turns "which faults are active, is there internet, is an update running"
//  into the two LED states, step by step. status_led.cpp calls step() every
//  10 ms and writes the result to the pins.
//
//  Priority (highest first):
//    1. firmware update   LED1 / LED2 alternate every LED_OTA_TOGGLE_MS
//    2. lamp test         both ON for LED_LAMP_TEST_MS after begin()
//    3. LED1              ON = no internet (always, apart from 1 and 2)
//    4. LED2 steady ON    a system fault (FAULT_SYSTEM_MASK)
//    5. LED2 blink code   N blinks, pause, ... for blink fault N (bits 0..3);
//                         several faults -> each code in turn, lowest first,
//                         LED_CYCLE_PAUSE_MS between different codes,
//                         LED_CODE_PAUSE_MS before the same code repeats.
//                         A code always plays to its end before it changes.
//    6. LED2 OFF          no fault
// =============================================================================
#pragma once
#include <stdint.h>

struct LedInputs {
  uint32_t faults;       // faultMask()
  bool     noInternet;   // netCheckState() == NET_DOWN
  bool     ota;          // firmware update running
};

class LedSeq {
public:
  void begin(uint32_t now);                                 // starts the lamp test
  void step(uint32_t now, const LedInputs& in, bool& led1, bool& led2);
  uint8_t playing() const { return code; }                  // code being shown (0 = none)

private:
  enum Phase : uint8_t { IDLE, ON, OFF, PAUSE };
  static uint8_t nextCode(uint32_t faults, uint8_t after);  // 0 = no blink fault
  uint32_t t0 = 0;          // lamp test start
  bool     started = false;
  Phase    phase = IDLE;
  uint8_t  code = 0;        // 1..4 while a code plays
  uint8_t  blinks = 0;      // blinks done in this code
  uint32_t since = 0;       // start of the current phase
  uint32_t pauseMs = 0;
};