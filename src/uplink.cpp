#include "uplink.h"
#include <WiFi.h>
#include <ETH.h>
#include <SPI.h>
#include <time.h>
#include "esp_mac.h"
#include "mqtt_client.h"
#include "board_pins.h"
#include "secrets.h"
#include "settings.h"
#include "do_cmd.h"
#include <freertos/queue.h>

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

// ---- GSM (Neoway N706: the modem's own MQTT client, driven by AT commands) ----
// Same flow as the other board (tested 30 Nov). PWRKEY is pressed ONLY when the
// modem does not answer AT (a 2 s press while it is running switches it OFF).
#define GSM_BAUD           115200   // modem UART speed (the other board ran at 115200)
// Other fixed speeds the modem may have been saved at (AT+IPR=... + AT&W).
// A test sketch saved it at 4800 on this board. Tried before PWRKEY is pressed.
static const uint32_t GSM_BAUD_ALT[] = { 4800, 9600, 57600, 38400, 19200, 2400, 230400, 460800, 921600 };
#define GSM_AT_WAIT_MS     15000    // wait for "AT" -> OK before pressing PWRKEY
#define GSM_PWRKEY_MS      2000     // PWRKEY press length (GPIO HIGH = pressed, via Q13)
#define GSM_BOOT_WAIT_MS   30000    // wait for AT after pressing PWRKEY
#define GSM_SIM_WAIT_MS    60000    // wait for AT+CPIN? READY
#define GSM_REG_WAIT_MS    120000   // wait for network registration
#define GSM_DATA_WAIT_MS   60000    // wait for AT+XIIC? = 1
#define GSM_MQTT_WAIT_MS   35000    // wait for AT+MQTTCONN to finish
#define GSM_CHECK_MS       30000    // online: check signal + MQTT state this often

// ----------------------------------------------------------------------------
//  State
// ----------------------------------------------------------------------------
static LinkMode   linkMode = LINK_ETH;
static char       deviceId[16];         // "98c377a1678c"
static char       macStr[20];           // "98:c3:77:a1:67:8c"
static char       tTelemetry[128];      // <prefix>/Ficus-GW/<deviceID>, prefix from Settings
static char       tCmd[136];            // <tTelemetry>/cmd      relay commands from the cloud
static char       tAck[140];            // <tTelemetry>/cmd/ack  answers to them
#define ACK_JSON_MAX 200

static esp_mqtt_client_handle_t mqtt = nullptr;
static volatile bool mqttConnected = false;
static volatile bool haveIp = false;
static bool       mqttStarted = false;
static bool       ntpStarted  = false;
static uint32_t   seq = 0;
static uint32_t   published = 0, failed = 0;

static SPIClass   ethSPI(HSPI);         // ADC uses FSPI; Ethernet gets its own bus

// GSM: runs in its own task ("gsm", core 0) - see the GSM section below
enum GsmStep : uint8_t { S_OFF, S_WAKE, S_NETWORK, S_DATA, S_MQTT, S_ONLINE };
static volatile GsmStep gsmStep = S_OFF;
static int        gsmCsq = 99;          // last AT+CSQ value (0-31, 99 = unknown)
static char       gsmImei[20]  = "";
static char       gsmIccid[24] = "";
static char       gsmIp[20]    = "";

const char* uplinkLinkTag() {
  switch (linkMode) {
    case LINK_ETH:  return "eth";
    case LINK_WIFI: return "wifi";
    default:        return "gsm";
  }
}

bool uplinkHasIp() { return haveIp; }

String uplinkIp() {
  if (!haveIp) return String("");
  switch (linkMode) {
    case LINK_ETH:  return ETH.localIP().toString();
    case LINK_WIFI: return WiFi.localIP().toString();
    default:        return String(gsmIp);
  }
}

// WiFi: RSSI in dBm. GSM: CSQ converted to dBm. Ethernet: 0.
static int signalDbm() {
  if (linkMode == LINK_WIFI) return WiFi.RSSI();
  if (linkMode == LINK_GSM && gsmCsq >= 0 && gsmCsq <= 31) return -113 + 2 * gsmCsq;
  return 0;
}

