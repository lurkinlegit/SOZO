#include "uplink.h"
#include <WiFi.h>
#include <ETH.h>
#include <PPP.h>
#include <SPI.h>
#include <time.h>
#include "esp_mac.h"
#include "mqtt_client.h"
#include "board_pins.h"
#include "secrets.h"
#include "settings.h"

// Older secrets.h files may not have the GSM lines yet
#ifndef GSM_APN
#define GSM_APN  ""
#endif
#ifndef GSM_PIN
#define GSM_PIN  ""
#endif
#ifndef MQTT_GROUP
#define MQTT_GROUP       "Ficus-GW"
#endif
#ifndef DEVICE_NAME
#define DEVICE_NAME      "sozo"
#endif
#ifndef DEVICE_LOCATION
#define DEVICE_LOCATION  "Pune"
#endif
#ifndef DEVICE_TYPE
#define DEVICE_TYPE      "Ficus-GW"
#endif

// ---- GSM timing ----
// Neoway Cat.1 modules (N58 guide; confirm in the N706 hardware guide): PWRKEY_N
// low for > 1.8 s and < 3 s switches the module on; AT works ~5 s later.
// (A low pulse > 2 s while running switches it OFF, so we only press it when
// the modem does not answer AT.)
#define GSM_PWRKEY_MS      2000     // PWRKEY press length to switch the modem on
#define GSM_BOOT_MS        10000    // wait after power-on before talking to it
#define GSM_ATTACH_MS      120000   // max wait for network registration
#define GSM_BAUD           115200

// ----------------------------------------------------------------------------
//  State
// ----------------------------------------------------------------------------
static LinkMode   linkMode = LINK_ETH;
static char       deviceId[16];         // "98c377a1678c"
static char       macStr[20];           // "98:c3:77:a1:67:8c"
static char       tTelemetry[128];      // Org_sozo/Ficus_GW/<deviceID>

static esp_mqtt_client_handle_t mqtt = nullptr;
static volatile bool mqttConnected = false;
static volatile bool haveIp = false;
static bool       mqttStarted = false;
static bool       ntpStarted  = false;
static uint32_t   seq = 0;
static uint32_t   published = 0, failed = 0;

static SPIClass   ethSPI(HSPI);         // ADC uses FSPI; Ethernet gets its own bus

// GSM bring-up state machine
enum GsmState : uint8_t { G_OFF, G_BEGIN, G_PWRKEY, G_BOOT, G_ATTACH, G_DATA, G_FAILED };
static GsmState   gsm = G_OFF;
static uint32_t   gsmT = 0;
static uint8_t    gsmTries = 0;
static int        gsmCsq = 99;          // last AT+CSQ value (0-31, 99 = unknown)
static char       gsmImei[20]  = "";
static char       gsmIccid[24] = "";

const char* uplinkLinkTag() {
  switch (linkMode) {
    case LINK_ETH:  return "eth";
    case LINK_WIFI: return "wifi";
    default:        return "gsm";
  }
}

String uplinkIp() {
  if (!haveIp) return String("");
  switch (linkMode) {
    case LINK_ETH:  return ETH.localIP().toString();
    case LINK_WIFI: return WiFi.localIP().toString();
    default:        return PPP.localIP().toString();
  }
}

// WiFi: RSSI in dBm. GSM: CSQ converted to dBm. Ethernet: 0.
static int signalDbm() {
  if (linkMode == LINK_WIFI) return WiFi.RSSI();
  if (linkMode == LINK_GSM && gsmCsq >= 0 && gsmCsq <= 31) return -113 + 2 * gsmCsq;
  return 0;
}

// Signal quality on the GSM "CSQ" scale for every link: 0..31, 99 = unknown.
// WiFi RSSI is mapped onto the same scale (CSQ = (dBm + 113) / 2).
int uplinkSigQ() {
  if (linkMode == LINK_GSM)  return gsmCsq;
  if (linkMode == LINK_WIFI && WiFi.isConnected()) {
    int q = (WiFi.RSSI() + 113) / 2;
    return q < 0 ? 0 : (q > 31 ? 31 : q);
  }
  return 99;                                   // Ethernet: not applicable
}

const char* uplinkDeviceId()   { return deviceId; }
const char* uplinkMac()        { return macStr; }
const char* uplinkImei()       { return gsmImei; }
const char* uplinkSimId()      { return gsmIccid; }
const char* uplinkLocation()   { return gSet.location; }
const char* uplinkDeviceName() { return gSet.name; }
bool        uplinkMqttConnected() { return mqttConnected; }
const char* uplinkDeviceType() { return DEVICE_TYPE; }

