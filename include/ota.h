// =============================================================================
//  Mach-Logic-Pro 1.0  -  Firmware update (OTA) from the web page
//
//  The Settings page sends firmware.bin as the raw body of POST /api/ota.
//  otaReceive() writes it into the other firmware slot (default_8MB.csv:
//  app0 / app1) while the running firmware keeps working. The board switches
//  to the new firmware only when ALL of these hold:
//    - the whole file arrived (size = Content-Length, no interruption)
//    - it is an ESP32 image (first byte 0xE9) built for the ESP32-S3 (chip id 9)
//    - it contains the Ficus-GW id "FICUSGW-FW-ID:<version>" (every Ficus-GW
//      firmware from this version on has it - other products' files are refused)
//    - the image check of the update library passes (checksum / hash)
//  Otherwise the upload is aborted and the old firmware stays active.
//  Settings (NVS), relay states and the web pages (LittleFS) are not touched.
// =============================================================================
#pragma once
#include <Arduino.h>
#include <esp_http_server.h>

#define OTA_MIN_SIZE  (100 * 1024)        // smaller cannot be a real firmware

// Receive + check + flash. nullptr = done (call restart), version filled in.
// Otherwise an error message for the page and the HTTP code to send.
const char* otaReceive(httpd_req_t* r, int& httpCode, char* version, size_t versionLen);

// "FICUSGW-FW-ID:<version>" of the running firmware (GET /api/ota)
const char* otaFirmwareId();