int uplinkSignalDbm() { return signalDbm(); }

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
//  MQTT on the ESP32 (Ethernet and WiFi; GSM uses the modem's own MQTT)
// ----------------------------------------------------------------------------
// Runs in the esp-mqtt task - keep it short.
static void onMqttEvent(void*, esp_event_base_t, int32_t id, void* data) {
  auto ev = (esp_mqtt_event_handle_t)data;
  switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
      mqttConnected = true;
      Serial.printf("[MQTT] connected as %s over %s\n", deviceId, uplinkLinkTag());
      // (re)subscribe after every connect: clean session forgets subscriptions
      if (esp_mqtt_client_subscribe_single(mqtt, tCmd, 1) >= 0)
        Serial.printf("[MQTT] listening for relay commands on %s\n", tCmd);
      else
        Serial.println(F("[MQTT] subscribe to the command topic failed"));
      break;
    case MQTT_EVENT_DATA:
      // relay command; only whole messages (a command is far below one MQTT buffer)
      if (ev->topic_len == (int)strlen(tCmd) && !strncmp(ev->topic, tCmd, ev->topic_len)) {
        if (ev->current_data_offset == 0 && ev->data_len == ev->total_data_len)
          doCmdReceive(ev->data, ev->data_len);
        else
          Serial.println(F("[CMD] message too long - ignored"));
      }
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
  cfg.buffer.size                         = 2048;   // incoming
  cfg.buffer.out_size                     = TELEMETRY_MAX;   // telemetry: 0.5 KB, up to ~2 KB with 64 Modbus values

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
//  One event handler for Ethernet and WiFi (core 3 "Network" events)
// ----------------------------------------------------------------------------
static void onNetEvent(arduino_event_id_t event) {
  switch (event) {
    // Ethernet
    case ARDUINO_EVENT_ETH_START:        ETH.setHostname(deviceId); break;
    case ARDUINO_EVENT_ETH_CONNECTED:
      Serial.println(F("[ETH] cable connected"));
      if (gSet.ethStatic && !haveIp) onGotIp("ETH");          // static IP: no DHCP answer to wait for
      break;
    case ARDUINO_EVENT_ETH_GOT_IP:       if (!(gSet.ethStatic && haveIp)) onGotIp("ETH"); break;
    case ARDUINO_EVENT_ETH_DISCONNECTED: haveIp = false; Serial.println(F("[ETH] cable disconnected")); break;
    case ARDUINO_EVENT_ETH_LOST_IP:      haveIp = false; Serial.println(F("[ETH] lost IP")); break;
    // WiFi
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:  onGotIp("WIFI"); break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      haveIp = false; Serial.println(F("[WIFI] disconnected (auto-reconnect)")); break;
    // GSM: no ESP32 network events - the modem has its own internet + MQTT
    default: break;
  }
}

// ----------------------------------------------------------------------------
//  Ethernet (W5500)
// ----------------------------------------------------------------------------
static void startEthernet() {
  ethSPI.begin(PIN_ETH_CLK, PIN_ETH_MISO, PIN_ETH_MOSI);
  if (!ETH.begin(ETH_PHY_W5500, 1, PIN_ETH_CS, PIN_ETH_INT, PIN_ETH_RST, ethSPI)) {
    Serial.println(F("[ETH] W5500 init FAILED - check SPI wiring / 25 MHz crystal / 3V3"));
    return;
  }
  if (!gSet.ethStatic) {
    Serial.println(F("[ETH] W5500 started, waiting for cable + DHCP ..."));
    return;
  }
  // Static IP (Settings page). DNS empty = the gateway answers DNS.
  IPAddress ip, mask, gw, dns;
  ip.fromString(gSet.ethIp);
  mask.fromString(gSet.ethMask);
  gw.fromString(gSet.ethGw);
  if (!gSet.ethDns[0] || !dns.fromString(gSet.ethDns)) dns = gw;
  if (ETH.config(ip, gw, mask, dns))
    Serial.printf("[ETH] W5500 started, static IP %s / %s, gateway %s, DNS %s - waiting for cable ...\n",
                  gSet.ethIp, gSet.ethMask, gSet.ethGw, dns.toString().c_str());
  else
    Serial.println(F("[ETH] static IP could not be set - check the Ethernet settings"));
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
//  GSM (Neoway N706 - the modem's own internet + MQTT, driven by AT commands)
//
//  The ESP32 does not run TCP/IP or MQTT over GSM. A task ("gsm") talks to
//  the modem on UART1 and walks these steps:
//    1 WAKE     AT (115200, then 9600). No answer in 15 s -> PWRKEY 2 s,
//               wait up to 30 s for AT again.  Then ATE0, AT+CMEE=2 and a
//               few read-only commands for the log (ATI, GMR, IPR, MQTTMUX,
//               IMEI, ICCID).
//    2 NETWORK  AT+CPIN? = READY, then registered (CEREG / CGREG / CREG).
//    3 DATA     AT+CGDCONT=1,"IP","<APN>", AT+XIIC=1, wait AT+XIIC? = 1.
//    4 MQTT     AT+MQTTCONNPARAM="<id>","<user>","<pass>",
//               AT+MQTTCONN="<host>:<port>",1,60, AT+MQTTSTATE? = 1.
//    5 ONLINE   telemetry with AT+MQTTPUBS=0,1,"<topic>",<len> + raw JSON
//               after the '>' prompt (JSON has quotes, so the plain
//               AT+MQTTPUB="..." form cannot carry it).
//  On "+MQTTDISCONNED", a failed publish or a failed MQTTSTATE check it finds
//  out what was lost (AT? registration? data link?) and restarts from that
//  step, waiting 5, 10, 20, 40, 60 s between tries.
// ----------------------------------------------------------------------------
static HardwareSerial& mdm = Serial1;
static TaskHandle_t gsmTaskHandle = nullptr;
static uint32_t   gsmBaud = GSM_BAUD;
static uint8_t    gsmBackoff = 0;       // index into the retry waits
static volatile bool gsmLost = false;   // MQTT lost (URC / failed publish / state check)

// requests from loop() (serial commands, telemetry) - handled by the gsm task
static char          atReq[160];
static volatile bool atReqPending = false;
static volatile bool probeReq = false;
static char          txBuf[TELEMETRY_MAX];
static volatile size_t txLen = 0;
static volatile bool txPending = false;
static QueueHandle_t gsmAckQ = nullptr;           // relay-command ACKs for the gsm task

// GSM ACK handling. The N706 drops the MQTT link when a publish follows right
// after it delivered a message (seen on the board: "ERROR" + "+MQTTDISCONNED:
// Link Closed" ~100 ms after the command; Ethernet / WiFi are fine). So an ACK
// waits GSM_ACK_DELAY_MS after the last incoming message and after (re)connecting,
// and a failed ACK is kept and sent again after the reconnect (up to
// GSM_ACK_TRIES times). Serial "gsmack <ms> <qos>" changes delay / QoS for tests.
#define GSM_ACK_DELAY_MS   1500
#define GSM_ACK_QOS        1
#define GSM_ACK_TRIES      3
static volatile uint32_t gsmAckDelayMs = GSM_ACK_DELAY_MS;
static volatile uint8_t  gsmAckQos     = GSM_ACK_QOS;
static volatile uint32_t lastSubMs     = 0;     // millis() of the last message from the modem / login
static char              ackHeld[ACK_JSON_MAX]; // ACK waiting to be sent (gsm task only)
static bool              ackIsHeld = false;
static uint8_t           ackTries  = 0;

static char   lineBuf[600];
static size_t lineLen = 0;
static volatile bool gsmRaw = false;    // serial "gsmraw 1": print every line from the modem

// Reads one reply line (without CR/LF, empty lines skipped). false on timeout.
static bool readLine(uint32_t timeoutMs) {
  uint32_t t0 = millis();
  for (;;) {
    while (mdm.available()) {
      char c = (char)mdm.read();
      if (c == '\r') continue;
      if (c == '\n') {
        if (lineLen == 0) continue;
        lineBuf[lineLen] = 0; lineLen = 0;
        if (gsmRaw) Serial.printf("[RAW] %s\n", lineBuf);
        return true;
      }
      if (lineLen < sizeof(lineBuf) - 1) lineBuf[lineLen++] = c;
    }
    if (millis() - t0 >= timeoutMs) return false;
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

// Unsolicited lines the modem sends on its own. true = handled.
static bool handleUrc(const char* l) {
  if (!strncmp(l, "+MQTTDISCONNED", 14)) {
    mqttConnected = false; gsmLost = true;
    Serial.printf("[GSM] modem reports MQTT disconnected (%s)\n", l);
    return true;
  }
  // Message on a subscribed topic (relay command). The modem puts it on the
  // same line ("+MQTTSUB: ...,{...}") or on the next line: take the JSON
  // object from the first '{' to the last '}'.
  static bool subPending = false;
  bool sub = !strncmp(l, "+MQTTSUB:", 9);
  if (sub || (subPending && l[0] == '{')) {
    lastSubMs = millis();                               // hold ACKs back for a moment (see GSM_ACK_*)
    const char* a = strchr(l, '{');
    const char* b = strrchr(l, '}');
    if (a && b && b > a) { subPending = false; doCmdReceive(a, b - a + 1); }
    else if (sub) subPending = true;                    // payload follows on the next line
    return true;
  }
  return false;
}

static void drainUrcs() {
  // unknown lines the modem sends by itself are printed, so a new URC format
  // (e.g. a different name for incoming MQTT messages) shows up in the log
  while (readLine(0))
    if (!handleUrc(lineBuf) && strcmp(lineBuf, "OK")) Serial.printf("[GSM] modem says: %s\n", lineBuf);
}

// Sends one AT command and collects the reply up to OK / ERROR / timeout.
// reply gets the information lines (echo, OK and URCs are left out).
static bool at(const char* cmd, String* reply = nullptr, uint32_t timeoutMs = 2000) {
  drainUrcs();
  mdm.print(cmd);
  mdm.print("\r");
  if (reply) *reply = "";
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs) {
    if (!readLine(timeoutMs - (millis() - t0))) break;
    const char* l = lineBuf;
    if (!strcmp(l, cmd)) continue;                   // echo (before ATE0)
    if (!strcmp(l, "OK")) return true;
    bool err = !strcmp(l, "ERROR") || !strncmp(l, "+CME ERROR", 10) || !strncmp(l, "+CMS ERROR", 10);
    if (!err && handleUrc(l)) continue;
    if (reply) { if (reply->length()) *reply += " | "; *reply += l; }
    if (err) return false;
  }
  if (reply && !reply->length()) *reply = "(no reply)";
  return false;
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

// Value after "+XXX:" as an int ("+MQTTSTATE: 1" -> 1), -1 if missing
static int replyInt(const String& r) {
  int p = r.indexOf(':');
  return p < 0 ? -1 : r.substring(p + 1).toInt();
}

// ---- network time (GSM): AT+CCLK? -> "yy/MM/dd,hh:mm:ss+zz" (local time, zz =
// quarter hours from UTC). Only valid when the operator sends its time (NITZ):
// a modem without it reports a date before 2025, which is ignored.
static volatile uint32_t gsmTimeEpoch = 0;   // UTC seconds at gsmTimeMs, 0 = unknown
static volatile uint32_t gsmTimeMs    = 0;

static int32_t civilDays(int y, unsigned m, unsigned d) {      // days since 1970-01-01
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int32_t)doe - 719468;
}

// "+CCLK: \"25/12/19,16:50:12+22\"" -> Unix seconds UTC; 0 if missing / not plausible
uint32_t parseCclk(const char* r) {
  const char* q = strchr(r, '"');
  if (!q) return 0;
  int Y, M, D, h, m, s, tz = 0;
  char sign = '+';
  int n = sscanf(q + 1, "%d/%d/%d,%d:%d:%d%c%d", &Y, &M, &D, &h, &m, &s, &sign, &tz);
  if (n < 6) return 0;
  if (Y < 100) Y += (Y >= 70) ? 1900 : 2000;              // "70/01/01" = modem default, 1970
  if (Y < 2025 || Y > 2099 || M < 1 || M > 12 || D < 1 || D > 31 || h > 23 || m > 59 || s > 59) return 0;
  int32_t t = civilDays(Y, M, D) * 86400 + h * 3600 + m * 60 + s;
  if (n == 8) t -= (sign == '-' ? -1 : 1) * tz * 15 * 60;        // local -> UTC
  return (uint32_t)t;
}

static void readNetTime() {
  String r;
  if (!at("AT+CCLK?", &r)) return;
  uint32_t t = parseCclk(r.c_str());
  if (!t) return;
  gsmTimeMs    = millis();
  gsmTimeEpoch = t;
}

uint32_t uplinkNetworkTime() {
  uint32_t t = gsmTimeEpoch;
  if (linkMode != LINK_GSM || !t) return 0;
  return t + (millis() - gsmTimeMs) / 1000;
}

static void readCsq() {
  String r;
  if (at("AT+CSQ", &r)) gsmCsq = replyInt(r);
}

static bool registeredBy(const char* cmd) {
  String r;
  if (!at(cmd, &r)) return false;
  int c = r.indexOf(',');                            // "+CEREG: 0,1" -> stat after the comma
  if (c < 0) return false;
  int s = r.substring(c + 1).toInt();
  return s == 1 || s == 5;                           // 1 = home, 5 = roaming
}
static bool registered() {
  return registeredBy("AT+CEREG?") || registeredBy("AT+CGREG?") || registeredBy("AT+CREG?");
}

static bool dataLinkUp() {                           // "+XIIC:    1, 10.12.34.56"
  String r;
  if (!at("AT+XIIC?", &r)) return false;
  int p = r.indexOf(':');
  if (p < 0) return false;
  String v = r.substring(p + 1); v.trim();
  if (!v.startsWith("1")) return false;
  int c = v.indexOf(',');
  if (c >= 0) { String ip = v.substring(c + 1); ip.trim(); strlcpy(gsmIp, ip.c_str(), sizeof(gsmIp)); }
  return true;
}

static bool mqttStateOk() {
  String r;
  return at("AT+MQTTSTATE?", &r) && replyInt(r) == 1;
}

// "at ..." typed on the serial console, run between steps
static void serviceRequests() {
  if (!atReqPending) return;
  String r;
  bool ok = at(atReq, &r, 10000);
  Serial.printf("%s\n%s\n", r.c_str(), ok ? "OK" : "ERROR");
  atReqPending = false;
}

// Waits ms while still answering serial "at" requests. false if a probe was asked for.
static bool gsmWait(uint32_t ms) {
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    if (probeReq) return false;
    serviceRequests();
    drainUrcs();
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  return true;
}

// ---- step 1: wake ----
static bool modemAnswers(uint32_t baud, uint32_t waitMs) {
  mdm.end();
  mdm.setRxBufferSize(2048);
  mdm.begin(baud, SERIAL_8N1, PIN_GSM_RXD, PIN_GSM_TXD);
  lineLen = 0;
  uint32_t t0 = millis();
  do {
    if (at("AT", nullptr, 500)) { gsmBaud = baud; return true; }
    if (probeReq) return false;
  } while (millis() - t0 < waitMs);
  return false;
}

// 115200 first (waitMs), then every other speed briefly
static bool modemAnswersAnyBaud(uint32_t waitMs) {
  if (modemAnswers(GSM_BAUD, waitMs)) return true;
  for (uint32_t b : GSM_BAUD_ALT) {
    if (probeReq) return false;
    if (modemAnswers(b, 1500)) return true;
  }
  return false;
}

// The modem answered at another speed: set it to GSM_BAUD and save that.
// After AT+IPR's OK the modem switches at once, so AT&W is sent at the new speed.
static void restoreModemBaud() {
  if (gsmBaud == GSM_BAUD) return;
  uint32_t old = gsmBaud;
  char cmd[24];
  snprintf(cmd, sizeof(cmd), "AT+IPR=%lu", (unsigned long)GSM_BAUD);
  if (!at(cmd, nullptr, 2000)) {
    Serial.printf("[GSM] could not change the modem speed - staying at %lu baud\n", (unsigned long)old);
    return;
  }
  vTaskDelay(pdMS_TO_TICKS(100));
  if (modemAnswers(GSM_BAUD, 3000) && at("AT&W", nullptr, 3000)) {
    Serial.printf("[GSM] modem speed changed %lu -> %lu baud and saved (AT+IPR, AT&W)\n",
                  (unsigned long)old, (unsigned long)GSM_BAUD);
  } else if (modemAnswers(old, 2000)) {
    Serial.printf("[GSM] modem did not take %lu baud - staying at %lu\n", (unsigned long)GSM_BAUD, (unsigned long)old);
  }
}

static bool stepWake() {
  Serial.printf("[GSM] waking modem (AT at %lu baud, then other speeds) ...\n", (unsigned long)GSM_BAUD);
  if (modemAnswersAnyBaud(GSM_AT_WAIT_MS)) {
    Serial.printf("[GSM] modem answers AT at %lu baud\n", (unsigned long)gsmBaud);
  } else {
    if (probeReq) return false;
    Serial.println(F("[GSM] no answer - pressing PWRKEY"));
    digitalWrite(PIN_GSM_PWRKEY, HIGH);                 // GPIO HIGH = key pressed (via Q13)
    vTaskDelay(pdMS_TO_TICKS(GSM_PWRKEY_MS));
    digitalWrite(PIN_GSM_PWRKEY, LOW);
    if (modemAnswersAnyBaud(GSM_BOOT_WAIT_MS)) {
      Serial.printf("[GSM] modem answers AT at %lu baud (after PWRKEY)\n", (unsigned long)gsmBaud);
    } else {
      Serial.println(F("[GSM] modem not answering AT - check the UART path (U16), PWRKEY, 3V8; try 'gsmprobe'"));
      return false;
    }
  }
  restoreModemBaud();

  // basic setup + read-only information for the log
  at("ATE0");                                            // no echo: the password never comes back
  at("AT+CMEE=2");                                       // readable error replies
  String r;
  at("ATI", &r);         Serial.printf("[GSM] modem     : %s\n", r.c_str());
  at("AT+GMR", &r);      Serial.printf("[GSM] firmware  : %s\n", r.c_str());
  at("AT+IPR?", &r);     Serial.printf("[GSM] baud      : %s\n", r.c_str());
  at("AT+MQTTMUX?", &r); Serial.printf("[GSM] mqtt mux  : %s\n", r.c_str());
  at("AT+CGSN", &r);     extractId(r, gsmImei, sizeof(gsmImei), 15);
  if (!at("AT+CCID", &r)) at("AT+ICCID", &r);
  extractId(r, gsmIccid, sizeof(gsmIccid), 18);
  Serial.printf("[GSM] IMEI      : %s\n", gsmImei[0] ? gsmImei : "(not read)");
  Serial.printf("[GSM] SIM ICCID : %s\n", gsmIccid[0] ? gsmIccid : "(not read)");
  return true;
}

// ---- step 2: SIM + mobile network ----
static bool stepNetwork() {
  String r;
  uint32_t t0 = millis();
  bool pinSent = false;
  for (;;) {
    at("AT+CPIN?", &r);
    if (r.indexOf("READY") >= 0) break;
    if (r.indexOf("SIM PIN") >= 0 && strlen(gSet.simPin) && !pinSent) {
      char c[40];
      snprintf(c, sizeof(c), "AT+CPIN=\"%s\"", gSet.simPin);
      at(c, nullptr, 5000);
      pinSent = true;
    }
    if (millis() - t0 > GSM_SIM_WAIT_MS) {
      Serial.printf("[GSM] SIM not ready: %s - check the SIM card / PIN\n", r.c_str());
      return false;
    }
    if (!gsmWait(1000)) return false;
  }
  Serial.println(F("[GSM] SIM ready"));

  t0 = millis();
  uint32_t lastLog = 0;
  for (;;) {
    readCsq();
    if (registered()) break;
    if (millis() - t0 > GSM_REG_WAIT_MS) {
      Serial.printf("[GSM] not registered after %lu s (signal %d dBm) - check antenna, SIM plan, coverage\n",
                    (unsigned long)(GSM_REG_WAIT_MS / 1000), signalDbm());
      return false;
    }
    if (millis() - lastLog >= 10000) {
      lastLog = millis();
      Serial.printf("[GSM] waiting for network ... signal %d dBm (CSQ %d)\n", signalDbm(), gsmCsq);
    }
    if (!gsmWait(2000)) return false;
  }
  Serial.printf("[GSM] registered on network, signal %d dBm (CSQ %d)\n", signalDbm(), gsmCsq);
  return true;
}

// ---- step 3: data link ----
static bool stepData() {
  if (dataLinkUp()) {
    haveIp = true;
    Serial.printf("[GSM] data link already up, IP %s\n", gsmIp);
    return true;
  }
  if (strlen(gSet.apn) == 0)
    Serial.println(F("[GSM] WARNING: APN is empty - set it on the web page"));
  char c[96];
  snprintf(c, sizeof(c), "AT+CGDCONT=1,\"IP\",\"%s\"", gSet.apn);
  String r;
  if (!at(c, &r)) Serial.printf("[GSM] set APN: %s\n", r.c_str());   // continue anyway
  Serial.printf("[GSM] opening data link (APN \"%s\") ...\n", gSet.apn);
  at("AT+XIIC=1", &r, 10000);
  uint32_t t0 = millis();
  while (millis() - t0 < GSM_DATA_WAIT_MS) {
    if (dataLinkUp()) {
      haveIp = true;
      Serial.printf("[GSM] got IP %s\n", gsmIp);
      return true;
    }
    if (!gsmWait(2000)) return false;
  }
  Serial.println(F("[GSM] data link did not come up in 60 s - check the APN and the SIM's data plan"));
  return false;
}

// ---- step 4: MQTT login ----
// gSet.mqttUri "mqtt://host:port" -> host, port
static bool brokerHostPort(char* host, size_t n, int& port) {
  const char* u = gSet.mqttUri;
  if (!strncmp(u, "mqtts://", 8)) {
    Serial.println(F("[GSM] mqtts:// (TLS) is not supported on GSM yet - use mqtt://"));
    return false;
  }
  const char* p = strstr(u, "://");
  p = p ? p + 3 : u;
  strlcpy(host, p, n);
  char* slash = strchr(host, '/'); if (slash) *slash = 0;
  port = 1883;
  char* colon = strchr(host, ':');
  if (colon) { *colon = 0; port = atoi(colon + 1); }
  return host[0] != 0;
}

static bool stepMqtt() {
  char host[80]; int port;
  if (!brokerHostPort(host, sizeof(host), port)) {
    Serial.printf("[GSM] bad MQTT broker address \"%s\"\n", gSet.mqttUri);
    return false;
  }
  at("AT+MQTTDISCONN", nullptr, 3000);                    // drop a stale session, result ignored

  static char cmd[256];
  String r;
  snprintf(cmd, sizeof(cmd), "AT+MQTTCONNPARAM=\"%s\",\"%s\",\"%s\"", deviceId, gSet.mqttUser, gSet.mqttPass);
  if (!at(cmd, &r, 3000)) {                              // reply never contains the password (ATE0)
    Serial.printf("[GSM] MQTT login settings refused: %s\n", r.c_str());
    return false;
  }
  Serial.printf("[GSM] connecting to MQTT %s:%d as %s (user \"%s\", password ****) ...\n",
                host, port, deviceId, gSet.mqttUser);
  snprintf(cmd, sizeof(cmd), "AT+MQTTCONN=\"%s:%d\",1,60", host, port);   // clean session, keep-alive 60 s
  if (!at(cmd, &r, GSM_MQTT_WAIT_MS)) {
    Serial.printf("[GSM] MQTT connect failed: %s\n", r.c_str());
    return false;
  }
  bool up = false;                                       // the modem may finish the login after OK
  for (uint8_t i = 0; i < 10 && !(up = mqttStateOk()); i++)
    if (!gsmWait(1000)) return false;
  if (!up) {
    Serial.println(F("[GSM] MQTT connect: AT+MQTTSTATE? is not 1 after 10 s - check broker address / user / password"));
    return false;
  }
  gsmLost = false;
  mqttConnected = true;
  readNetTime();
  lastSubMs = millis();                                  // first ACK after a login also waits
  Serial.printf("[MQTT] connected as %s over gsm\n", deviceId);

  // relay commands from the cloud (clean session: subscribe after every login)
  snprintf(cmd, sizeof(cmd), "AT+MQTTSUB=\"%s\",1", tCmd);
  if (at(cmd, &r, 10000)) Serial.printf("[MQTT] listening for relay commands on %s\n", tCmd);
  else Serial.printf("[GSM] subscribe to %s failed: %s - relay commands will not arrive\n", tCmd, r.c_str());
  return true;
}

// ---- step 5: publish ----
static bool gsmPublish(const char* topic, const char* data, size_t n, uint8_t qos = 1) {
  drainUrcs();
  char cmd[200];
  snprintf(cmd, sizeof(cmd), "AT+MQTTPUBS=0,%u,\"%s\",%u", (unsigned)qos, topic, (unsigned)n);  // retain 0
  mdm.print(cmd);
  mdm.print("\r");

  // wait for the '>' prompt (it has no line end)
  uint32_t t0 = millis();
  bool prompt = false;
  lineLen = 0;
  while (!prompt && millis() - t0 < 5000) {
    while (mdm.available()) {
      char c = (char)mdm.read();
      if (c == '>') { prompt = true; break; }
      if (c == '\r') continue;
      if (c == '\n') {
        lineBuf[lineLen] = 0;
        if (lineLen) {
          if (!strcmp(lineBuf, "ERROR") || !strncmp(lineBuf, "+CME ERROR", 10)) {
            Serial.printf("[GSM] publish refused: %s\n", lineBuf);
            lineLen = 0;
            return false;
          }
          handleUrc(lineBuf);
        }
        lineLen = 0;
      } else if (lineLen < sizeof(lineBuf) - 1) lineBuf[lineLen++] = c;
    }
    if (!prompt) vTaskDelay(pdMS_TO_TICKS(5));
  }
  lineLen = 0;
  if (!prompt) { Serial.println(F("[GSM] publish: no '>' prompt from the modem")); return false; }

  mdm.write((const uint8_t*)data, n);
  t0 = millis();
  while (millis() - t0 < 15000) {
    if (!readLine(15000 - (millis() - t0))) break;
    if (!strcmp(lineBuf, "OK")) return true;
    if (!strcmp(lineBuf, "ERROR") || !strncmp(lineBuf, "+CME ERROR", 10) || strstr(lineBuf, "Timeout")) {
      Serial.printf("[GSM] publish failed: %s\n", lineBuf);
      return false;
    }
    handleUrc(lineBuf);
  }
  Serial.println(F("[GSM] publish: no OK from the modem"));
  return false;
}

// ---- serial "gsmprobe": find out how the modem is wired and at what speed ----
// Sends "AT" with both pin arrangements at the common baud rates and prints
// every byte that comes back. Takes about 15 s. GSM start-up resumes after it.
static void runProbe() {
  mdm.end();
  delay(200);
  static const uint32_t bauds[] = { 115200, 4800, 9600, 57600, 38400, 19200, 2400, 230400, 460800, 921600 };
  static const uint8_t  pins[2][2] = { { PIN_GSM_TXD, PIN_GSM_RXD }, { PIN_GSM_RXD, PIN_GSM_TXD } };
  bool any = false;
  Serial.println(F("[PROBE] sending AT to the modem - every arrangement and speed:"));
  for (uint8_t p = 0; p < 2; p++) {
    for (uint8_t b = 0; b < sizeof(bauds) / sizeof(bauds[0]); b++) {
      mdm.begin(bauds[b], SERIAL_8N1, pins[p][1] /*rx*/, pins[p][0] /*tx*/);
      delay(50);
      while (mdm.available()) mdm.read();
      String got;
      for (uint8_t t = 0; t < 3 && got.indexOf("OK") < 0; t++) {   // 3 tries (auto-baud modems need a few)
        mdm.print("AT\r");
        uint32_t t0 = millis();
        while (millis() - t0 < 300) {
          while (mdm.available()) { char c = (char)mdm.read(); if (got.length() < 60) got += c; }
          delay(2);
        }
      }
      mdm.end();
      Serial.printf("[PROBE] TX=IO%u RX=IO%u %6lu baud : ", pins[p][0], pins[p][1], (unsigned long)bauds[b]);
      if (!got.length()) { Serial.println(F("nothing")); continue; }
      any = true;
      for (size_t i = 0; i < got.length(); i++) {
        char c = got[i];
        if (c == '\r') Serial.print("\\r"); else if (c == '\n') Serial.print("\\n");
        else if (c >= 32 && c < 127) Serial.print(c); else Serial.printf("<%02X>", (uint8_t)c);
      }
      Serial.println(got.indexOf("OK") >= 0 ? "   <-- MODEM ANSWERS" : "");
    }
  }
  Serial.println(any ? F("[PROBE] done - send this whole list")
                     : F("[PROBE] no reply at all - check U16 (TXS0102) and the modem UART"));
  Serial.println(F("[PROBE] GSM start-up restarts from step 1"));
}

// After a failure: find the first thing that is not working any more
static GsmStep gsmDiagnose() {
  if (!at("AT", nullptr, 1000) && !at("AT", nullptr, 1000)) return S_WAKE;
  if (!registered()) return S_NETWORK;
  if (!dataLinkUp()) { haveIp = false; return S_DATA; }
  return S_MQTT;
}

static void gsmRetry(const char* what) {
  static const uint16_t waitS[] = { 5, 10, 20, 40, 60 };
  uint16_t s = waitS[gsmBackoff];
  if (gsmBackoff < sizeof(waitS) / sizeof(waitS[0]) - 1) gsmBackoff++;
  mqttConnected = false;
  Serial.printf("[GSM] %s failed - retrying in %u s\n", what, s);
  if (!gsmWait(s * 1000UL)) return;                    // probe requested
  gsmStep = gsmDiagnose();
}

static void gsmTask(void*) {
  uint32_t lastCheck = 0;
  gsmStep = S_WAKE;
  for (;;) {
    if (probeReq) {
      mqttConnected = false; haveIp = false;
      runProbe();
      probeReq = false;
      gsmBackoff = 0;
      gsmStep = S_WAKE;
    }
    serviceRequests();

    switch (gsmStep) {
      case S_WAKE:
        if (stepWake()) gsmStep = S_NETWORK;
        else if (!probeReq) gsmRetry("modem wake-up");
        break;
      case S_NETWORK:
        if (stepNetwork()) gsmStep = S_DATA;
        else if (!probeReq) gsmRetry("SIM / network");
        break;
      case S_DATA:
        if (stepData()) gsmStep = S_MQTT;
        else if (!probeReq) gsmRetry("data link");
        break;
      case S_MQTT:
        if (stepMqtt()) { gsmStep = S_ONLINE; gsmBackoff = 0; lastCheck = millis(); }
        else if (!probeReq) gsmRetry("MQTT login");
        break;

      case S_ONLINE: {
        // relay-command ACK: one at a time, GSM_ACK_DELAY_MS after the last incoming
        // message; a failed one is kept and sent again after the reconnect
        if (!ackIsHeld && gsmAckQ && xQueueReceive(gsmAckQ, ackHeld, 0) == pdTRUE) { ackIsHeld = true; ackTries = 0; }
        if (ackIsHeld && millis() - lastSubMs >= gsmAckDelayMs) {
          if (gsmPublish(tAck, ackHeld, strlen(ackHeld), gsmAckQos)) {
            Serial.printf("[GSM] ACK sent %s%s\n", ackHeld, ackTries ? " (after reconnect)" : "");
            ackIsHeld = false;
          } else if (++ackTries >= GSM_ACK_TRIES) {
            Serial.printf("[GSM] ACK %s not sent after %u tries - dropped\n", ackHeld, (unsigned)ackTries);
            ackIsHeld = false;
          } else {
            Serial.printf("[GSM] ACK publish failed - kept, sent again after reconnect (try %u of %u)\n",
                          (unsigned)ackTries, (unsigned)GSM_ACK_TRIES);
            if (!mqttStateOk()) gsmLost = true;
          }
        }
        if (txPending) {
          bool ok = gsmPublish(tTelemetry, txBuf, txLen);
          if (ok) published++; else failed++;
          txPending = false;
          if (!ok && !mqttStateOk()) gsmLost = true;
        }
        drainUrcs();
        if (millis() - lastCheck >= GSM_CHECK_MS) {
          lastCheck = millis();
          readCsq();
          readNetTime();                                 // for the RTC check (netcheck.cpp)
          if (!mqttStateOk()) gsmLost = true;
        }
        if (gsmLost) {
          mqttConnected = false;
          gsmLost = false;
          Serial.println(F("[GSM] MQTT connection lost - checking modem / network / data link"));
          gsmRetry("MQTT connection");
        } else {
          vTaskDelay(pdMS_TO_TICKS(20));
        }
        break;
      }

      default:
        vTaskDelay(pdMS_TO_TICKS(100));
        break;
    }
  }
}

static void startGsm() {
  pinMode(PIN_GSM_PWRKEY, OUTPUT);
  pinMode(PIN_GSM_RESET, OUTPUT);
  digitalWrite(PIN_GSM_PWRKEY, LOW);    // GPIO HIGH = key pressed (via transistor)
  digitalWrite(PIN_GSM_RESET, LOW);     // GPIO HIGH = reset asserted (via transistor)
  Serial.println(F("[GSM] starting (modem's own MQTT client over AT commands) ..."));
  if (!gsmAckQ) gsmAckQ = xQueueCreate(4, ACK_JSON_MAX);
  xTaskCreatePinnedToCore(gsmTask, "gsm", 6144, nullptr, 1, &gsmTaskHandle, 0);
}

void uplinkGsmProbe() {
  if (linkMode != LINK_GSM || !gsmTaskHandle) { Serial.println(F("ERR gsmprobe: link mode is not GSM")); return; }
  probeReq = true;
  Serial.println(F("OK probe starts after the current GSM step (up to ~30 s)"));
}

void uplinkGsmRaw(bool on) {
  gsmRaw = on;
  Serial.printf("OK raw modem log %s\n", on ? "ON - every line from the N706 is printed as [RAW]" : "OFF");
}

void uplinkGsmAckTune(uint32_t delayMs, uint8_t qos) {
  if (delayMs > 10000 || qos > 1) { Serial.println(F("ERR gsmack <delay ms 0-10000> <qos 0|1>")); return; }
  gsmAckDelayMs = delayMs;
  gsmAckQos     = qos;
  Serial.printf("OK GSM ACK: %lu ms after the command, QoS %u (until restart; default %u ms, QoS %u)\n",
                (unsigned long)delayMs, (unsigned)qos, (unsigned)GSM_ACK_DELAY_MS, (unsigned)GSM_ACK_QOS);
}

void uplinkModemCmd(const char* cmd) {
  if (linkMode != LINK_GSM || !gsmTaskHandle) { Serial.println(F("ERR at: link mode is not GSM")); return; }
  if (atReqPending) { Serial.println(F("ERR at: previous command still running")); return; }
  strlcpy(atReq, cmd, sizeof(atReq));
  atReqPending = true;                  // the gsm task sends it and prints the reply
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
  snprintf(tTelemetry, sizeof(tTelemetry), "%s/%s/%s",        gSet.mqttPrefix, MQTT_GROUP, deviceId);
  snprintf(tCmd, sizeof(tCmd), "%s/cmd", tTelemetry);
  snprintf(tAck, sizeof(tAck), "%s/cmd/ack", tTelemetry);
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
  static uint32_t last = 0;
  uint32_t interval = (linkMode == LINK_GSM) ? PUBLISH_MS_GSM : PUBLISH_MS;
  if (!mqttConnected || (now - last) < interval) return;

  if (linkMode == LINK_GSM) {
    // hand the message to the gsm task (it sends AT+MQTTPUBS); skip if the
    // previous one is still being sent
    if (txPending) return;
    last = now;
    txLen = buildTelemetryJson(txBuf, sizeof(txBuf), ++seq);
    __sync_synchronize();
    txPending = true;
    return;
  }
  last = now;

  static char json[TELEMETRY_MAX];
  size_t n = buildTelemetryJson(json, sizeof(json), ++seq);
  // enqueue (not publish): hands the message to the MQTT task and returns at once.
  // esp_mqtt_client_publish() sends from THIS task and can block loop() for seconds
  // on a slow link or while the client reconnects - DI->DO and the web page freeze.
  int id = esp_mqtt_client_enqueue(mqtt, tTelemetry, json, n, 1, 0, true);
  if (id >= 0) published++; else failed++;
}

// ACK for a relay command (called by do_cmd.cpp from any task). Not retained,
// QoS 1. Dropped (with a log line) when the link is down - the cloud then sees
// no ACK and can send the command again.
void uplinkPublishAck(const char* json) {
  size_t n = strlen(json);
  if (!mqttConnected) { Serial.println(F("[CMD] not connected - ACK not sent")); return; }
  if (linkMode == LINK_GSM) {
    char buf[ACK_JSON_MAX];
    strlcpy(buf, json, sizeof(buf));
    if (!gsmAckQ || xQueueSend(gsmAckQ, buf, 0) != pdTRUE) Serial.println(F("[CMD] ACK queue full - ACK not sent"));
    return;
  }
  if (esp_mqtt_client_enqueue(mqtt, tAck, json, n, 1, 0, true) < 0) Serial.println(F("[CMD] ACK publish failed"));
}

void uplinkPrintStatus() {
  static const char* gsmNames[] = { "off", "waking", "SIM / network", "data link",
                                    "MQTT login", "online" };
  Serial.printf("device %s | link %s | IP %s | ", deviceId, uplinkLinkTag(),
                haveIp ? uplinkIp().c_str() : "none");
  if (linkMode == LINK_GSM) Serial.printf("modem %s @ %lu baud | ", gsmNames[gsmStep], (unsigned long)gsmBaud);
  if (linkMode != LINK_ETH) Serial.printf("signal %d dBm | ", signalDbm());
  Serial.printf("mqtt %s | sent %lu, failed %lu | topic %s | commands %s\n",
                mqttConnected ? "connected" : "not connected",
                (unsigned long)published, (unsigned long)failed, tTelemetry, tCmd);
}