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
  loadStr("location",  gSet.location,  sizeof(gSet.location),  DEVICE_LOCATION);
  loadStr("name",      gSet.name,      sizeof(gSet.name),      DEVICE_NAME);
  loadStr("ap_pass",   gSet.apPass,    sizeof(gSet.apPass),    AP_PASS);
  loadStr("admin_pass",gSet.adminPass, sizeof(gSet.adminPass), ADMIN_PASS);
  gSet.mbId   = prefs.getUChar("mb_id",   MB_SLAVE_ID);
  gSet.mbBaud = prefs.getULong("mb_baud", MB_BAUD);
  prefs.end();
  if (strlen(gSet.apPass) < 8) strlcpy(gSet.apPass, AP_PASS, sizeof(gSet.apPass));  // WPA2 minimum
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
  prefs.putString("location",   gSet.location);
  prefs.putString("name",       gSet.name);
  prefs.putString("ap_pass",    gSet.apPass);
  prefs.putString("admin_pass", gSet.adminPass);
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
  Serial.printf("payload   : location \"%s\", name \"%s\"\n", gSet.location, gSet.name);
  Serial.printf("modbus    : slave %u, %lu baud\n", gSet.mbId, (unsigned long)gSet.mbBaud);
  Serial.println(F("web login : admin / ********   (change on the web page)"));
}