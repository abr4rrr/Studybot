#pragma once

#include <stdint.h>

namespace StudyBotPower {

struct State {
  bool available = false;
  bool connected = false;
  bool charging = false;
  bool usb = false;
  int percent = -1;

  bool operator==(const State &other) const {
    return available == other.available && connected == other.connected &&
           charging == other.charging && usb == other.usb && percent == other.percent;
  }
};

// Read-only AXP2101 telemetry; do not change charging or power-rail settings.
template <typename Bus>
int readRegister(Bus &bus, uint8_t reg) {
  bus.beginTransmission(0x34);
  bus.write(reg);
  if (bus.endTransmission(false) != 0)
    return -1;
  if (bus.requestFrom((uint8_t)0x34, (uint8_t)1) != 1) {
    while (bus.available())
      bus.read();
    return -1;
  }
  return bus.read();
}

template <typename Bus>
State read(Bus &bus) {
  State state;
  if (readRegister(bus, 0x03) != 0x4A)
    return state;
  int status1 = readRegister(bus, 0x00);
  int status2 = readRegister(bus, 0x01);
  if (status1 < 0 || status2 < 0)
    return state;
  state.available = true;
  state.connected = (status1 & 0x08) != 0;
  state.usb = (status1 & 0x20) != 0;
  int phase = status2 & 0x07;
  state.charging = state.connected && phase >= 1 && phase <= 3;
  if (state.connected) {
    int percentage = readRegister(bus, 0xA4);
    if (percentage >= 0 && percentage <= 100)
      state.percent = percentage;
  }
  return state;
}

} // namespace StudyBotPower
