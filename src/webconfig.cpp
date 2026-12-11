#include "webconfig.h"
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include "esp_mac.h"
#include "esp_random.h"
#include "settings.h"
#include "uplink.h"

// =============================================================================
//  Web files (index.html, settings.html, login.html, style.css, app.js) live in
//  the project's data/ folder and are uploaded to flash with:
//        pio run -t uploadfs
//  This file only serves them and provides the JSON API they call:
//    GET  /api/status     live values                       (login)
//    POST /api/login      user, pass -> session cookie "sid"
//    POST /api/logout
//    GET  /api/settings   current settings, no passwords    (login)
//    POST /api/settings   save -> restart in 3 s            (login)
//    GET  /api/wifi       scan nearby WiFi networks (~2 s)  (login)
// =============================================================================

static WebServer web(80);
static DNSServer dns;
static char      apSsid[32];
static bool      fsOk = false;
static bool      restartPending = false;
static uint32_t  restartAt = 0;

// ---- session (one logged-in browser at a time is enough for a config page)
#define SESSION_IDLE_MS   (30UL * 60UL * 1000UL)   // log out after 30 min idle
static RTC_NOINIT_ATTR char     sid[33];          // survives ESP.restart() after Save,
static RTC_NOINIT_ATTR uint32_t sidMagic;         // so the user stays logged in
#define SID_MAGIC 0x51D5A1E5
static uint32_t  sidLastUse = 0;
static uint8_t   badLogins = 0;
static uint32_t  lockUntil = 0;                    // brute-force brake

const char* webconfigSsid() { return apSsid; }

// ----------------------------------------------------------------------------
//  Helpers
// ----------------------------------------------------------------------------
static String jsonEsc(const char* s) {
  String o;
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') { o += '\\'; o += *s; }
    else if ((uint8_t)*s < 0x20) o += ' ';
    else o += *s;
  }
  return o;
}

static void sendJson(int code, const String& body) {
  web.sendHeader("Cache-Control", "no-store");
  web.send(code, "application/json", body);
}

static void sendError(int code, const char* msg) {
  sendJson(code, String("{\"ok\":false,\"error\":\"") + msg + "\"}");
}

static bool loggedIn() {
  if (!sid[0]) return false;
  if (millis() - sidLastUse > SESSION_IDLE_MS) { sid[0] = 0; return false; }
  String c = web.header("Cookie");
  if (c.indexOf(String("sid=") + sid) < 0) return false;
  sidLastUse = millis();
  return true;
}

static const char* contentType(const String& path) {
  if (path.endsWith(".html")) return "text/html";
  if (path.endsWith(".css"))  return "text/css";
  if (path.endsWith(".js"))   return "application/javascript";
  if (path.endsWith(".json")) return "application/json";
  if (path.endsWith(".png"))  return "image/png";
  if (path.endsWith(".svg"))  return "image/svg+xml";
  if (path.endsWith(".ico"))  return "image/x-icon";
  return "text/plain";
}

// Serve a file from LittleFS. Returns false if it does not exist.
static bool serveFile(String path) {
  if (path.endsWith("/")) path += "index.html";
  if (!fsOk || !LittleFS.exists(path)) return false;
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  web.sendHeader("Cache-Control", "no-cache");
  web.streamFile(f, contentType(path));
  f.close();
  return true;
}

static void redirectHome() {
  web.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
  web.send(302, "text/plain", "");
}

// ----------------------------------------------------------------------------
//  API
// ----------------------------------------------------------------------------
static void apiStatus() {
  if (!loggedIn()) { sendError(401, "Login required"); return; }
  static char buf[2048];
  buildTelemetryJson(buf, sizeof(buf), 0);
  String j = "{\"link\":\"";
  j += uplinkLinkTag();
  j += "\",\"mqtt\":";
  j += uplinkMqttConnected() ? "true" : "false";
  j += ",\"ap\":\"";
  j += apSsid;
  j += "\",\"fw\":\"" FW_VERSION "\",\"payload\":";
  j += buf;
  j += "}";
  sendJson(200, j);
}

static void apiLogin() {
  if ((int32_t)(lockUntil - millis()) > 0) { sendError(429, "Too many attempts - wait 30 s"); return; }
  if (web.arg("user") == "admin" && web.arg("pass") == gSet.adminPass) {
    snprintf(sid, sizeof(sid), "%08lx%08lx%08lx%08lx",
             (unsigned long)esp_random(), (unsigned long)esp_random(),
             (unsigned long)esp_random(), (unsigned long)esp_random());
    sidMagic = SID_MAGIC;
    sidLastUse = millis();
    badLogins = 0;
    web.sendHeader("Set-Cookie", String("sid=") + sid + "; Path=/; HttpOnly; SameSite=Strict");
    sendJson(200, "{\"ok\":true}");
    Serial.println(F("[WEB] login OK"));
  } else {
    if (++badLogins >= 5) { lockUntil = millis() + 30000; badLogins = 0; }
    sendError(401, "Wrong user or password");
    Serial.println(F("[WEB] login failed"));
  }
}

