#include "../../studybot_code/StudyBotPower.h"
#include <assert.h>
#include <initializer_list>
#include <stdio.h>

struct FakeBus {
  int registers[256];
  uint8_t selected = 0;
  bool disconnected = false;
  int failedRegister = -1;
  int availableBytes = 0;
  FakeBus() {
    for (int &value : registers)
      value = 0;
    registers[0x03] = 0x4A;
  }
  void beginTransmission(uint8_t address) { assert(address == 0x34); }
  void write(uint8_t reg) { selected = reg; }
  int endTransmission(bool stop) { assert(!stop); return disconnected ? 2 : 0; }
  int requestFrom(uint8_t address, uint8_t count) {
    assert(address == 0x34 && count == 1);
    availableBytes = selected == failedRegister ? 0 : 1;
    return availableBytes;
  }
  int available() { return availableBytes; }
  int read() { availableBytes = 0; return registers[selected]; }
};

int main() {
  FakeBus bus;
  bus.registers[0x00] = 0x28;
  bus.registers[0x01] = 2;
  bus.registers[0xA4] = 78;
  auto state = StudyBotPower::read(bus);
  assert(state.available && state.connected && state.usb && state.charging && state.percent == 78);
  bus.registers[0x01] = 4;
  assert(!StudyBotPower::read(bus).charging);
  bus.registers[0x00] = 8;
  bus.registers[0x01] = 0;
  bus.registers[0xA4] = 0;
  state = StudyBotPower::read(bus);
  assert(state.connected && !state.usb && !state.charging && state.percent == 0);
  bus.registers[0xA4] = 100;
  assert(StudyBotPower::read(bus).percent == 100);
  for (int invalid : {101, 128, 255}) {
    bus.registers[0xA4] = invalid;
    assert(StudyBotPower::read(bus).percent == -1);
  }
  bus.registers[0xA4] = 78;
  bus.failedRegister = 0xA4;
  state = StudyBotPower::read(bus);
  assert(state.available && state.connected && state.percent == -1);
  bus.failedRegister = -1;
  bus.registers[0x00] = 0x20;
  bus.registers[0x01] = 2;
  state = StudyBotPower::read(bus);
  assert(state.available && !state.connected && state.usb && !state.charging && state.percent == -1);
  bus.failedRegister = 0x01;
  assert(!StudyBotPower::read(bus).available);
  bus.failedRegister = -1;
  bus.disconnected = true;
  assert(!StudyBotPower::read(bus).available);
  bus.disconnected = false;
  bus.registers[0x03] = 0;
  assert(!StudyBotPower::read(bus).available);
  puts("Battery, USB, charging, valid empty/full readings and gauge failures passed.");
}
