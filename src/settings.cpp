#include "settings.h"
#include <Preferences.h>
#include "config.h"
#include "secrets.h"

// ---- defaults for values an older secrets.h may not define ----
#ifndef GSM_APN
#define GSM_APN          ""
#endif
#ifndef GSM_PIN
#define GSM_PIN          ""
#endif
#ifndef DEVICE_LOCATION
#define DEVICE_LOCATION  "Pune"
#endif
#ifndef DEVICE_NAME
#define DEVICE_NAME      "sozo"
#endif
#ifndef AP_PASS
#define AP_PASS          "ficus-gw-1234"   // change in secrets.h or on the page
#endif
#ifndef MQTT_PREFIX
#define MQTT_PREFIX      "Org_sozo"        // set in secrets.h or on the page
#endif
#ifndef ADMIN_PASS
#define ADMIN_PASS       "admin1234"       // change in secrets.h or on the page
#endif

Settings gSet;
static Preferences prefs;
static const char* NS = "mlpcfg";

static void loadStr(const char* key, char* dst, size_t n, const char* def) {
  String v = prefs.getString(key, def);
  strlcpy(dst, v.c_str(), n);
}

void settingsLoad() {
  prefs.begin(NS, true);
  loadStr("wifi_ssid", gSet.wifiSsid,  sizeof(gSet.wifiSsid),  WIFI_SSID);
  loadStr("wifi_pass", gSet.wifiPass,  sizeof(gSet.wifiPass),  WIFI_PASS);
  loadStr("apn",       gSet.apn,       sizeof(gSet.apn),       GSM_APN);
  loadStr("sim_pin",   gSet.simPin,    sizeof(gSet.simPin),    GSM_PIN);
  loadStr("mqtt_uri",  gSet.mqttUri,   sizeof(gSet.mqttUri),   MQTT_URI);
  loadStr("mqtt_user", gSet.mqttUser,  sizeof(gSet.mqttUser),  MQTT_USER);
  loadStr("mqtt_pass", gSet.mqttPass,  sizeof(gSet.mqttPass),  MQTT_PASS);
  loadStr("mqtt_prefix", gSet.mqttPrefix, sizeof(gSet.mqttPrefix), MQTT_PREFIX);
  loadStr("location",  gSet.location,  sizeof(gSet.location),  DEVICE_LOCATION);
  loadStr("name",      gSet.name,      sizeof(gSet.name),      DEVICE_NAME);
  loadStr("ap_pass",   gSet.apPass,    sizeof(gSet.apPass),    AP_PASS);
  loadStr("admin_pass",gSet.adminPass, sizeof(gSet.adminPass), ADMIN_PASS);
  gSet.ethStatic = prefs.getUChar("eth_static", 0);
  loadStr("eth_ip",    gSet.ethIp,     sizeof(gSet.ethIp),     "");
  loadStr("eth_mask",  gSet.ethMask,   sizeof(gSet.ethMask),   "255.255.255.0");
  loadStr("eth_gw",    gSet.ethGw,     sizeof(gSet.ethGw),     "");
  loadStr("eth_dns",   gSet.ethDns,    sizeof(gSet.ethDns),    "");
  gSet.mbId   = prefs.getUChar("mb_id",   MB_SLAVE_ID);
  gSet.mbBaud = prefs.getULong("mb_baud", MB_BAUD);
  prefs.end();
  if (strlen(gSet.apPass) < 8) strlcpy(gSet.apPass, AP_PASS, sizeof(gSet.apPass));  // WPA2 minimum
  if (mqttPrefixError(gSet.mqttPrefix))                                    // never an unusable topic
    strlcpy(gSet.mqttPrefix, MQTT_PREFIX, sizeof(gSet.mqttPrefix));
  if (gSet.ethStatic && ethStaticError(gSet.ethIp, gSet.ethMask, gSet.ethGw, gSet.ethDns))
    gSet.ethStatic = 0;                                                    // broken static -> DHCP
}

bool parseIpv4(const char* s, uint32_t& out) {
  uint32_t v = 0;
  int parts = 0;
  const char* p = s;
  while (parts < 4) {
    if (*p < '0' || *p > '9') return false;
    uint32_t n = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') { n = n * 10 + (*p++ - '0'); if (++digits > 3) return false; }
    if (n > 255) return false;
    v = (v << 8) | n;
    parts++;
    if (parts < 4) { if (*p != '.') return false; p++; }
  }
  if (*p) return false;
  out = v;
  return true;
}

