#pragma once
#include <Arduino.h>
#include <SPI.h>

// Minimal MCP3208 (12-bit, 8-ch, single-ended) driver
class MCP3208 {
public:
  void     begin(SPIClass& spi, int csPin, uint32_t hz);
  uint16_t read(uint8_t ch);                     // one conversion, 0..4095
  uint16_t readAvg(uint8_t ch, uint8_t samples); // averaged conversion
  // One conversion with a check that the chip answered: the MCP3208 always
  // sends a 0 "null bit" just before the result. A missing chip / open MISO
  // reads it as 1. false = no valid answer.
  bool     readChecked(uint8_t ch, uint16_t& value);

private:
  SPIClass* _spi = nullptr;
  int       _cs  = -1;
  uint32_t  _hz  = 1000000;
};