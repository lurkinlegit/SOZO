// =============================================================================
//  Mach-Logic-Pro 1.0  -  Firmware update (OTA) from the web page (see ota.h)
// =============================================================================
#include "ota.h"
#include <Update.h>
#include <esp_ota_ops.h>
#include "uplink.h"                       // FW_VERSION

#define FW_ID_TAG  "FICUSGW-FW-ID:"
// In every Ficus-GW firmware (returned by otaFirmwareId(), so the linker keeps it).
static const char FW_ID[] = FW_ID_TAG FW_VERSION;

const char* otaFirmwareId() { return FW_ID; }

// Finds FW_ID_TAG followed by a version in the uploaded stream, also when it
// is split between two chunks. The tag alone (the search pattern itself, which
// is also in every firmware, with no version after it) does not count.
struct FwIdScan {
  uint8_t tail[48];                       // end of the previous chunk
  size_t  tailLen = 0;
  bool    found = false;
  char    version[32] = "";

  void feed(const uint8_t* p, size_t n) {
    static uint8_t win[sizeof(tail) + 4096];
    while (n && !found) {
      size_t take = n > 4096 ? 4096 : n;
      size_t w = tailLen;
      memcpy(win, tail, tailLen);
      memcpy(win + w, p, take);
      w += take;
      scan(win, w);
      tailLen = w < sizeof(tail) ? w : sizeof(tail);
      memcpy(tail, win + w - tailLen, tailLen);
      p += take;
      n -= take;
    }
  }

 private:
  void scan(const uint8_t* b, size_t w) {
    const size_t tl = sizeof(FW_ID_TAG) - 1;
    for (size_t i = 0; i + tl <= w; i++) {
      if (memcmp(b + i, FW_ID_TAG, tl)) continue;
      size_t j = i + tl, k = 0;
      while (j < w && b[j] >= 32 && b[j] <= 126 && k < sizeof(version) - 1) version[k++] = (char)b[j++];
      if (j >= w) return;                 // cut at the chunk end: the tail carries it to the next one
      if (b[j] == 0 && k) { version[k] = 0; found = true; return; }
    }
  }
};

static const char* fail(int& code, int c, const char* msg) {
  if (Update.isRunning()) Update.abort();
  code = c;
  Serial.printf("[OTA] failed: %s - old firmware stays\n", msg);
  return msg;
}

const char* otaReceive(httpd_req_t* r, int& code, char* version, size_t versionLen) {
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
  size_t len = r->content_len;
  if (!next)              return fail(code, 500, "No free firmware slot on this board");
  if (len < OTA_MIN_SIZE) return fail(code, 400, "File too small - choose the firmware .bin file");
  if (len > next->size)   return fail(code, 400, "File too large for the firmware slot");
  Serial.printf("[OTA] receiving firmware, %u bytes -> slot %s\n", (unsigned)len, next->label);
  if (!Update.begin(len, U_FLASH)) return fail(code, 500, Update.errorString());

  static uint8_t buf[4096];               // web handlers run one at a time
  static FwIdScan id;
  id = FwIdScan();
  size_t got = 0;
  int timeouts = 0, lastPct = 0;
  while (got < len) {
    size_t want = len - got < sizeof(buf) ? len - got : sizeof(buf);
    int n = httpd_req_recv(r, (char*)buf, want);
    if (n == HTTPD_SOCK_ERR_TIMEOUT) {
      if (++timeouts > 6) return fail(code, 408, "Upload stalled - try again");   // ~30 s
      continue;
    }
    if (n <= 0) return fail(code, 400, "Upload interrupted - try again");
    timeouts = 0;
    if (got == 0) {                       // image header: magic 0xE9, chip id at byte 12..13
      if (n < 16 || buf[0] != 0xE9) return fail(code, 400, "Not a firmware image - choose the firmware .bin file");
      if ((buf[12] | (buf[13] << 8)) != 9) return fail(code, 400, "Firmware is not for the ESP32-S3");
    }
    id.feed(buf, n);
    if (Update.write(buf, n) != (size_t)n) return fail(code, 500, Update.errorString());
    got += n;
    int pct = (int)(got * 100 / len);
    if (pct >= lastPct + 10) { lastPct = pct - pct % 10; Serial.printf("[OTA] %d %%\n", lastPct); }
  }
  if (!id.found) return fail(code, 400, "This file is not a Ficus-GW firmware");
  if (!Update.end()) return fail(code, 400, Update.errorString());   // image check + switch slot

  strlcpy(version, id.version, versionLen);
  Serial.printf("[OTA] firmware %s written and checked - restarting into it\n", version);
  code = 200;
  return nullptr;
}