// =============================================================================
//  secrets.example.h  -  TEMPLATE (this file is committed to Git)
//
//  1. Copy it:      cp include/secrets.example.h include/secrets.h
//  2. Fill in the real values in include/secrets.h
//  3. include/secrets.h is in .gitignore - it must never be committed.
// =============================================================================
#pragma once

// Everything below is a first-boot default. After that, the values saved on the
// web page (stored in flash) are used. "factory" on the serial console restores these.

// ---- WiFi (used when link mode = WIFI) ----
#define WIFI_SSID      "your-wifi-name"
#define WIFI_PASS      "your-wifi-password"

// ---- GSM (used when link mode = GSM) ----
#define GSM_APN        "your-operator-apn"   // from your SIM provider
#define GSM_PIN        ""                    // SIM PIN, "" if the SIM has none

// ---- MQTT broker ----
#define MQTT_URI       "mqtt://x.x.x.x:1883"   // use mqtts://...:8883 for TLS
#define MQTT_USER      "username"
#define MQTT_PASS      "password"

// Topic:  <MQTT_PREFIX>/<MQTT_GROUP>/<deviceID>   (one topic per board)
// e.g.    Org_sozo/Ficus-GW/98c377a1678c
#define MQTT_PREFIX    "Org_sozo"   // default; can be changed on the Settings page (Topic prefix)
#define MQTT_GROUP     "Ficus-GW"

// ---- Configuration access point (always on while powered) ----
// These are only the FIRST-BOOT defaults: change them on the web page
// (http://192.168.4.1 -> Settings), which stores them in flash.
#define AP_PASS        "ficus-gw-1234"   // WPA2 password, min 8 characters
#define ADMIN_PASS     "admin1234"       // settings page login, user "admin"

// ---- Identity fields in the telemetry message ----
#define DEVICE_LOCATION  "Pune"        // -> "location": "Pune"
#define DEVICE_NAME      "sozo"        // -> "name": "sozo"
#define DEVICE_TYPE      "Ficus-GW"    // -> "type": "Ficus-GW"

/* ---- AP credentials ---- */
#define AP_PASS "ficus-gw-1234"   // WPA2 password, min 8 characters
#define ADMIN_PASS "admin1234"       // settings page login, user "admin"