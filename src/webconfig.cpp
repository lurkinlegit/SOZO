#include "webconfig.h"
#include <WiFi.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include "esp_http_server.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "settings.h"
#include "uplink.h"
#include "modbus_rtu.h"
#include "ai_cfg.h"
#include "dio_cfg.h"
#include "ota.h"
#include "fault.h"
#include "status_led.h"
#include <esp_ota_ops.h>
#include "netcheck.h"

// =============================================================================
//  Web files (index.html, settings.html, login.html, modbus.html, style.css,
//  app.js) live in the project's data/ folder and are uploaded to flash with:
//        pio run -t uploadfs
//  This file only serves them and provides the JSON API they call:
//    GET  /api/status     live values + scaled AI values    (login)
//    POST /api/login      user, pass -> session cookie "sid"
//    POST /api/logout
//    GET  /api/settings   current settings, no passwords    (login)
//    POST /api/settings   save -> restart in 3 s            (login)
//    GET  /api/wifi       scan nearby WiFi networks (~2 s)  (login)
//    GET  /api/modbus     Modbus line + register groups     (login)
//    POST /api/modbus     save + use at once (no restart)   (login)
//    POST /api/modbus/test  read the posted groups once, nothing saved (login)
//    GET  /api/ai         analog channels: enable, min, max  (login)
//    POST /api/ai         save, used at once (no restart)    (login)
//    GET  /api/dio        digital channels: DI / DO enabled  (login)
//    POST /api/dio        save, used at once (no restart)    (login)
//    GET  /api/ota        running firmware version / slot     (login)
//    POST /api/ota        firmware.bin as the body -> flash -> restart (login)
//
//  Server: ESP-IDF esp_http_server (part of the ESP32 core, nothing to install).
//  It runs in its own FreeRTOS task and serves several connections; idle ones
//  (Chrome opens spare connections that never send anything) are closed when
//  a new one needs the slot (LRU purge), so they no longer stall page changes.
//  The handlers run in that task: everything they touch that other tasks also
//  use is locked inside the called module (I/O data, Modbus).
// =============================================================================

static httpd_handle_t server = nullptr;
static DNSServer dns;
static char      apSsid[32];
static bool      fsOk = false;
static volatile bool restartPending = false;
static uint32_t  restartAt = 0;

// ---- session (one logged-in browser at a time is enough for a config page)
#define SESSION_IDLE_MS   (30UL * 60UL * 1000UL)   // log out after 30 min idle
static RTC_NOINIT_ATTR char     sid[33];          // survives ESP.restart() after Save,
static RTC_NOINIT_ATTR uint32_t sidMagic;         // so the user stays logged in
#define SID_MAGIC 0x51D5A1E5
static uint32_t  sidLastUse = 0;
static uint8_t   badLogins = 0;
static uint32_t  lockUntil = 0;                    // brute-force brake

#define MAX_BODY  4096                             // largest accepted POST (Modbus form)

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

static const char* statusLine(int code) {
  switch (code) {
    case 200: return "200 OK";
    case 302: return "302 Found";
    case 400: return "400 Bad Request";
    case 401: return "401 Unauthorized";
    case 404: return "404 Not Found";
    case 408: return "408 Request Timeout";
    case 409: return "409 Conflict";
    case 413: return "413 Payload Too Large";
    case 429: return "429 Too Many Requests";
    case 503: return "503 Service Unavailable";
    default:  return "500 Internal Server Error";
  }
}

static esp_err_t sendJson(httpd_req_t* r, int code, const String& body) {
  httpd_resp_set_status(r, statusLine(code));
  httpd_resp_set_type(r, "application/json");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  return httpd_resp_send(r, body.c_str(), body.length());
}

static esp_err_t sendError(httpd_req_t* r, int code, const char* msg) {
  return sendJson(r, code, String("{\"ok\":false,\"error\":\"") + msg + "\"}");
}

// Path of the request without the query string
static String reqPath(httpd_req_t* r) {
  String p(r->uri);
  int q = p.indexOf('?');
  return q >= 0 ? p.substring(0, q) : p;
}

