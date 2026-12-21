#include "mode_select.h"
#include <Preferences.h>
#include "board_pins.h"

#define PIN_MODE_BTN        0       // SW2 "BOOT" -> GPIO0 (active LOW)
#define BTN_DEBOUNCE_MS     30
#define MODE_APPLY_DELAY_MS 3000    // apply after 3 s without another press

static Preferences       prefs;
static LinkModeCallback  cb = nullptr;

static LinkMode  active  = LINK_ETH;    // saved + in use
static LinkMode  pending = LINK_ETH;    // chosen with the button, not applied yet
static bool      isPending = false;
static uint32_t  lastPressMs = 0;

// button debounce state
static bool      btnStable = true;      // true = released (pull-up)
static bool      btnLast   = true;
static uint32_t  btnChangeMs = 0;

const char* linkModeName(LinkMode m) {
  switch (m) {
    case LINK_ETH:  return "ETHERNET";
    case LINK_WIFI: return "WIFI";
    case LINK_GSM:  return "GSM";
  }
  return "?";
}

bool linkModeFromString(const char* s, LinkMode& out) {
  if (!strcmp(s, "eth")  || !strcmp(s, "1")) { out = LINK_ETH;  return true; }
  if (!strcmp(s, "wifi") || !strcmp(s, "2")) { out = LINK_WIFI; return true; }
  if (!strcmp(s, "gsm")  || !strcmp(s, "3")) { out = LINK_GSM;  return true; }
  return false;
}

static void save(LinkMode m) {
  prefs.begin("mlp", false);
  prefs.putUChar("link_mode", (uint8_t)m);
  prefs.end();
}

static void commit(LinkMode m) {
  bool changed = (m != active);
  active = pending = m;
  isPending = false;
  save(m);
  Serial.printf("[MODE] link mode = %s (saved)\n", linkModeName(m));
  if (changed && cb) cb(m);
}

void modeSelectBegin(LinkModeCallback onChange) {
  cb = onChange;
  pinMode(PIN_MODE_BTN, INPUT_PULLUP);       // LEDs: netcheck.cpp (fault indication)

  prefs.begin("mlp", true);
  uint8_t v = prefs.getUChar("link_mode", (uint8_t)LINK_ETH);
  prefs.end();
  active = pending = (v <= LINK_GSM) ? (LinkMode)v : LINK_ETH;

  btnStable = btnLast = digitalRead(PIN_MODE_BTN);
  Serial.printf("[MODE] link mode = %s  (BOOT button cycles ETH/WIFI/GSM)\n",
                linkModeName(active));
}

LinkMode modeSelectGet() { return active; }

void modeSelectStore(LinkMode m) { if (m <= LINK_GSM) save(m); }

bool modeSelectSet(LinkMode m) {
  if (m > LINK_GSM) return false;
  commit(m);
  return true;
}

static void serviceButton(uint32_t now) {
  bool raw = digitalRead(PIN_MODE_BTN);
  if (raw != btnLast) { btnLast = raw; btnChangeMs = now; }
  if ((now - btnChangeMs) < BTN_DEBOUNCE_MS || raw == btnStable) return;

  btnStable = raw;
  if (!btnStable) {                                   // pressed (LOW)
    LinkMode base = isPending ? pending : active;
    pending   = (LinkMode)((base + 1) % 3);
    isPending = true;
    lastPressMs = now;
    Serial.printf("[MODE] selected %s - applies in %u s\n",
                  linkModeName(pending), MODE_APPLY_DELAY_MS / 1000);
  }
}

void modeSelectService() {
  uint32_t now = millis();
  serviceButton(now);
  if (isPending && (now - lastPressMs) >= MODE_APPLY_DELAY_MS) {
    if (pending == active) { isPending = false; Serial.println(F("[MODE] unchanged")); }
    else commit(pending);
  }
}