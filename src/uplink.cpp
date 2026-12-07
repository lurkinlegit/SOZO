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

// Older secrets.h files may not have the GSM lines yet
#ifndef GSM_APN
#define GSM_APN  ""
#endif
#ifndef GSM_PIN
#define GSM_PIN  ""
#endif

// ---- GSM timing (check against the Neoway N706 hardware guide) ----
#define GSM_PWRKEY_MS      1200     // PWRKEY press length to switch the modem on
#define GSM_BOOT_MS        10000    // wait after power-on before talking to it
#define GSM_ATTACH_MS      120000   // max wait for network registration
#define GSM_BAUD           115200

// ----------------------------------------------------------------------------
//  State
// ----------------------------------------------------------------------------
static LinkMode   linkMode = LINK_ETH;
static char       deviceId[16];
static char       tTelemetry[96], tStatus[96], tInfo[96];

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

static const char* linkTag() {
  switch (linkMode) {
    case LINK_ETH:  return "eth";
    case LINK_WIFI: return "wifi";
    default:        return "gsm";
  }
}

static String localIp() {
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

const char* uplinkDeviceId() { return deviceId; }

// ----------------------------------------------------------------------------
//  MQTT (same for all three links)
// ----------------------------------------------------------------------------
static void publishOnline() {
  char msg[96];
  snprintf(msg, sizeof(msg), "{\"state\":\"online\",\"link\":\"%s\",\"fw\":\"%s\"}",
           linkTag(), FW_VERSION);
  esp_mqtt_client_publish(mqtt, tStatus, msg, 0, 1, 1);

  char info[192];
  snprintf(info, sizeof(info),
           "{\"ip\":\"%s\",\"signal_dbm\":%d,\"link\":\"%s\",\"fw\":\"%s\",\"heap\":%u}",
           localIp().c_str(), signalDbm(), linkTag(), FW_VERSION,
           (unsigned)ESP.getFreeHeap());
  esp_mqtt_client_publish(mqtt, tInfo, info, 0, 0, 1);
}

// Runs in the esp-mqtt task - keep it short.
static void onMqttEvent(void*, esp_event_base_t, int32_t id, void* data) {
  auto ev = (esp_mqtt_event_handle_t)data;
  switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
      mqttConnected = true;
      Serial.printf("[MQTT] connected as %s over %s\n", deviceId, linkTag());
      publishOnline();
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

  static const char lwt[] = "{\"state\":\"offline\"}";
  esp_mqtt_client_config_t cfg = {};
  cfg.broker.address.uri                  = MQTT_URI;
  cfg.credentials.username                = MQTT_USER;
  cfg.credentials.authentication.password = MQTT_PASS;
  cfg.credentials.client_id               = deviceId;
  cfg.session.keepalive                   = 60;
  cfg.session.last_will.topic             = tStatus;
  cfg.session.last_will.msg               = lwt;
  cfg.session.last_will.qos               = 1;
  cfg.session.last_will.retain            = 1;
  cfg.network.reconnect_timeout_ms        = 5000;

  mqtt = esp_mqtt_client_init(&cfg);
  if (!mqtt) { Serial.println(F("[MQTT] init failed")); return; }
  esp_mqtt_client_register_event(mqtt, MQTT_EVENT_ANY, onMqttEvent, nullptr);
  esp_mqtt_client_start(mqtt);
  mqttStarted = true;
  Serial.printf("[MQTT] connecting to %s ...\n", MQTT_URI);
}

static void onGotIp(const char* who) {
  haveIp = true;
  Serial.printf("[%s] got IP %s\n", who, localIp().c_str());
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
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.printf("[WIFI] connecting to \"%s\" ...\n", WIFI_SSID);
}

// ----------------------------------------------------------------------------
//  GSM (Neoway N706 over PPP)
// ----------------------------------------------------------------------------
static String modemCmd(const char* at, int timeoutMs = 1500) {
  String r = PPP.cmd(at, timeoutMs);
  r.trim();
  return r;
}

static void gsmDiagnostics() {
  Serial.printf("[GSM] ATI       : %s\n", modemCmd("ATI").c_str());
  Serial.printf("[GSM] SIM       : %s\n", modemCmd("AT+CPIN?").c_str());
  String csq = modemCmd("AT+CSQ");
  int p = csq.indexOf(':');
  if (p >= 0) gsmCsq = csq.substring(p + 1).toInt();
  Serial.printf("[GSM] signal    : %s  (%d dBm)\n", csq.c_str(), signalDbm());
  Serial.printf("[GSM] register  : %s\n", modemCmd("AT+CEREG?").c_str());
}

static void startGsm() {
  pinMode(PIN_GSM_PWRKEY, OUTPUT);
  pinMode(PIN_GSM_RESET, OUTPUT);
  digitalWrite(PIN_GSM_PWRKEY, LOW);    // GPIO HIGH = key pressed (via transistor)
  digitalWrite(PIN_GSM_RESET, LOW);     // GPIO HIGH = reset asserted (via transistor)

  if (strlen(GSM_APN) == 0)
    Serial.println(F("[GSM] WARNING: GSM_APN is empty in secrets.h"));

  PPP.setApn(GSM_APN);
  if (strlen(GSM_PIN)) PPP.setPin(GSM_PIN);
  PPP.setPins(PIN_GSM_TXD, PIN_GSM_RXD);   // no RTS/CTS on this board

  // The modem may still be on from before an ESP restart: try it first,
  // and only press PWRKEY if it does not answer (PWRKEY toggles on/off).
  gsm = G_BEGIN;
  gsmTries = 0;
  Serial.println(F("[GSM] starting modem ..."));
}

static void serviceGsm(uint32_t now) {
  switch (gsm) {
    case G_BEGIN:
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
  Serial.println(modemCmd(at, 5000));
}

// ----------------------------------------------------------------------------
//  Public
// ----------------------------------------------------------------------------
void uplinkBegin(LinkMode mode) {
  linkMode = mode;

  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(deviceId, sizeof(deviceId), "mlp-%02x%02x%02x", mac[3], mac[4], mac[5]);
  snprintf(tTelemetry, sizeof(tTelemetry), "%s/%s/telemetry", MQTT_PREFIX, deviceId);
  snprintf(tStatus,    sizeof(tStatus),    "%s/%s/status",    MQTT_PREFIX, deviceId);
  snprintf(tInfo,      sizeof(tInfo),      "%s/%s/info",      MQTT_PREFIX, deviceId);
  Serial.printf("[UPLINK] device %s, link %s, topics %s/%s/...\n",
                deviceId, linkTag(), MQTT_PREFIX, deviceId);

  Network.onEvent(onNetEvent);
  if (mode != LINK_WIFI) WiFi.mode(WIFI_OFF);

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

  // UTC timestamp once NTP has synced, otherwise main.cpp falls back to the RTC
  char ts[24];
  const char* tsp = nullptr;
  time_t t = time(nullptr);
  if (t > 1700000000) {
    struct tm g;
    gmtime_r(&t, &g);
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &g);
    tsp = ts;
  }

  static char json[1024];
  size_t n = buildTelemetryJson(json, sizeof(json), ++seq, linkTag(), tsp);
  int id = esp_mqtt_client_publish(mqtt, tTelemetry, json, n, 1, 0);
  if (id >= 0) published++; else failed++;
}

void uplinkPrintStatus() {
  static const char* gsmNames[] = { "off", "starting", "pwrkey", "booting",
                                    "registering", "data", "FAILED" };
  Serial.printf("device %s | link %s | IP %s | ", deviceId, linkTag(),
                haveIp ? localIp().c_str() : "none");
  if (linkMode == LINK_GSM) Serial.printf("modem %s | ", gsmNames[gsm]);
  if (linkMode != LINK_ETH) Serial.printf("signal %d dBm | ", signalDbm());
  Serial.printf("mqtt %s | sent %lu, failed %lu | topic %s\n",
                mqttConnected ? "connected" : "not connected",
                (unsigned long)published, (unsigned long)failed, tTelemetry);
}