// Decode %XX and '+' of a form value, in place
static void urlDecode(char* s) {
  char* o = s;
  for (; *s; s++) {
    if (*s == '+') *o++ = ' ';
    else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
      char h[3] = { s[1], s[2], 0 };
      *o++ = (char)strtol(h, nullptr, 16);
      s += 2;
    } else *o++ = *s;
  }
  *o = 0;
}

// x-www-form-urlencoded POST body, read once per request
struct Form {
  char* body = nullptr;
  ~Form() { free(body); }
  // Returns false if the body is missing or too large (an error was sent).
  bool read(httpd_req_t* r) {
    if (r->content_len > MAX_BODY) { sendError(r, 413, "Request too large"); return false; }
    body = (char*)malloc(r->content_len + 1);
    if (!body) { sendError(r, 500, "Out of memory"); return false; }
    size_t got = 0;
    while (got < r->content_len) {
      int n = httpd_req_recv(r, body + got, r->content_len - got);
      if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
      if (n <= 0) { sendError(r, 400, "Request body not received"); return false; }
      got += n;
    }
    body[got] = 0;
    return true;
  }
  bool has(const char* key) const {
    char tmp[2];
    esp_err_t e = body ? httpd_query_key_value(body, key, tmp, sizeof(tmp)) : ESP_FAIL;
    return e == ESP_OK || e == ESP_ERR_HTTPD_RESULT_TRUNC;
  }
  String arg(const char* key) const {
    static char val[1024];                       // handlers run one at a time in the server task
    if (!body || httpd_query_key_value(body, key, val, sizeof(val)) != ESP_OK) return String("");
    urlDecode(val);
    return String(val);
  }
  String arg(const String& key) const { return arg(key.c_str()); }
};

