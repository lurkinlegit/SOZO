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
//  Topics  (<prefix> from secrets.h, <id> = "mlp-" + last 3 MAC bytes):
//    <prefix>/<id>/telemetry   QoS1          I/O snapshot (10 s, GSM 60 s)
//    <prefix>/<id>/status      QoS1 retained "online" on connect, "offline" = last will
//    <prefix>/<id>/info        QoS0 retained IP, signal, link, firmware, heap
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
const char* uplinkDeviceId();

// Implemented in main.cpp: writes the telemetry JSON into buf, returns length.
// ts = UTC ISO time, or nullptr to use the RTC time.
size_t buildTelemetryJson(char* buf, size_t len, uint32_t seq,
                          const char* link, const char* ts);