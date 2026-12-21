// =============================================================================
//  Mach-Logic-Pro 1.0  -  Internet check
//
//  Is the selected link (Ethernet / WiFi / GSM) really connected to the
//  internet? Checked NET_CHECK_FIRST_S after power-up (a link change restarts
//  the board, so also after every link change), then every NET_CHECK_PERIOD_S
//  (every NET_CHECK_RETRY_S while there is no internet). See config.h.
//
//    Ethernet / WiFi : DNS lookup of NET_CHECK_HOST + TCP connect to it
//                      (port NET_CHECK_PORT); if that fails, TCP connect to
//                      8.8.8.8:53. Either one answering = internet OK.
//    GSM             : the modem does its own networking (MQTT over AT commands),
//                      so internet OK = modem has a data connection AND MQTT is
//                      connected to the broker.
//
//  The result drives LED1 (steady ON = no internet, OFF = OK or not checked
//  yet) - the LEDs themselves are written only by status_led.cpp.
//
//  Runs in its own small task (core 0), so a slow check never holds up I/O,
//  Modbus, telemetry or relay commands.
// =============================================================================
#pragma once
#include <Arduino.h>
#include "mode_select.h"

enum NetState : uint8_t { NET_UNKNOWN = 0, NET_OK, NET_DOWN };

void        netCheckBegin(LinkMode mode);   // setup(), after uplinkBegin()
NetState    netCheckState();                // last result (any task)
uint32_t    netCheckAgeS();                 // seconds since the last check (0 = none yet)
const char* netStateName(NetState s);       // "ok" / "down" / "unknown"
void        netCheckNow();                  // serial "net": check again now
void        netCheckPrint();                // serial "net": show the last result
// Called (in the net task) after every successful check - main.cpp uses it to
// compare the RTC with internet time and correct it.
void        netCheckOnOk(void (*fn)());