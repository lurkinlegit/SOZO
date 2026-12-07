#pragma once
#include <Arduino.h>
#include <Wire.h>

// Minimal TCA6408A 8-bit I2C I/O expander driver
class TCA6408 {
public:
  enum Reg : uint8_t { INPUT_PORT = 0x00, OUTPUT_PORT = 0x01, POLARITY = 0x02, CONFIG = 0x03 };

  void begin(TwoWire& wire, uint8_t addr) { _w = &wire; _addr = addr; }
  bool present();
  bool readReg(uint8_t reg, uint8_t& val);
  bool writeReg(uint8_t reg, uint8_t val);

  bool readInputs(uint8_t& v)   { return readReg(INPUT_PORT, v); }
  bool writeOutputs(uint8_t v)  { return writeReg(OUTPUT_PORT, v); }
  bool setDirection(uint8_t m)  { return writeReg(CONFIG, m); }   // 1 = input, 0 = output
  uint8_t address() const       { return _addr; }

private:
  TwoWire* _w    = nullptr;
  uint8_t  _addr = 0x20;
};