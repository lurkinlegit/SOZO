// =============================================================================
//  Mach-Logic-Pro 1.0  -  link mode selection (TEST BUILD)
//
//  BOOT button (SW2, GPIO0) cycles the uplink mode:
//      ETH  ->  WIFI  ->  GSM  ->  ETH ...
//  The new mode is applied (saved to flash) 3 s after the last press, so you
//  can step through the modes without each one being started.
//
//  LEDs:   ETH  : LED1 steady ON,  LED2 OFF
//          WIFI : LED1 blinking,   LED2 OFF
//          GSM  : LED1 OFF,        LED2 steady ON
//  While a new choice is pending, the pattern blinks fast.
//
//  NOTE: do not hold BOOT while powering up or pressing RESET (SW1) -
//        that puts the ESP32 into download mode.
// =============================================================================
#pragma once
#include <Arduino.h>

enum LinkMode : uint8_t { LINK_ETH = 0, LINK_WIFI = 1, LINK_GSM = 2 };

typedef void (*LinkModeCallback)(LinkMode newMode);

void        modeSelectBegin(LinkModeCallback onChange = nullptr);
void        modeSelectService();                 // call every loop()
LinkMode    modeSelectGet();                     // committed (active) mode
bool        modeSelectSet(LinkMode m);           // set + save now (serial command)
void        modeSelectStore(LinkMode m);         // save only (applied at next boot)
const char* linkModeName(LinkMode m);
bool        linkModeFromString(const char* s, LinkMode& out);