// ----------------------------------------------------------------------------
//  MQTT (same for all three links)
// ----------------------------------------------------------------------------
// Runs in the esp-mqtt task - keep it short.
static void onMqttEvent(void*, esp_event_base_t, int32_t id, void* data) {
  auto ev = (esp_mqtt_event_handle_t)data;
  switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
      mqttConnected = true;
      Serial.printf("[MQTT] connected as %s over %s\n", deviceId, uplinkLinkTag());
      break;
    case MQTT_EVENT_DISCONNECTED:
      mqttConnected = false;
      Serial.println(F("[MQTT] disconnected (will retry)"));
      break;
    case MQTT_EVENT_ERROR:
      if (ev->error_handle && ev->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED)
        Serial.printf("[MQTT] connection refused, code %d (check user/password)\n",
                      ev->error_handle->connect_return_code);
      else
        Serial.println(F("[MQTT] error (network / broker unreachable?)"));
      break;
    default:
      break;
  }
}

static void startMqtt() {
  if (mqttStarted) return;

  esp_mqtt_client_config_t cfg = {};
  cfg.broker.address.uri                  = gSet.mqttUri;
  cfg.credentials.username                = gSet.mqttUser;
  cfg.credentials.authentication.password = gSet.mqttPass;
  cfg.credentials.client_id               = deviceId;
  cfg.session.keepalive                   = 60;
  cfg.network.reconnect_timeout_ms        = 5000;
  cfg.network.timeout_ms                  = 20000;  // weak WiFi / GSM: allow slow writes
  cfg.buffer.size                         = 2048;   // telemetry is ~0.45 KB
  cfg.buffer.out_size                     = 2048;

  mqtt = esp_mqtt_client_init(&cfg);
  if (!mqtt) { Serial.println(F("[MQTT] init failed")); return; }
  esp_mqtt_client_register_event(mqtt, MQTT_EVENT_ANY, onMqttEvent, nullptr);
  esp_mqtt_client_start(mqtt);
  mqttStarted = true;
  Serial.printf("[MQTT] connecting to %s ...\n", gSet.mqttUri);
}

static void onGotIp(const char* who) {
  haveIp = true;
  Serial.printf("[%s] got IP %s\n", who, uplinkIp().c_str());
  if (!ntpStarted) { configTime(0, 0, "pool.ntp.org", "time.google.com"); ntpStarted = true; }
  startMqtt();                         // esp-mqtt reconnects on its own after this
}

// ----------------------------------------------------------------------------
//  One event handler for all three links (core 3 "Network" events)
// ----------------------------------------------------------------------------
static void onNetEvent(arduino_event_id_t event) {
  switch (event) {
    // Ethernet
    case ARDUINO_EVENT_ETH_START:        ETH.setHostname(deviceId); break;
    case ARDUINO_EVENT_ETH_CONNECTED:    Serial.println(F("[ETH] cable connected")); break;
    case ARDUINO_EVENT_ETH_GOT_IP:       onGotIp("ETH"); break;
    case ARDUINO_EVENT_ETH_DISCONNECTED: haveIp = false; Serial.println(F("[ETH] cable disconnected")); break;
    case ARDUINO_EVENT_ETH_LOST_IP:      haveIp = false; Serial.println(F("[ETH] lost IP")); break;
    // WiFi
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:  onGotIp("WIFI"); break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      haveIp = false; Serial.println(F("[WIFI] disconnected (auto-reconnect)")); break;
    // GSM / PPP
    case ARDUINO_EVENT_PPP_CONNECTED:    Serial.println(F("[GSM] PPP connected")); break;
    case ARDUINO_EVENT_PPP_GOT_IP:       onGotIp("GSM"); break;
    case ARDUINO_EVENT_PPP_LOST_IP:      haveIp = false; Serial.println(F("[GSM] lost IP")); break;
    case ARDUINO_EVENT_PPP_DISCONNECTED: haveIp = false; Serial.println(F("[GSM] PPP disconnected")); break;
    default: break;
  }
}

// ----------------------------------------------------------------------------
//  Ethernet (W5500)
// ----------------------------------------------------------------------------
static void startEthernet() {
  ethSPI.begin(PIN_ETH_CLK, PIN_ETH_MISO, PIN_ETH_MOSI);
  if (ETH.begin(ETH_PHY_W5500, 1, PIN_ETH_CS, PIN_ETH_INT, PIN_ETH_RST, ethSPI))
    Serial.println(F("[ETH] W5500 started, waiting for cable + DHCP ..."));
  else
    Serial.println(F("[ETH] W5500 init FAILED - check SPI wiring / 25 MHz crystal / 3V3"));
}