static void apiLogout() {
  sid[0] = 0;
  sidMagic = 0;
  web.sendHeader("Set-Cookie", "sid=; Path=/; Max-Age=0");
  sendJson(200, "{\"ok\":true}");
}

static void apiSettingsGet() {
  if (!loggedIn()) { sendError(401, "Login required"); return; }
  String j = "{\"link\":\"";
  j += modeSelectGet() == LINK_ETH ? "eth" : modeSelectGet() == LINK_WIFI ? "wifi" : "gsm";
  j += "\",\"wifi_ssid\":\"" + jsonEsc(gSet.wifiSsid);
  j += "\",\"apn\":\""       + jsonEsc(gSet.apn);
  j += "\",\"mqtt_uri\":\""  + jsonEsc(gSet.mqttUri);
  j += "\",\"mqtt_user\":\"" + jsonEsc(gSet.mqttUser);
  j += "\",\"location\":\""  + jsonEsc(gSet.location);
  j += "\",\"name\":\""      + jsonEsc(gSet.name);
  j += "\",\"mb_id\":"       + String(gSet.mbId);
  j += ",\"mb_baud\":"       + String((unsigned long)gSet.mbBaud);
  j += "}";                                // passwords are never sent back
  sendJson(200, j);
}

// Nearby WiFi networks for the SSID dropdown - one request, answered after the scan:
//   GET /api/wifi -> {"status":"done","networks":[{"ssid":"office","rssi":-52,"secure":true}, ...]}
// The scan takes ~2 s. Two things make it fail on the real board, both handled here:
//  - while the station is still trying to join a network (wrong/absent SSID - typical
//    when you are on this page to fix it) the WiFi driver refuses to scan, so the
//    connect attempt is paused during the scan and restarted afterwards;
//  - the radio leaves the AP channel while scanning, so the phone loses packets for a
//    moment. With one request the TCP connection rides this out (no polling to break).
// Same name seen from several access points is listed once (strongest signal).
static void apiWifi() {
  if (!loggedIn()) { sendError(401, "Login required"); return; }

  if (!(WiFi.getMode() & WIFI_MODE_STA)) WiFi.enableSTA(true);    // scanning needs the station
  bool pauseJoin = modeSelectGet() == LINK_WIFI && !WiFi.isConnected();
  if (pauseJoin) { WiFi.disconnect(false, false); delay(100); }    // stop "connecting" state

  WiFi.scanDelete();
  int n = WiFi.scanNetworks(false /*blocking*/, false /*no hidden*/, false /*active*/, 150 /*ms/channel*/);
  if (n < 0) {                                                     // one retry
    delay(300);
    n = WiFi.scanNetworks(false, false, false, 150);
  }
  if (pauseJoin && gSet.wifiSsid[0]) WiFi.begin(gSet.wifiSsid, gSet.wifiPass);   // resume joining
  Serial.printf("[WEB] WiFi scan: %d networks\n", n);
  if (n < 0) { sendError(503, "WiFi scan failed - press Scan again"); return; }

  // pick the strongest entry per SSID, then sort by signal
  int idx[32];
  int cnt = 0;
  for (int i = 0; i < n && i < 64; i++) {
    String ss = WiFi.SSID(i);
    if (ss.length() == 0) continue;                              // hidden networks
    int dup = -1;
    for (int k = 0; k < cnt; k++) if (WiFi.SSID(idx[k]) == ss) { dup = k; break; }
    if (dup >= 0) { if (WiFi.RSSI(i) > WiFi.RSSI(idx[dup])) idx[dup] = i; continue; }
    if (cnt < 32) idx[cnt++] = i;
  }
  for (int a = 1; a < cnt; a++)                                  // insertion sort, strongest first
    for (int b = a; b > 0 && WiFi.RSSI(idx[b]) > WiFi.RSSI(idx[b - 1]); b--) {
      int t = idx[b]; idx[b] = idx[b - 1]; idx[b - 1] = t;
    }

  String j = "{\"status\":\"done\",\"networks\":[";
  for (int k = 0; k < cnt; k++) {
    int i = idx[k];
    if (k) j += ",";
    j += "{\"ssid\":\"" + jsonEsc(WiFi.SSID(i).c_str()) + "\",\"rssi\":" + String(WiFi.RSSI(i)) +
         ",\"secure\":" + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "false" : "true") + "}";
  }
  j += "]}";
  WiFi.scanDelete();                                             // free the result memory
  sendJson(200, j);
}

// Copy a form field into a settings buffer. Empty password fields keep the old value.
static void take(const char* name, char* dst, size_t n, bool isSecret) {
  if (!web.hasArg(name)) return;
  String v = web.arg(name);
  v.trim();
  if (isSecret && v.length() == 0) return;
  strlcpy(dst, v.c_str(), n);
}

