// =============================================================================
//  Mach-Logic-Pro 1.0  -  application configuration (edit this file)
// =============================================================================
#pragma once
#include <stdint.h>

// ---------------- Timing ----------------
#define SERIAL_BAUD          115200
#define DI_POLL_MS           5        // DI scan period (also triggered by INT)
#define DI_DEBOUNCE_SAMPLES  4        // stable samples needed -> 4 x 5 ms = 20 ms
#define AI_SAMPLE_MS         100      // read all 8 analog channels every 100 ms
#define AI_OVERSAMPLE        16       // conversions averaged per reading
#define AI_FILTER_ALPHA      0.30f    // EMA smoothing (1.0 = no smoothing)
#define PRINT_MS_DEFAULT     1000     // serial report period

// ---------------- I2C addresses ----------------
// TCA6408A: ADDR low = 0x20, ADDR high = 0x21.
// !! On Mach-Logic-Pro 1.0 BOTH expanders have ADDR on a 10k/10k divider
//    (mid-rail, undefined). Recommended fix:
//      DI expander U13: remove R178 -> ADDR = GND  -> 0x20
//      DO expander U14: remove R212 -> ADDR = 3V3  -> 0x21
#define DI_EXP_ADDR          0x20
#define DO_EXP_ADDR          0x21
#define RTC_ADDR             0x68     // DS3231M
#define I2C_FREQ_HZ          400000

// ---------------- MCP3208 ----------------
#define ADC_SPI_HZ           1000000  // MCP3208 max ~1 MHz at 2.7-3.3 V
#define ADC_VREF             3.300f   // VREF = 3V3DC through ferrite L11/L13
#define ADC_FULL_SCALE       4095.0f

// ---------------- Analog front-end ----------------
// Each AI: terminal -> R73(15R) + R89(150R) to ANG-GND, signal taken from top.
#define AI_SHUNT_OHMS        165.0f
#define AI_OPEN_MA           3.6f     // < 3.6 mA on 4-20 mA loop => wire break
#define AI_SAT_RAW           4090     // >= this => ADC saturated (>~20 mA)

// Per-channel settings (enable, min, max) are set on the web page "Analog" tab
// and stored in flash (ai_cfg.cpp). These are the values before anything was
// saved, and after "factory":
//   min = sensor value at 4 mA, max = sensor value at 20 mA
//   value (MQTT) = min at 4 mA ... max at 20 mA;  count (web page) = 0 ... 100 %
#define AI_DEFAULT_ENABLED   1
#define AI_DEFAULT_MIN       0.0f
#define AI_DEFAULT_MAX       100.0f

// ---------------- Expander bit maps (from DI EXP / DO EXP sheets) ----------------
// DI1..DI8 -> TCA6408A U13 port bit  (DI1=P7 ... DI8=P0)
static const uint8_t DI_BIT[8] = { 7, 6, 5, 4, 3, 2, 1, 0 };
// DO1..DO8 -> TCA6408A U14 port bit  (DO1..4 = P4..P7, DO5..8 = P0..P3)
static const uint8_t DO_BIT[8] = { 4, 5, 6, 7, 0, 1, 2, 3 };

// PC817 pulls the expander pin LOW when the field input is energised.
#define DI_ACTIVE_LOW        1

// ---------------- MQTT payload: leave out what is not being read ----------------
// 1 = leave the key out of the telemetry message, 0 = always send it.
// The back-end must treat a missing key as "no sensor" (AI) or "OFF" (DI / DO).
// Modbus: every address configured on the web page is always sent (value, null
// or "COM-ERROR"); "modbus" is left out only when no Modbus is configured.
#define PAYLOAD_SKIP_OPEN_AI     1    // AIn with no sensor (below AI_OPEN_MA) or disabled in AI_CFG
#define PAYLOAD_SKIP_OFF_DI      1    // DIn that is OFF
#define PAYLOAD_SKIP_OFF_DO      1    // DOn that is OFF

// ---------------- Relay control from the cloud (do_cmd.cpp) ----------------
// The cloud sends Modbus RTU frames on <prefix>/<group>/<deviceID>/cmd; this
// board answers as Modbus slave CMD_SLAVE_ID for its own relays
// (DO1..DO8 at address 0x0010..0x0017). Relay state after a power cut: DO_RESTORE_AT_BOOT below.
#define CMD_SLAVE_ID         1        // slave ID the cloud uses for this board
// Functions 05 / 0F / 01 (coils): coil CMD_DO_COIL_BASE + 0..7 = DO1..DO8.
// 05 value FF 00 = ON, 00 00 = OFF.  e.g. 01 05 00 10 FF 00 8D FF = DO1 ON (agreed frame)
#define CMD_DO_COIL_BASE     0x0010
// Function 06 (Write Single Register): register CMD_DO_REG_BASE + 0..7 = DO1..DO8,
// value 1 = ON, 0 = OFF.  e.g. 01 06 00 10 00 01 49 CF = DO1 ON (still accepted)
#define CMD_DO_REG_BASE      0x0010
#define CMD_MAX_AGE_S        300      // reject commands whose "ts" is older (ret 7); needs RTC time
#define CMD_QUEUE_LEN        4        // commands waiting to run (more -> ret 6)

// ---------------- Relay state after a power cut ----------------
// 1 = every relay change is saved in flash (NVS "dostate") and the relays come
//     back in that state after a power cut / reset.  0 = all relays OFF at boot.
#define DO_RESTORE_AT_BOOT   1

// ---------------- Modbus RTU master on RS485 ----------------
// What to read is set on the web page (Modbus tab) and saved in flash. The
// values below are only the FIRST-BOOT DEFAULTS (and what "factory" restores):
// the Elite 300 test meter - holding registers, 32-bit float, low word first.
#define MB_ENABLED             1
#define MB_BAUD                9600      // line: 9600 8N1
#define MB_SLAVE_ID            1
#define MB_TIMEOUT_MS          300       // max wait for one reply
#define MB_POLL_MS             2000      // read everything every 2 s
#define MB_DEFAULT_REG_TYPE    4         // 0 coil, 1 discrete input, 3 input reg, 4 holding reg
#define MB_DEFAULT_DATA_TYPE   4         // 0 int16, 1 uint16, 2 int32, 3 uint32, 4 float32
#define MB_DEFAULT_WORD_ORDER  1         // 0 ABCD, 1 CDAB (low word first), 2 BADC, 3 DCBA
#define MB_DEFAULT_ADDRS       { 40100, 40102, 40104, 40114, 40116, 40118, 40134, 40136, 40138 }
#define MB_REG_OFFSET          40001     // serial "mbread": 40100 -> wire address 99
#define MB_STR_(x)             #x
#define MB_STR(x)              MB_STR_(x)