// ----------------------------------------------------------------------------
//  WiFi
// ----------------------------------------------------------------------------
static void startWiFi() {
  WiFi.mode(WIFI_AP_STA);      // station + the configuration access point
  WiFi.setSleep(false);        // no modem power-save: avoids send timeouts (errno 119)
  WiFi.setAutoReconnect(true);
  WiFi.begin(gSet.wifiSsid, gSet.wifiPass);
  Serial.printf("[WIFI] connecting to \"%s\" ...\n", gSet.wifiSsid);
}

// ----------------------------------------------------------------------------
//  GSM (Neoway N706 over PPP)
// ----------------------------------------------------------------------------
static String modemCmd(const char* at, int timeoutMs = 1500) {
  String r = PPP.cmd(at, timeoutMs);
  r.trim();
  return r;
}

// Keep only the digits (and letters, for ICCIDs ending in F) of a modem reply
static void extractId(const String& r, char* out, size_t n, size_t minLen) {
  size_t k = 0;
  for (size_t i = 0; i < r.length() && k < n - 1; i++) {
    char c = r[i];
    if (isdigit((unsigned char)c) || (k >= 18 && isalpha((unsigned char)c))) out[k++] = c;
    else if (k >= minLen) break;          // stop after the first long number
    else k = 0;                           // short digit runs (e.g. "+CCID:") are dropped
  }
  out[k] = 0;
  if (k < minLen) out[0] = 0;
}

static void gsmDiagnostics() {
  Serial.printf("[GSM] ATI       : %s\n", modemCmd("ATI").c_str());
  extractId(modemCmd("AT+CGSN"), gsmImei, sizeof(gsmImei), 15);
  String cc = modemCmd("AT+CCID");
  if (cc.indexOf("ERROR") >= 0) cc = modemCmd("AT+ICCID");
  extractId(cc, gsmIccid, sizeof(gsmIccid), 18);
  Serial.printf("[GSM] IMEI      : %s\n", gsmImei[0] ? gsmImei : "(not read)");
  Serial.printf("[GSM] SIM ICCID : %s\n", gsmIccid[0] ? gsmIccid : "(not read)");
  Serial.printf("[GSM] SIM       : %s\n", modemCmd("AT+CPIN?").c_str());
  String csq = modemCmd("AT+CSQ");
  int p = csq.indexOf(':');
  if (p >= 0) gsmCsq = csq.substring(p + 1).toInt();
  Serial.printf("[GSM] signal    : %s  (%d dBm)\n", csq.c_str(), signalDbm());
  Serial.printf("[GSM] register  : %s\n", modemCmd("AT+CEREG?").c_str());
}

static void pppConfigure() {             // re-applied before every PPP.begin()
  PPP.setApn(gSet.apn);
  if (strlen(gSet.simPin)) PPP.setPin(gSet.simPin);
  PPP.setPins(PIN_GSM_TXD, PIN_GSM_RXD);   // no RTS/CTS on this board
}

static void startGsm() {
  pinMode(PIN_GSM_PWRKEY, OUTPUT);
  pinMode(PIN_GSM_RESET, OUTPUT);
  digitalWrite(PIN_GSM_PWRKEY, LOW);    // GPIO HIGH = key pressed (via transistor)
  digitalWrite(PIN_GSM_RESET, LOW);     // GPIO HIGH = reset asserted (via transistor)

  if (strlen(gSet.apn) == 0)
    Serial.println(F("[GSM] WARNING: APN is empty - set it on the web page"));

  // The modem may still be on from before an ESP restart: try it first,
  // and only press PWRKEY if it does not answer (PWRKEY toggles on/off).
  gsm = G_BEGIN;
  gsmTries = 0;
  Serial.println(F("[GSM] starting modem ..."));
}

