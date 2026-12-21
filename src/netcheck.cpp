// =============================================================================
//  Mach-Logic-Pro 1.0  -  Internet check  (see netcheck.h)
// =============================================================================
#include "netcheck.h"
#include <WiFi.h>                      // Network.hostByName(), NetworkClient
#include "config.h"
#include "uplink.h"

static LinkMode          linkMode  = LINK_ETH;
static volatile NetState state     = NET_UNKNOWN;
static volatile uint32_t lastMs    = 0;          // millis() of the last check, 0 = none
static char              detail[80] = "not checked yet";
static TaskHandle_t      task      = nullptr;
static void            (*onOk)()  = nullptr;

const char* netStateName(NetState s) {
  return s == NET_OK ? "ok" : s == NET_DOWN ? "down" : "unknown";
}

NetState netCheckState() { return state; }

uint32_t netCheckAgeS() {
  uint32_t t = lastMs;
  return t ? (millis() - t) / 1000 : 0;
}

// TCP connect = the far end answered, so packets go out and come back
static bool tcpReach(const IPAddress& ip, uint16_t port) {
  NetworkClient c;
  bool ok = c.connect(ip, port, NET_CHECK_TIMEOUT_MS);
  c.stop();
  return ok;
}

static bool checkOnce() {
  if (linkMode == LINK_GSM) {
    bool ip = uplinkHasIp(), mq = uplinkMqttConnected();
    snprintf(detail, sizeof(detail), "GSM: data %s, MQTT %s", ip ? "up" : "down", mq ? "connected" : "not connected");
    return ip && mq;
  }
  const char* link = linkMode == LINK_WIFI ? "WiFi" : "Ethernet";
  if (!uplinkHasIp()) {
    snprintf(detail, sizeof(detail), "%s has no IP address", link);
    return false;
  }
  IPAddress ip;
  bool dns = Network.hostByName(NET_CHECK_HOST, ip) == 1;
  if (dns && tcpReach(ip, NET_CHECK_PORT)) {
    snprintf(detail, sizeof(detail), "%s: %s (%s) reached", link, NET_CHECK_HOST, ip.toString().c_str());
    return true;
  }
  if (tcpReach(IPAddress(8, 8, 8, 8), 53)) {                // DNS or that site down, internet up
    snprintf(detail, sizeof(detail), "%s: 8.8.8.8 reached (%s %s)", link, NET_CHECK_HOST,
             dns ? "not reached" : "lookup failed");
    return true;
  }
  snprintf(detail, sizeof(detail), "%s: %s and 8.8.8.8 not reachable", link, NET_CHECK_HOST);
  return false;
}

static void netTask(void*) {
  vTaskDelay(pdMS_TO_TICKS(NET_CHECK_FIRST_S * 1000UL));   // let the link come up first
  for (;;) {
    bool ok = checkOnce();
    state  = ok ? NET_OK : NET_DOWN;
    lastMs = millis() | 1;                                  // never 0 once checked
    Serial.printf("[NET] internet %s - %s\n", ok ? "OK" : "NOT present", detail);
    if (ok && onOk) onOk();                                 // e.g. RTC against internet time
    uint32_t waitS = ok ? NET_CHECK_PERIOD_S : NET_CHECK_RETRY_S;
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(waitS * 1000UL));   // or earlier: netCheckNow()
  }
}

void netCheckBegin(LinkMode mode) {
  linkMode = mode;
  xTaskCreatePinnedToCore(netTask, "net", 4096, nullptr, 1, &task, 0);
  Serial.printf("[NET] internet check in %u s, then every %u s (LED1 ON = no internet)\n",
                (unsigned)NET_CHECK_FIRST_S, (unsigned)NET_CHECK_PERIOD_S);
}

void netCheckNow() { if (task) xTaskNotifyGive(task); }

void netCheckOnOk(void (*fn)()) { onOk = fn; }

void netCheckPrint() {
  NetState s = state;
  if (s == NET_UNKNOWN) Serial.println(F("internet  : not checked yet"));
  else Serial.printf("internet  : %s, checked %lu s ago - %s\n",
                     s == NET_OK ? "OK" : "NOT present", (unsigned long)netCheckAgeS(), detail);
}