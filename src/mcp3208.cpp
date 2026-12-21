#include "mcp3208.h"

void MCP3208::begin(SPIClass& spi, int csPin, uint32_t hz) {
  _spi = &spi;
  _cs  = csPin;
  _hz  = hz;
  pinMode(_cs, OUTPUT);
  digitalWrite(_cs, HIGH);
}

uint16_t MCP3208::read(uint8_t ch) {
  uint16_t v;
  readChecked(ch, v);
  return v;
}

bool MCP3208::readChecked(uint8_t ch, uint16_t& value) {
  ch &= 0x07;
  // Byte0: 0 0 0 0 0 START SGL D2 | Byte1: D1 D0 x x x x x x | Byte2: don't care
  const uint8_t b0 = 0x06 | (ch >> 2);
  const uint8_t b1 = (uint8_t)((ch & 0x03) << 6);

  _spi->beginTransaction(SPISettings(_hz, MSBFIRST, SPI_MODE0));
  digitalWrite(_cs, LOW);
  _spi->transfer(b0);
  const uint8_t hi = _spi->transfer(b1);
  const uint8_t lo = _spi->transfer(0x00);
  digitalWrite(_cs, HIGH);
  _spi->endTransaction();

  // hi = ? ? ? 0 B11 B10 B9 B8   (bit 4 = null bit, always 0 from a real chip)
  value = (uint16_t)(((hi & 0x0F) << 8) | lo);
  return (hi & 0x10) == 0;
}

uint16_t MCP3208::readAvg(uint8_t ch, uint8_t samples) {
  if (samples == 0) samples = 1;
  uint32_t sum = 0;
  for (uint8_t i = 0; i < samples; i++) sum += read(ch);
  return (uint16_t)((sum + samples / 2) / samples);
}