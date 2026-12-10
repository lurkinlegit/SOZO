// =============================================================================
//  Mach-Logic-Pro 1.0  -  Stage 2 uplink: network link + MQTT
//
//  The link is chosen by link mode (BOOT button / "mode" command):
//    ETH  : W5500 on HSPI (CLK 15, MISO 7, MOSI 6, CS 16, INT 5, RST 4), DHCP
//    WIFI : station mode, SSID/password from secrets.h
//    GSM  : Neoway N706 on UART1 (TX 2, RX 1), PWRKEY GPIO13, PPP data call,
//           APN from secrets.h
//  Only the selected link is started. Once it has an IP address, the same
//  MQTT client (esp-mqtt) connects and publishes.
//
//  One topic per board  (<prefix>/<group> from secrets.h, <deviceID> = MAC,
//  12 lowercase hex digits):
//    <prefix>/<group>/<deviceID>      QoS1, not retained, every 10 s (GSM 60 s)
//  e.g.  Org_sozo/Ficus-GW/98c377a1678c
//  No status / last-will topic: the back-end treats a board as offline when no
//  message has arrived for 3 publish intervals (30 s, GSM 180 s).
// =============================================================================
#pragma once
#include <Arduino.h>
#include "mode_select.h"

#define FW_VERSION        "0.2.0-dev"
#define PUBLISH_MS        10000          // telemetry interval, Ethernet / WiFi
#define PUBLISH_MS_GSM    60000          // telemetry interval, GSM (data costs)

void        uplinkBegin(LinkMode mode);  // call once in setup()
void        uplinkService();             // call every loop()
void        uplinkPrintStatus();         // serial "mqtt" command
void        uplinkModemCmd(const char* at);  // serial "at ..." command (GSM only)

// Identity / link details used in the telemetry message
const char* uplinkDeviceId();            // "98c377a1678c"
const char* uplinkMac();                 // "98:c3:77:a1:67:8c"
const char* uplinkLinkTag();             // "eth" / "wifi" / "gsm"
String      uplinkIp();                  // "" until the link has an address
const char* uplinkImei();                // GSM only, "" otherwise
const char* uplinkSimId();               // SIM ICCID, GSM only, "" otherwise
int         uplinkSigQ();                // 0..31, 99 = unknown / not applicable
const char* uplinkLocation();            // from settings (location)
const char* uplinkDeviceName();          // from settings (name)
bool        uplinkMqttConnected();
const char* uplinkDeviceType();          // from secrets.h (DEVICE_TYPE)

// Implemented in main.cpp: writes the telemetry JSON into buf, returns length.
size_t buildTelemetryJson(char* buf, size_t len, uint32_t seq);
