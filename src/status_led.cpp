// =============================================================================
//  Mach-Logic-Pro 1.0  -  LED1 / LED2 driver  (see status_led.h)
// =============================================================================
#include "status_led.h"
#include "board_pins.h"
#include "fault.h"
#include "led_seq.h"
#include "netcheck.h"

static LedSeq        seq;
static volatile bool otaOn = false;

void statusLedOta(bool on) { otaOn = on; }

static void ledTask(void*) {
  bool last1 = false, last2 = false, first = true;
  for (;;) {
    LedInputs in;
    in.faults     = faultMask();
    in.noInternet = netCheckState() == NET_DOWN;
    in.ota        = otaOn;
    bool l1, l2;
    seq.step(millis(), in, l1, l2);
    if (first || l1 != last1) digitalWrite(PIN_LED1, l1 ? HIGH : LOW);
    if (first || l2 != last2) digitalWrite(PIN_LED2, l2 ? HIGH : LOW);
    last1 = l1; last2 = l2; first = false;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void statusLedBegin() {
  pinMode(PIN_LED1, OUTPUT);
  pinMode(PIN_LED2, OUTPUT);
  digitalWrite(PIN_LED1, HIGH);              // lamp test starts at once
  digitalWrite(PIN_LED2, HIGH);
  seq.begin(millis());
  xTaskCreatePinnedToCore(ledTask, "led", 2048, nullptr, 1, nullptr, 0);
}