static void apiSettingsPost() {
  if (!loggedIn()) { sendError(401, "Login required"); return; }

  long id = web.arg("mb_id").toInt();
  if (id < 1 || id > 247) { sendError(400, "Modbus slave ID must be 1 to 247"); return; }
  long baud = web.arg("mb_baud").toInt();
  if (baud < 1200 || baud > 115200) { sendError(400, "Unsupported Modbus baud rate"); return; }
  LinkMode lm;
  String link = web.arg("link");
  if (!linkModeFromString(link.c_str(), lm)) { sendError(400, "Unknown link mode"); return; }

  take("wifi_ssid",  gSet.wifiSsid,  sizeof(gSet.wifiSsid),  false);
  take("wifi_pass",  gSet.wifiPass,  sizeof(gSet.wifiPass),  true);
  take("apn",        gSet.apn,       sizeof(gSet.apn),       false);
  take("sim_pin",    gSet.simPin,    sizeof(gSet.simPin),    true);
  take("mqtt_uri",   gSet.mqttUri,   sizeof(gSet.mqttUri),   false);
  take("mqtt_user",  gSet.mqttUser,  sizeof(gSet.mqttUser),  false);
  take("mqtt_pass",  gSet.mqttPass,  sizeof(gSet.mqttPass),  true);
  take("location",   gSet.location,  sizeof(gSet.location),  false);
  take("name",       gSet.name,      sizeof(gSet.name),      false);
  take("admin_pass", gSet.adminPass, sizeof(gSet.adminPass), true);
  gSet.mbId   = (uint8_t)id;
  gSet.mbBaud = (uint32_t)baud;

  if (!settingsSave()) { sendError(500, "Saving to flash failed"); return; }
  modeSelectStore(lm);
  sendJson(200, "{\"ok\":true,\"restart_ms\":3000}");
  Serial.printf("[WEB] settings saved (link %s) - restarting\n", link.c_str());
  restartPending = true;
  restartAt = millis() + 3000;
}

// ----------------------------------------------------------------------------
//  Pages and captive portal
// ----------------------------------------------------------------------------
static void handleRoot() {
  if (serveFile(loggedIn() ? "/index.html" : "/login.html")) return;
  web.send(200, "text/html",
           "<h3>Ficus-GW</h3><p>Web files are missing. Upload them with "
           "<code>pio run -t uploadfs</code>.</p><p><a href=\"/api/status\">/api/status</a></p>");
}

// Anything else: a file from data/ if it exists, otherwise back to the status page.
// This also answers the phone "is there internet?" checks (Android /generate_204,
// Apple /hotspot-detect.html, Windows /connecttest.txt ...) so the page pops up.
static void handleOther() {
  String uri = web.uri();
  if (uri.startsWith("/api/")) { sendError(404, "Unknown API"); return; }   // never redirect API calls
  if (serveFile(uri)) return;
  if (uri.indexOf('.') < 0 && serveFile(uri + ".html")) return;             // /settings -> settings.html
  redirectHome();
}

// ----------------------------------------------------------------------------
//  Public
// ----------------------------------------------------------------------------
void webconfigBegin(LinkMode mode) {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(apSsid, sizeof(apSsid), "Ficus-GW-%02x%02x%02x", mac[3], mac[4], mac[5]);

  // Session from before a soft restart (Save) is kept; after power-up RTC RAM is random -> clear
  if (sidMagic != SID_MAGIC || strlen(sid) != 32) { sid[0] = 0; sidMagic = 0; }
  sidLastUse = millis();

  fsOk = LittleFS.begin(false);              // never auto-format: keeps uploaded files
  if (!fsOk) Serial.println(F("[WEB] LittleFS not found - run: pio run -t uploadfs"));

  WiFi.mode(mode == LINK_WIFI ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAP(apSsid);                       // OPEN network - the page login protects the settings
  delay(100);
  dns.start(53, "*", WiFi.softAPIP());       // every name -> the board (captive portal)

  static const char* headerKeys[] = { "Cookie" };
  web.collectHeaders(headerKeys, 1);         // needed to read the session cookie

  web.on("/",             HTTP_GET,  handleRoot);
  web.on("/api/status",   HTTP_GET,  apiStatus);
  web.on("/api/login",    HTTP_POST, apiLogin);
  web.on("/api/logout",   HTTP_POST, apiLogout);
  web.on("/api/settings", HTTP_GET,  apiSettingsGet);
  web.on("/api/settings", HTTP_POST, apiSettingsPost);
  web.on("/api/wifi",     HTTP_GET,  apiWifi);
  web.onNotFound(handleOther);
  web.begin();

  Serial.printf("[AP] config network \"%s\" -> http://%s  (web files %s)\n",
                apSsid, WiFi.softAPIP().toString().c_str(), fsOk ? "OK" : "MISSING");
}

void webconfigService() {
  dns.processNextRequest();
  web.handleClient();
  if (restartPending && (int32_t)(millis() - restartAt) >= 0) {
    Serial.flush();
    ESP.restart();
  }
}