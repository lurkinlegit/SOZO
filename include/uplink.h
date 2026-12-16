// =============================================================================
//  Mach-Logic-Pro 1.0  -  Stage 2 uplink: network link + MQTT
//
//  The link is chosen by link mode (BOOT button / "mode" command):
//    ETH  : W5500 on HSPI (CLK 15, MISO 7, MOSI 6, CS 16, INT 5, RST 4), DHCP
//    WIFI : station mode, SSID/password from secrets.h
//    GSM  : Neoway N706 on UART1 (TX IO1, RX IO2), PWRKEY GPIO13. The modem's
//           own internet (AT+XIIC) and MQTT client (AT+MQTT...) are used,
//           driven by AT commands from a "gsm" task. APN from settings.
//  Only the selected link is started. Ethernet / WiFi: once there is an IP
//  address, the ESP32's MQTT client (esp-mqtt) connects and publishes.
//  GSM: the gsm task logs the modem in and publishes with AT+MQTTPUBS.
//
//  One topic per board  (<prefix>/<group> from secrets.h, <deviceID> = MAC,
//  12 lowercase hex digits):
//    <prefix>/<group>/<deviceID>          telemetry, QoS1, not retained, every 10 s (GSM 60 s)
//    <prefix>/<group>/<deviceID>/cmd      relay commands from the cloud (subscribed, QoS1)
//    <prefix>/<group>/<deviceID>/cmd/ack  answers to them (do_cmd.h)
//  e.g.  Org_sozo/Ficus-GW/98c377a1678c
//  No status / last-will topic: the back-end treats a board as offline when no
//  message has arrived for 3 publish intervals (30 s, GSM 180 s).
// =============================================================================
#pragma once
#include <Arduino.h>
#include "mode_select.h"

#define FW_VERSION        "0.4.0-dev"
#define PUBLISH_MS        10000          // telemetry interval, Ethernet / WiFi
#define PUBLISH_MS_GSM    60000          // telemetry interval, GSM (data costs)

void        uplinkBegin(LinkMode mode);  // call once in setup()
void        uplinkService();             // call every loop()
void        uplinkPrintStatus();         // serial "mqtt" command
void        uplinkModemCmd(const char* at);  // serial "at ..." command (GSM only)
void        uplinkGsmProbe();                // serial "gsmprobe": AT on both pin orders, all bauds
void        uplinkGsmRaw(bool on);           // serial "gsmraw 1/0": print every line from the modem
void        uplinkPublishAck(const char* json);  // relay-command ACK -> <topic>/cmd/ack (any task)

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
#define TELEMETRY_MAX     3072           // payload buffer (64 Modbus values fit)
size_t buildTelemetryJson(char* buf, size_t len, uint32_t seq);
size_t buildAiScaledJson(char* buf, size_t len);   // web Status page only (main.cpp)