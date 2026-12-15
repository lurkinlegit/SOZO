// =============================================================================
//  Mach-Logic-Pro 1.0  -  ESP32-S3-WROOM-1U-N8 pin map
//  Source: CONTROLLER.SchDoc + ESP32-S3_Controller_Pinout (28-11-2026)
// =============================================================================
#pragma once

// ---------------- MCP3208 12-bit ADC (8 analog inputs) - SPI ----------------
#define PIN_ADC_CLK     38
#define PIN_ADC_MISO    39      // MCP3208 DOUT
#define PIN_ADC_MOSI    40      // MCP3208 DIN
#define PIN_ADC_CS      41

// ---------------- I2C bus (DI expander, DO expander, DS3231 RTC) ------------
#define PIN_I2C_SDA     14
#define PIN_I2C_SCL     21

#define PIN_DI_INT      48      // TCA6408A U13 INT (open-drain, 10k pull-up R177)
#define PIN_DO_INT      47      // TCA6408A U14 INT (not needed for outputs)

// ---------------- Status LEDs ----------------
#define PIN_LED1        9
#define PIN_LED2        10

// ---------------- Used later (communication - part 2) ----------------
// W5500 Ethernet (SPI)
#define PIN_ETH_RST     4
#define PIN_ETH_INT     5
#define PIN_ETH_MOSI    6
#define PIN_ETH_MISO    7
#define PIN_ETH_CLK     15
#define PIN_ETH_CS      16
// N706 GSM modem (UART via TXS0102 level shifter, U16)
// !! Board 1.0 wiring is crossed: the nets are named TXD-to-TX / RXD-to-RX, so
//    IO2 ("ESP-UART-TXD") goes through U16 A1/B1 to the modem's MAIN_TXD (pin 18,
//    an OUTPUT) and IO1 ("ESP-UART-RXD") to MAIN_RXD (pin 17, an INPUT).
//    The ESP32 can put its UART on any pin, so the firmware swaps them instead:
#define PIN_GSM_TXD     1       // IO1 -> U16 A2/B2 -> modem MAIN_RXD (pin 17)
#define PIN_GSM_RXD     2       // IO2 <- U16 A1/B1 <- modem MAIN_TXD (pin 18)
#define PIN_GSM_RESET   12      // UC_RESET   (drives transistor, active high)
#define PIN_GSM_PWRKEY  13      // UC_PWRKEY  (drives transistor, active high)
// RS485 (ADM3485)
#define PIN_RS485_RX    17
#define PIN_RS485_DE    18
#define PIN_RS485_TX    11
// CAN (SN65HVD231)
#define PIN_CAN_RX      8
#define PIN_CAN_TX      19