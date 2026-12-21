// =============================================================================
//  Mach-Logic-Pro 1.0  -  LED1 / LED2 driver
//
//  The only code that writes the two LEDs. A small task (core 0) runs the
//  pattern logic (led_seq.cpp) every 10 ms with:
//    faults      fault.cpp       faultMask()
//    internet    netcheck.cpp    netCheckState() == NET_DOWN -> LED1 ON
//    update      webconfig.cpp   statusLedOta(true / false)
//  LED meanings: config.h "Fault LEDs" and the LED fault indication document.
// =============================================================================
#pragma once
#include <Arduino.h>

void statusLedBegin();          // setup(), first thing: starts the 1 s lamp test
void statusLedOta(bool on);     // firmware update running (alternating LEDs)