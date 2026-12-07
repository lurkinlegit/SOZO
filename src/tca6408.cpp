#include "tca6408.h"

bool TCA6408::present() {
  _w->beginTransmission(_addr);
  return _w->endTransmission() == 0;
}

bool TCA6408::readReg(uint8_t reg, uint8_t& val) {
  _w->beginTransmission(_addr);
  _w->write(reg);
  if (_w->endTransmission(false) != 0) return false;   // repeated start
  if (_w->requestFrom((int)_addr, 1) != 1) return false;
  val = (uint8_t)_w->read();
  return true;
}

bool TCA6408::writeReg(uint8_t reg, uint8_t val) {
  _w->beginTransmission(_addr);
  _w->write(reg);
  _w->write(val);
  return _w->endTransmission() == 0;
}