static bool loggedIn(httpd_req_t* r) {
  if (!sid[0]) return false;
  if (millis() - sidLastUse > SESSION_IDLE_MS) { sid[0] = 0; return false; }
  char cookie[512];
  esp_err_t e = httpd_req_get_hdr_value_str(r, "Cookie", cookie, sizeof(cookie));
  if (e != ESP_OK && e != ESP_ERR_HTTPD_RESULT_TRUNC) return false;   // other cookies may be long
  char want[40];
  snprintf(want, sizeof(want), "sid=%s", sid);
  if (!strstr(cookie, want)) return false;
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

// Send a file from LittleFS in chunks. Returns false if it does not exist.
static bool serveFile(httpd_req_t* r, String path) {
  if (path.endsWith("/")) path += "index.html";
  if (!fsOk || !LittleFS.exists(path)) return false;
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  httpd_resp_set_type(r, contentType(path));
  httpd_resp_set_hdr(r, "Cache-Control", "no-cache");
  static char chunk[1436];
  size_t n;
  while ((n = f.read((uint8_t*)chunk, sizeof(chunk))) > 0) {
    if (httpd_resp_send_chunk(r, chunk, n) != ESP_OK) { f.close(); return true; }   // browser left
  }
  f.close();
  httpd_resp_send_chunk(r, nullptr, 0);
  return true;
}

static esp_err_t redirectHome(httpd_req_t* r) {
  static char loc[40];
  snprintf(loc, sizeof(loc), "http://%s/", WiFi.softAPIP().toString().c_str());
  httpd_resp_set_status(r, statusLine(302));
  httpd_resp_set_hdr(r, "Location", loc);
  return httpd_resp_send(r, "", 0);
}

// ----------------------------------------------------------------------------
//  API
// ----------------------------------------------------------------------------
static esp_err_t apiStatus(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  static char buf[TELEMETRY_MAX];
  static char ai[1024];
  static char dio[400];
  buildTelemetryJson(buf, sizeof(buf), 0);
  buildAiScaledJson(ai, sizeof(ai));               // per channel: mA, count, value, status
  buildDioJson(dio, sizeof(dio));                  // per DI / DO: enabled, live state
  String j = "{\"link\":\"";
  j += uplinkLinkTag();
  j += "\",\"mqtt\":";
  j += uplinkMqttConnected() ? "true" : "false";
  j += ",\"internet\":\"";                     // "ok" / "down" / "unknown" (not checked yet)
  j += netStateName(netCheckState());
  j += "\",\"inet_age\":";                        // seconds since the check
  j += String(netCheckAgeS());
  j += ",\"csq\":";                              // signal, CSQ scale 0..31 (99 = unknown / Ethernet)
  j += String(uplinkSigQ());
  j += ",\"dbm\":";                              // same in dBm (GSM: -113 + 2 x CSQ, WiFi: RSSI)
  j += String(uplinkSignalDbm());
  j += ",\"ap\":\"";
  j += apSsid;
  j += "\",\"fw\":\"" FW_VERSION "\",\"faults\":";
  {
    char fj[300];                                  // ["RS485 COM-ERROR - ...", ...], [] = none
    faultJson(fj, sizeof(fj));
    j += fj;
  }
  j += ",\"ai\":";
  j += ai;
  j += ",\"dio\":";
  j += dio;
  j += ",\"payload\":";
  j += buf;
  j += "}";
  return sendJson(r, 200, j);
}

static esp_err_t apiLogin(httpd_req_t* r) {
  if ((int32_t)(lockUntil - millis()) > 0) return sendError(r, 429, "Too many attempts - wait 30 s");
  Form f;
  if (!f.read(r)) return ESP_OK;
  if (f.arg("user") == "admin" && f.arg("pass") == gSet.adminPass) {
    snprintf(sid, sizeof(sid), "%08lx%08lx%08lx%08lx",
             (unsigned long)esp_random(), (unsigned long)esp_random(),
             (unsigned long)esp_random(), (unsigned long)esp_random());
    sidMagic = SID_MAGIC;
    sidLastUse = millis();
    badLogins = 0;
    static char cookie[96];
    snprintf(cookie, sizeof(cookie), "sid=%s; Path=/; HttpOnly; SameSite=Strict", sid);
    httpd_resp_set_hdr(r, "Set-Cookie", cookie);
    Serial.println(F("[WEB] login OK"));
    return sendJson(r, 200, "{\"ok\":true}");
  }
  if (++badLogins >= 5) { lockUntil = millis() + 30000; badLogins = 0; }
  Serial.println(F("[WEB] login failed"));
  return sendError(r, 401, "Wrong user or password");
}

static esp_err_t apiLogout(httpd_req_t* r) {
  sid[0] = 0;
  sidMagic = 0;
  httpd_resp_set_hdr(r, "Set-Cookie", "sid=; Path=/; Max-Age=0");
  return sendJson(r, 200, "{\"ok\":true}");
}

static esp_err_t apiSettingsGet(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  String j = "{\"link\":\"";
  j += modeSelectGet() == LINK_ETH ? "eth" : modeSelectGet() == LINK_WIFI ? "wifi" : "gsm";
  j += "\",\"wifi_ssid\":\"" + jsonEsc(gSet.wifiSsid);
  j += "\",\"apn\":\""       + jsonEsc(gSet.apn);
  j += "\",\"mqtt_uri\":\""  + jsonEsc(gSet.mqttUri);
  j += "\",\"mqtt_user\":\"" + jsonEsc(gSet.mqttUser);
  j += "\",\"mqtt_prefix\":\"" + jsonEsc(gSet.mqttPrefix);
  j += "\",\"eth_mode\":\""  + String(gSet.ethStatic ? "static" : "dhcp");
  j += "\",\"eth_ip\":\""    + jsonEsc(gSet.ethIp);
  j += "\",\"eth_mask\":\""  + jsonEsc(gSet.ethMask);
  j += "\",\"eth_gw\":\""    + jsonEsc(gSet.ethGw);
  j += "\",\"eth_dns\":\""   + jsonEsc(gSet.ethDns);
  j += "\",\"location\":\""  + jsonEsc(gSet.location);
  j += "\",\"name\":\""      + jsonEsc(gSet.name);
  j += "\"}";                                      // passwords are never sent back
  return sendJson(r, 200, j);
}

// Nearby WiFi networks for the SSID dropdown - one request, answered after the scan:
//   GET /api/wifi -> {"status":"done","networks":[{"ssid":"office","rssi":-52,"secure":true}, ...]}
// The scan takes ~2 s and runs in the web server task, so I/O and Modbus keep
// running. While the station is still trying to join a network the WiFi driver
// refuses to scan, so the join is paused during the scan and restarted afterwards.
// Same name seen from several access points is listed once (strongest signal).
static esp_err_t apiWifi(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");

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
  if (n < 0) return sendError(r, 503, "WiFi scan failed - press Scan again");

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
  return sendJson(r, 200, j);
}

// ---- Modbus tab --------------------------------------------------------------
// Form fields: baud, data_bits, parity (N/E/O), stop_bits, poll_ms, timeout_ms,
// groups (count) and per group i (0-based): g<i>_id, g<i>_type (0/1/3/4),
// g<i>_dtype (0-4), g<i>_order (0-3), g<i>_plc (0/1), g<i>_mf, g<i>_addr ("2008, 2129-2133").
static const char* mbFromForm(const Form& f, MbConfig& c) {
  memset(&c, 0, sizeof(c));
  c.baud      = f.arg("baud").toInt();
  c.dataBits  = f.arg("data_bits").toInt();
  String par  = f.arg("parity");
  c.parity    = par.length() ? toupper(par[0]) : 'N';
  c.stopBits  = f.arg("stop_bits").toInt();
  c.pollMs    = (uint16_t)constrain(f.arg("poll_ms").toInt(), 0L, 65535L);
  c.timeoutMs = (uint16_t)constrain(f.arg("timeout_ms").toInt(), 0L, 65535L);
  long n = f.arg("groups").toInt();
  if (n < 0 || n > MB_MAX_GROUPS) return "Too many register groups";
  c.groupCount = (uint8_t)n;
  static char msg[80];
  for (uint8_t i = 0; i < c.groupCount; i++) {
    MbGroup& g = c.g[i];
    String p = "g" + String(i) + "_";
    g.id        = (uint8_t)constrain(f.arg(p + "id").toInt(), 0L, 255L);
    g.regType   = (uint8_t)f.arg(p + "type").toInt();
    g.dataType  = (uint8_t)f.arg(p + "dtype").toInt();
    g.wordOrder = (uint8_t)f.arg(p + "order").toInt();
    g.isPlc     = f.arg(p + "plc").toInt() ? 1 : 0;
    String mf   = f.arg(p + "mf");
    mf.trim();
    g.mf        = mf.length() ? mf.toFloat() : 1.0f;
    if (mf.length() && g.mf == 0 && mf != "0") { snprintf(msg, sizeof(msg), "Group %u: multiplier is not a number", i + 1); return msg; }
    String addr = f.arg(p + "addr");
    if (!modbusParseAddrList(addr.c_str(), g.addr, MB_MAX_ADDR, g.count)) {
      snprintf(msg, sizeof(msg), "Group %u: addresses must be numbers like 2008, 2026, 2129-2133 (max %u)",
               i + 1, MB_MAX_ADDR);
      return msg;
    }
  }
  return modbusCheck(c);
}

static esp_err_t apiModbusGet(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  return sendJson(r, 200, modbusConfigJson());
}

static esp_err_t apiModbusPost(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  Form f;
  if (!f.read(r)) return ESP_OK;
  static MbConfig c;                              // ~1 KB: keep it off the stack
  const char* err = mbFromForm(f, c);
  if (err) return sendError(r, 400, err);
  if (!modbusApply(c)) return sendError(r, 500, "Saving to flash failed");
  Serial.println(F("[WEB] Modbus settings saved"));
  return sendJson(r, 200, "{\"ok\":true}");
}

// Reads the posted groups once with the posted line settings and returns raw
// bytes + converted values. Nothing is saved. Takes up to (addresses x timeout),
// at most 15 s and 32 addresses ("stopped":true when not everything was read).
// Only the Modbus task waits meanwhile; DI/DO and MQTT keep running.
static esp_err_t apiModbusTest(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  Form f;
  if (!f.read(r)) return ESP_OK;
  static MbConfig c;
  const char* err = mbFromForm(f, c);
  if (err) return sendError(r, 400, err);
  bool stopped = false;
  String res = modbusTestRead(c, stopped);
  return sendJson(r, 200, String("{\"ok\":true,\"stopped\":") + (stopped ? "true" : "false") + ",\"results\":" + res + "}");
}

// ---- Analog tab ----------------------------------------------------------------
// Form fields per channel n = 1..8: en<n> (0/1), min<n>, max<n> (sensor value at
// 4 mA / 20 mA). Saved in flash and used from the next reading on.
static bool parseNum(String v, float& out) {
  v.trim();
  if (!v.length()) return false;
  char* end = nullptr;
  out = strtof(v.c_str(), &end);
  return end && *end == 0;
}

// Digital tab: which DI / DO are used. Form fields di1..di8, do1..do8 = 1 / 0;
// a field that is not sent keeps its value.
static esp_err_t apiDioGet(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  return sendJson(r, 200, dioCfgJson());
}

static esp_err_t apiDioPost(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  Form f;
  if (!f.read(r)) return ESP_OK;
  uint8_t di = 0, dout = 0;
  for (uint8_t i = 0; i < 8; i++) {
    String n = String(i + 1);
    bool e = f.has(("di" + n).c_str()) ? f.arg("di" + n).toInt() != 0 : dioDiEnabled(i);
    if (e) di |= 1 << i;
    e = f.has(("do" + n).c_str()) ? f.arg("do" + n).toInt() != 0 : dioDoEnabled(i);
    if (e) dout |= 1 << i;
  }
  const char* err = dioCfgSave(di, dout);
  if (err) return sendError(r, 500, err);
  return sendJson(r, 200, "{\"ok\":true}");
}

static esp_err_t apiAiGet(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  return sendJson(r, 200, aiCfgJson());
}

static esp_err_t apiAiPost(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  Form f;
  if (!f.read(r)) return ESP_OK;
  AiUserCfg c[8];
  static char msg[64];
  for (uint8_t i = 0; i < 8; i++) {
    String n = String(i + 1);
    c[i] = aiCfgGet(i);                            // a field that is not sent keeps its value
    if (f.has(("en" + n).c_str())) c[i].en = f.arg("en" + n).toInt() != 0;
    float v;
    if (f.has(("min" + n).c_str())) {
      if (!parseNum(f.arg("min" + n), v)) {
        if (!c[i].en) continue;
        snprintf(msg, sizeof(msg), "AI%u: min must be a number", i + 1); return sendError(r, 400, msg);
      }
      c[i].min = v;
    }
    if (f.has(("max" + n).c_str())) {
      if (!parseNum(f.arg("max" + n), v)) {
        if (!c[i].en) continue;
        snprintf(msg, sizeof(msg), "AI%u: max must be a number", i + 1); return sendError(r, 400, msg);
      }
      c[i].max = v;
    }
  }
  const char* err = aiCfgSave(c);
  if (err) return sendError(r, 400, err);
  Serial.println(F("[WEB] analog settings saved"));
  return sendJson(r, 200, "{\"ok\":true}");
}

// Copy a form field into a settings buffer. Empty password fields keep the old value.
static void take(const Form& f, const char* name, char* dst, size_t n, bool isSecret) {
  if (!f.has(name)) return;
  String v = f.arg(name);
  v.trim();
  if (isSecret && v.length() == 0) return;
  strlcpy(dst, v.c_str(), n);
}

static esp_err_t apiSettingsPost(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  Form f;
  if (!f.read(r)) return ESP_OK;

  LinkMode lm;
  String link = f.arg("link");
  if (!linkModeFromString(link.c_str(), lm)) return sendError(r, 400, "Unknown link mode");
  if (f.has("mqtt_prefix")) {                      // checked before anything is changed
    String pre = f.arg("mqtt_prefix");
    pre.trim();
    const char* err = mqttPrefixError(pre.c_str());
    if (err) return sendError(r, 400, err);
  }
  bool ethStatic = f.has("eth_mode") ? f.arg("eth_mode") == "static" : gSet.ethStatic;
  if (ethStatic) {                                 // checked before anything is changed
    String ip = f.arg("eth_ip"), mk = f.arg("eth_mask"), gw = f.arg("eth_gw"), dn = f.arg("eth_dns");
    ip.trim(); mk.trim(); gw.trim(); dn.trim();
    const char* err = ethStaticError(ip.c_str(), mk.c_str(), gw.c_str(), dn.c_str());
    if (err) return sendError(r, 400, err);
  }

  take(f, "wifi_ssid",  gSet.wifiSsid,  sizeof(gSet.wifiSsid),  false);
  take(f, "wifi_pass",  gSet.wifiPass,  sizeof(gSet.wifiPass),  true);
  take(f, "apn",        gSet.apn,       sizeof(gSet.apn),       false);
  take(f, "sim_pin",    gSet.simPin,    sizeof(gSet.simPin),    true);
  take(f, "mqtt_uri",   gSet.mqttUri,   sizeof(gSet.mqttUri),   false);
  take(f, "mqtt_user",  gSet.mqttUser,  sizeof(gSet.mqttUser),  false);
  take(f, "mqtt_pass",  gSet.mqttPass,  sizeof(gSet.mqttPass),  true);
  take(f, "mqtt_prefix", gSet.mqttPrefix, sizeof(gSet.mqttPrefix), false);
  gSet.ethStatic = ethStatic ? 1 : 0;
  take(f, "eth_ip",     gSet.ethIp,     sizeof(gSet.ethIp),     false);
  take(f, "eth_mask",   gSet.ethMask,   sizeof(gSet.ethMask),   false);
  take(f, "eth_gw",     gSet.ethGw,     sizeof(gSet.ethGw),     false);
  take(f, "eth_dns",    gSet.ethDns,    sizeof(gSet.ethDns),    false);
  take(f, "location",   gSet.location,  sizeof(gSet.location),  false);
  take(f, "name",       gSet.name,      sizeof(gSet.name),      false);
  take(f, "admin_pass", gSet.adminPass, sizeof(gSet.adminPass), true);

  if (!settingsSave()) return sendError(r, 500, "Saving to flash failed");
  modeSelectStore(lm);
  Serial.printf("[WEB] settings saved (link %s) - restarting\n", link.c_str());
  restartAt = millis() + 3000;
  restartPending = true;                           // webconfigService() restarts
  return sendJson(r, 200, "{\"ok\":true,\"restart_ms\":3000}");
}

// ----------------------------------------------------------------------------
//  Firmware update (OTA) from the Settings page
//
//  The page sends firmware.bin as the raw request body. It is written into the
//  other firmware slot (default_8MB.csv: app0 / app1) while the running
//  firmware keeps working. Only when the whole file arrived, is an ESP32-S3
//  image, carries the Ficus-GW id below and passes the image check, the board
//  switches to it and restarts. Anything else: aborted, old firmware stays.
//  Settings (NVS) and the web pages (LittleFS) are not touched.
// ----------------------------------------------------------------------------
// The update itself is in ota.cpp; here only login, answer and restart.
static bool otaBusy = false;

static esp_err_t apiOtaGet(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  const esp_partition_t* run  = esp_ota_get_running_partition();
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
  String j = "{\"version\":\"" FW_VERSION "\",\"running\":\"";
  j += run ? run->label : "?";
  j += "\",\"id\":\"";
  j += otaFirmwareId();
  j += "\",\"max\":";
  j += String(next ? (unsigned long)next->size : 0UL);
  j += "}";
  return sendJson(r, 200, j);
}

static esp_err_t apiOtaPost(httpd_req_t* r) {
  if (!loggedIn(r)) return sendError(r, 401, "Login required");
  if (otaBusy)      return sendError(r, 409, "An update is already running");
  otaBusy = true;
  char version[32];
  int code = 200;
  statusLedOta(true);                              // LED1 / LED2 alternate while it runs
  const char* err = otaReceive(r, code, version, sizeof(version));
  otaBusy = false;
  if (err) { statusLedOta(false); return sendError(r, code, err); }   // old firmware stays
  // success: keep alternating until the restart
  restartAt = millis() + 3000;
  restartPending = true;                           // webconfigService() restarts into it
  String j = "{\"ok\":true,\"version\":\"";
  j += jsonEsc(version);
  j += "\",\"restart_ms\":3000}";
  return sendJson(r, 200, j);
}

// ----------------------------------------------------------------------------
//  Pages and captive portal
// ----------------------------------------------------------------------------
// GET for anything that is not an API: "/" = login or home page, a file from
// data/ if it exists (also without ".html": /settings -> settings.html),
// otherwise back to the home page. That also answers the phone "is there
// internet?" checks (Android /generate_204, Apple /hotspot-detect.html,
// Windows /connecttest.txt ...) so the page pops up after connecting.
static esp_err_t handlePage(httpd_req_t* r) {
  String uri = reqPath(r);
  if (uri.startsWith("/api/")) return sendError(r, 404, "Unknown API");    // never redirect API calls
  if (uri == "/") {
    if (serveFile(r, loggedIn(r) ? "/index.html" : "/login.html")) return ESP_OK;
    httpd_resp_set_type(r, "text/html");
    return httpd_resp_sendstr(r, "<h3>Ficus-GW</h3><p>Web files are missing. Upload them with "
                                 "<code>pio run -t uploadfs</code>.</p>");
  }
  if (serveFile(r, uri)) return ESP_OK;
  if (uri.indexOf('.') < 0 && serveFile(r, uri + ".html")) return ESP_OK;
  return redirectHome(r);
}

// Unknown method / URL (e.g. POST to a page): JSON for /api/, else home page
static esp_err_t notFound(httpd_req_t* r, httpd_err_code_t) {
  if (reqPath(r).startsWith("/api/")) return sendError(r, 404, "Unknown API");
  return redirectHome(r);
}

static void route(const char* uri, httpd_method_t method, esp_err_t (*fn)(httpd_req_t*)) {
  httpd_uri_t u = {};
  u.uri = uri;
  u.method = method;
  u.handler = fn;
  u.user_ctx = nullptr;
  if (httpd_register_uri_handler(server, &u) != ESP_OK)
    Serial.printf("[WEB] could not register %s\n", uri);
}

// ----------------------------------------------------------------------------
//  Public
// ----------------------------------------------------------------------------
bool webconfigFsOk() { return fsOk; }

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

  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.server_port      = 80;
  cfg.stack_size       = 8192;               // handlers build JSON / run the Modbus test
  cfg.task_priority    = 2;                  // below the I/O and Modbus tasks
  cfg.core_id          = 0;                  // I/O runs on core 1
  cfg.max_open_sockets = 6;                  // browsers open several at once
  cfg.lru_purge_enable = true;               // close the oldest idle one when full
  cfg.max_uri_handlers = 20;                       // 18 used - room for a couple more
  cfg.recv_wait_timeout = 5;
  cfg.send_wait_timeout = 5;
  cfg.uri_match_fn     = httpd_uri_match_wildcard;   // "/*" = every other page

  if (httpd_start(&server, &cfg) != ESP_OK) {
    Serial.println(F("[WEB] web server did not start"));
    return;
  }
  // First match wins: the APIs first, the page catch-all last
  route("/api/status",      HTTP_GET,  apiStatus);
  route("/api/login",       HTTP_POST, apiLogin);
  route("/api/logout",      HTTP_POST, apiLogout);
  route("/api/settings",    HTTP_GET,  apiSettingsGet);
  route("/api/settings",    HTTP_POST, apiSettingsPost);
  route("/api/wifi",        HTTP_GET,  apiWifi);
  route("/api/modbus",      HTTP_GET,  apiModbusGet);
  route("/api/modbus",      HTTP_POST, apiModbusPost);
  route("/api/modbus/test", HTTP_POST, apiModbusTest);
  route("/api/ai",          HTTP_GET,  apiAiGet);
  route("/api/ai",          HTTP_POST, apiAiPost);
  route("/api/dio",         HTTP_GET,  apiDioGet);
  route("/api/dio",         HTTP_POST, apiDioPost);
  route("/api/ota",         HTTP_GET,  apiOtaGet);
  route("/api/ota",         HTTP_POST, apiOtaPost);
  route("/*",               HTTP_GET,  handlePage);
  httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, notFound);

  Serial.printf("[AP] config network \"%s\" -> http://%s  (web files %s)\n",
                apSsid, WiFi.softAPIP().toString().c_str(), fsOk ? "OK" : "MISSING");
}

// Called from loop(): captive-portal DNS and the restart after Save
void webconfigService() {
  dns.processNextRequest();
  if (restartPending && (int32_t)(millis() - restartAt) >= 0) {
    Serial.flush();
    ESP.restart();
  }
}