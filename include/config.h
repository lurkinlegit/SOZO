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
// Only used for AI_MODE_VOLTAGE (if the board is re-populated as a divider).
#define AI_VOLT_DIVIDER_GAIN 1.0f

#define AI_OPEN_MA           3.6f     // < 3.6 mA on 4-20 mA loop => wire break
#define AI_SAT_RAW           4090     // >= this => ADC saturated (>~20 mA)

enum AiMode : uint8_t {
  AI_MODE_4_20MA = 0,   // value scaled 4..20 mA -> engLo..engHi
  AI_MODE_0_20MA,       // value scaled 0..20 mA -> engLo..engHi
  AI_MODE_VOLTAGE,      // value scaled 0..ADC_VREF*gain -> engLo..engHi
  AI_MODE_RAW,          // value = raw counts
  AI_MODE_DISABLED
};

struct AiChannelCfg {
  const char* name;
  AiMode      mode;
  float       engLo;    // engineering value at 4 mA (or 0 mA / 0 V)
  float       engHi;    // engineering value at 20 mA (or full scale)
  const char* unit;
};

// Edit per site: name, mode, range, unit
static const AiChannelCfg AI_CFG[8] = {
  { "AI1", AI_MODE_4_20MA, 0.0f, 100.0f, "%"   },
  { "AI2", AI_MODE_4_20MA, 0.0f, 100.0f, "%"   },
  { "AI3", AI_MODE_4_20MA, 0.0f, 100.0f, "%"   },
  { "AI4", AI_MODE_4_20MA, 0.0f, 100.0f, "%"   },
  { "AI5", AI_MODE_4_20MA, 0.0f, 100.0f, "%"   },
  { "AI6", AI_MODE_4_20MA, 0.0f, 100.0f, "%"   },
  { "AI7", AI_MODE_4_20MA, 0.0f, 100.0f, "%"   },
  { "AI8", AI_MODE_4_20MA, 0.0f, 100.0f, "%"   },
};

// ---------------- Expander bit maps (from DI EXP / DO EXP sheets) ----------------
// DI1..DI8 -> TCA6408A U13 port bit  (DI1=P7 ... DI8=P0)
static const uint8_t DI_BIT[8] = { 7, 6, 5, 4, 3, 2, 1, 0 };
// DO1..DO8 -> TCA6408A U14 port bit  (DO1..4 = P4..P7, DO5..8 = P0..P3)
static const uint8_t DO_BIT[8] = { 4, 5, 6, 7, 0, 1, 2, 3 };

// PC817 pulls the expander pin LOW when the field input is energised.
#define DI_ACTIVE_LOW        1

// ---------------- Relay test mode (Stage 3) ----------------
// 1 = each relay follows its digital input: DI1 ON -> DO1 ON, DI1 OFF -> DO1 OFF,
//     ... DI8 -> DO8. Lets you test every relay with a 24 V signal.
// Can be switched at run time with the serial command "mirror 0" / "mirror 1".
#define DO_MIRROR_DI_DEFAULT 1

// ---------------- Modbus RTU master on RS485 (Stage 3) ----------------
// Test device: Elite 300 energy meter (register map: 32-bit float, low word first)
#define MB_ENABLED           1
#define MB_BAUD              9600
#define MB_SERIAL_CONFIG     SERIAL_8N1
#define MB_SLAVE_ID          1
#define MB_REG_OFFSET        40001     // wire address = register number - 40001 (40100 -> 99)
#define MB_TIMEOUT_MS        300       // max wait for one reply
#define MB_POLL_MS           2000      // read all registers every 2 s
#define MB_FLOAT_LOW_WORD_FIRST 1      // "40100 (LSR) - 40101 (MSR)" in the map

// Registers to read (holding registers, function 03, each a 32-bit float).
// The register number is also the key in the MQTT "modbus" object.
struct MbRegCfg { uint16_t reg; const char* name; const char* unit; };
static const MbRegCfg MB_REGS[] = {
  { 40100, "V_R",  "V" },
  { 40102, "V_Y",  "V" },
  { 40104, "V_B",  "V" },
  { 40114, "I_R",  "A" },
  { 40116, "I_Y",  "A" },
  { 40118, "I_B",  "A" },
  { 40134, "PF_R", ""  },
  { 40136, "PF_Y", ""  },
  { 40138, "PF_B", ""  },
};
#define MB_REG_COUNT (sizeof(MB_REGS) / sizeof(MB_REGS[0]))