const char* ethStaticError(const char* ip, const char* mask, const char* gw, const char* dns) {
  uint32_t a, m, g, d;
  if (!parseIpv4(ip, a))   return "Ethernet: IP address is not valid (e.g. 192.168.1.50)";
  if (!parseIpv4(mask, m)) return "Ethernet: subnet mask is not valid (e.g. 255.255.255.0)";
  if (m == 0 || (~m & (~m + 1)) != 0) return "Ethernet: subnet mask is not valid (e.g. 255.255.255.0)";
  if (!parseIpv4(gw, g))   return "Ethernet: gateway is not valid (e.g. 192.168.1.1)";
  if (dns[0] && !parseIpv4(dns, d)) return "Ethernet: DNS server is not valid (e.g. 8.8.8.8)";
  uint32_t host = a & ~m;
  if (a == 0 || (a >> 24) == 127 || (a >> 24) >= 224 || host == 0 || host == ~m)
    return "Ethernet: IP address cannot be used (network, broadcast, loopback or multicast address)";
  if ((a & m) != (g & m)) return "Ethernet: gateway must be in the same network as the IP address";
  if (a == g)             return "Ethernet: IP address and gateway must be different";
  return nullptr;
}

const char* mqttPrefixError(const char* p) {
  size_t n = strlen(p);
  if (n == 0)  return "MQTT prefix: must not be empty";
  if (n > 32)  return "MQTT prefix: at most 32 characters";
  for (size_t i = 0; i < n; i++) {
    char c = p[i];
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.';
    if (!ok) return "MQTT prefix: only letters, digits, _ - . (no / + # or spaces)";
  }
  return nullptr;
}

bool settingsSave() {
  if (!prefs.begin(NS, false)) return false;
  prefs.putString("wifi_ssid",  gSet.wifiSsid);
  prefs.putString("wifi_pass",  gSet.wifiPass);
  prefs.putString("apn",        gSet.apn);
  prefs.putString("sim_pin",    gSet.simPin);
  prefs.putString("mqtt_uri",   gSet.mqttUri);
  prefs.putString("mqtt_user",  gSet.mqttUser);
  prefs.putString("mqtt_pass",  gSet.mqttPass);
  prefs.putString("mqtt_prefix", gSet.mqttPrefix);
  prefs.putString("location",   gSet.location);
  prefs.putString("name",       gSet.name);
  prefs.putString("ap_pass",    gSet.apPass);
  prefs.putString("admin_pass", gSet.adminPass);
  prefs.putUChar("eth_static",  gSet.ethStatic);
  prefs.putString("eth_ip",     gSet.ethIp);
  prefs.putString("eth_mask",   gSet.ethMask);
  prefs.putString("eth_gw",     gSet.ethGw);
  prefs.putString("eth_dns",    gSet.ethDns);
  prefs.putUChar("mb_id",       gSet.mbId);
  prefs.putULong("mb_baud",     gSet.mbBaud);
  prefs.end();
  return true;
}

void settingsFactoryReset() {
  prefs.begin(NS, false);
  prefs.clear();
  prefs.end();
  settingsLoad();
}

void settingsPrint() {
  Serial.printf("wifi      : \"%s\" / %s\n", gSet.wifiSsid, gSet.wifiPass[0] ? "********" : "(none)");
  Serial.printf("gsm       : apn \"%s\", pin %s\n", gSet.apn, gSet.simPin[0] ? "****" : "(none)");
  Serial.printf("mqtt      : %s  user \"%s\" / %s\n", gSet.mqttUri, gSet.mqttUser,
                gSet.mqttPass[0] ? "********" : "(none)");
  Serial.printf("topic     : %s/<group>/<deviceID>\n", gSet.mqttPrefix);
  if (gSet.ethStatic) Serial.printf("ethernet  : static %s / %s, gateway %s, DNS %s\n", gSet.ethIp, gSet.ethMask,
                                    gSet.ethGw, gSet.ethDns[0] ? gSet.ethDns : "(= gateway)");
  else                Serial.println(F("ethernet  : DHCP"));
  Serial.printf("payload   : location \"%s\", name \"%s\"\n", gSet.location, gSet.name);
  Serial.println(F("modbus    : set on the web page's Modbus tab - see \"mb\""));
  Serial.println(F("web login : admin / ********   (change on the web page)"));
}