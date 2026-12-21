// =============================================================================
//  Mach-Logic-Pro 1.0  -  Digital input / relay selection  (web page "Digital" tab)
//
//  Per channel DI1..DI8 and DO1..DO8: enabled on / off.
//    enabled  -> state shown on the Status page and sent to MQTT as 0 / 1
//    disabled -> not shown, not sent (the back-end sees no "DIn" / "DOn" key)
//  A disabled relay also refuses relay commands from the cloud (ACK ret 4).
//  The cloud can enable / disable DIs too: write 05 / 0F to 0x18..0x1F (do_cmd.h).
//
//  Stored in flash (NVS namespace "diocfg"), used at once - no restart.
//  Defaults (first boot, "factory"): DIO_DEFAULT_* in config.h.
// =============================================================================
#pragma once
#include <Arduino.h>

void        dioCfgLoad();                  // setup(): flash -> RAM (defaults if none)
bool        dioDiEnabled(uint8_t ch);      // ch 0..7 = DI1..DI8 (any task)
bool        dioDoEnabled(uint8_t ch);      // ch 0..7 = DO1..DO8 (any task)
// Store both masks (bit n = channel n+1). nullptr = OK, else a message for the web page.
const char* dioCfgSave(uint8_t diMask, uint8_t doMask);
void        dioCfgReset();                 // back to the defaults (serial "factory")
String      dioCfgJson();                  // {"di":[1,1,0,...],"do":[1,...]}
void        dioCfgPrint();                 // serial "dio"