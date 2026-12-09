// =============================================================================
//  Mach-Logic-Pro 1.0  -  Modbus RTU master on RS485 (ADM3485)
//  UART2: RX 17, TX 11, DE 18 (driven HIGH while transmitting)
//
//  Non-blocking: one request at a time, polled from loop(). Reads every
//  register in MB_REGS[] (config.h) as a 32-bit float every MB_POLL_MS.
// =============================================================================
#pragma once
#include <Arduino.h>

void     modbusBegin();
void     modbusService();                       // call every loop()
bool     modbusValue(uint8_t i, float& out);    // false = no valid reading
uint32_t modbusOkCount();
uint32_t modbusErrCount();
void     modbusPrint();                         // serial "mb" command
void     modbusReadRaw(uint8_t id, uint16_t reg, uint8_t count);  // serial "mbread", blocking