static void serviceGsm(uint32_t now) {
  switch (gsm) {
    case G_BEGIN:
      pppConfigure();
      if (PPP.begin(PPP_MODEM_GENERIC, 1, GSM_BAUD)) {
        Serial.println(F("[GSM] modem answers AT"));
        gsmDiagnostics();
        gsm = G_ATTACH; gsmT = now;
      } else if (gsmTries < 2) {
        gsmTries++;
        PPP.end();
        Serial.printf("[GSM] no answer - pressing PWRKEY (try %u)\n", gsmTries);
        digitalWrite(PIN_GSM_PWRKEY, HIGH);
        gsm = G_PWRKEY; gsmT = now;
      } else {
        Serial.println(F("[GSM] modem not answering - check 3V8 supply, PWRKEY, UART"));
        gsm = G_FAILED;
      }
      break;

    case G_PWRKEY:
      if (now - gsmT >= GSM_PWRKEY_MS) {
        digitalWrite(PIN_GSM_PWRKEY, LOW);
        gsm = G_BOOT; gsmT = now;
      }
      break;

    case G_BOOT:
      if (now - gsmT >= GSM_BOOT_MS) gsm = G_BEGIN;
      break;

    case G_ATTACH: {
      static uint32_t lastPoll = 0;
      if (now - lastPoll < 2000) break;
      lastPoll = now;
      if (PPP.attached()) {
        Serial.println(F("[GSM] registered on network - starting PPP data call"));
        if (PPP.mode(ESP_MODEM_MODE_DATA)) gsm = G_DATA;
        else { Serial.println(F("[GSM] PPP data call FAILED (modem may not support PPP)")); gsm = G_FAILED; }
      } else if (now - gsmT >= GSM_ATTACH_MS) {
        Serial.println(F("[GSM] not registered after 120 s - check SIM, antenna, APN"));
        gsmDiagnostics();
        gsm = G_FAILED;
      }
      break;
    }

    default:
      break;   // G_DATA: PPP events take over; G_FAILED: use "at ..." to debug
  }
}

void uplinkModemCmd(const char* at) {
  if (linkMode != LINK_GSM)      { Serial.println(F("ERR at: link mode is not GSM")); return; }
  if (gsm == G_DATA)             { Serial.println(F("ERR at: modem is in PPP data mode")); return; }
  if (gsm != G_ATTACH && gsm != G_FAILED) { Serial.println(F("ERR at: modem not started yet")); return; }
  Serial.println(modemCmd(at, 5000).c_str());
}

// ----------------------------------------------------------------------------
//  Public
// ----------------------------------------------------------------------------
void uplinkBegin(LinkMode mode) {
  linkMode = mode;

  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(deviceId, sizeof(deviceId), "%02x%02x%02x%02x%02x%02x",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  snprintf(macStr, sizeof(macStr), "%02x:%02x:%02x:%02x:%02x:%02x",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  snprintf(tTelemetry, sizeof(tTelemetry), "%s/%s/%s",        MQTT_PREFIX, MQTT_GROUP, deviceId);
  Serial.printf("[UPLINK] device %s (MAC %s), link %s, topic %s\n",
                deviceId, macStr, uplinkLinkTag(), tTelemetry);

  Network.onEvent(onNetEvent);
  // WiFi radio: the configuration AP is started by webconfigBegin(); in WIFI
  // mode startWiFi() adds the station alongside it.

  switch (mode) {
    case LINK_ETH:  startEthernet(); break;
    case LINK_WIFI: startWiFi();     break;
    case LINK_GSM:  startGsm();      break;
  }
}

void uplinkService() {
  uint32_t now = millis();
  if (linkMode == LINK_GSM) serviceGsm(now);

  static uint32_t last = 0;
  uint32_t interval = (linkMode == LINK_GSM) ? PUBLISH_MS_GSM : PUBLISH_MS;
  if (!mqttConnected || (now - last) < interval) return;
  last = now;

  static char json[2048];
  size_t n = buildTelemetryJson(json, sizeof(json), ++seq);
  int id = esp_mqtt_client_publish(mqtt, tTelemetry, json, n, 1, 0);
  if (id >= 0) published++; else failed++;
}

void uplinkPrintStatus() {
  static const char* gsmNames[] = { "off", "starting", "pwrkey", "booting",
                                    "registering", "data", "FAILED" };
  Serial.printf("device %s | link %s | IP %s | ", deviceId, uplinkLinkTag(),
                haveIp ? uplinkIp().c_str() : "none");
  if (linkMode == LINK_GSM) Serial.printf("modem %s | ", gsmNames[gsm]);
  if (linkMode != LINK_ETH) Serial.printf("signal %d dBm | ", signalDbm());
  Serial.printf("mqtt %s | sent %lu, failed %lu | topic %s\n",
                mqttConnected ? "connected" : "not connected",
                (unsigned long)published, (unsigned long)failed, tTelemetry);
}
