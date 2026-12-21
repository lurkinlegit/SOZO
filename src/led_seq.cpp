// =============================================================================
//  Mach-Logic-Pro 1.0  -  LED pattern logic  (see led_seq.h)
// =============================================================================
#include "led_seq.h"
#include "fault.h"
#include "config.h"

void LedSeq::begin(uint32_t now) {
  t0 = now;
  started = true;
  phase = IDLE;
  code = 0;
}

// Next blink code to show after `after` (wraps round), 0 = none active
uint8_t LedSeq::nextCode(uint32_t faults, uint8_t after) {
  faults &= FAULT_BLINK_MASK;
  if (!faults) return 0;
  for (uint8_t c = after + 1; c <= 4; c++) if ((faults >> (c - 1)) & 1) return c;
  for (uint8_t c = 1; c <= 4; c++)         if ((faults >> (c - 1)) & 1) return c;
  return 0;
}

void LedSeq::step(uint32_t now, const LedInputs& in, bool& led1, bool& led2) {
  if (!started) begin(now);

  if (in.ota) {                                           // 1. firmware update
    bool a = ((now / LED_OTA_TOGGLE_MS) & 1) == 0;
    led1 = a; led2 = !a;
    phase = IDLE; code = 0;
    return;
  }
  if (now - t0 < LED_LAMP_TEST_MS) {                      // 2. lamp test
    led1 = led2 = true;
    return;
  }
  led1 = in.noInternet;                                   // 3. internet

  if (in.faults & FAULT_SYSTEM_MASK) {                    // 4. system fault
    led2 = true;
    phase = IDLE; code = 0;
    return;
  }

  // 5. blink codes
  for (int guard = 0; guard < 4; guard++) {               // a few phase changes per step at most
    switch (phase) {
      case IDLE: {
        uint8_t c = nextCode(in.faults, 0);
        if (!c) { led2 = false; code = 0; return; }       // 6. no fault
        code = c; blinks = 0; phase = ON; since = now;
        continue;
      }
      case ON:
        if (now - since < LED_BLINK_ON_MS) { led2 = true; return; }
        blinks++;
        since += LED_BLINK_ON_MS;
        if (blinks < code) { phase = OFF; continue; }
        {                                                 // code done: pause, then the next one
          uint8_t n = nextCode(in.faults, code);
          pauseMs = (n == 0 || n == code) ? LED_CODE_PAUSE_MS : LED_CYCLE_PAUSE_MS;
        }
        phase = PAUSE;
        continue;
      case OFF:
        if (now - since < LED_BLINK_OFF_MS) { led2 = false; return; }
        since += LED_BLINK_OFF_MS;
        phase = ON;
        continue;
      case PAUSE: {
        if (now - since < pauseMs) { led2 = false; return; }
        uint8_t n = nextCode(in.faults, code);            // faults may have changed meanwhile
        if (!n) { phase = IDLE; code = 0; led2 = false; return; }
        code = n; blinks = 0; phase = ON; since = now;
        continue;
      }
    }
  }
  led2 = phase == ON;
}