#include "fake_dallas_temp.h"

#include <cmath>
#include <cstring>
#include <vector>

static std::vector<const DallasTemp*> ports;

// The firmware's own goes by the board config, which is not part of the host tests
const DallasTemp* find_dallas_temp(const char* id) {
  for (const DallasTemp* port : ports) {
    if (strcmp(port->id(), id) == 0) {
      return port;
    }
  }
  return nullptr;
}

bool FakeSensorBus::read_bit() {
  const bool bit = memory[next_bit / 8] >> (next_bit % 8) & 1;
  next_bit++;
  return bit;
}

FakeDallasTemp::FakeDallasTemp(const char* id) : sensor(bus, id, id, 0x2200000b5a41c728, 12, 5) {
  ports.push_back(&sensor);
}

FakeDallasTemp::~FakeDallasTemp() {
  std::erase(ports, &sensor);
}

void FakeDallasTemp::reads(float celsius) {
  const int16_t sixteenths = lroundf(celsius * 16);
  bus.memory[0] = sixteenths & 0xFF;
  bus.memory[1] = sixteenths >> 8;
  bus.memory[8] = one_wire_crc8(bus.memory, 8);
  bus.present = true;
  take_reading();
}

void FakeDallasTemp::fails() {
  bus.present = false;
  take_reading();
}

// Every 5 seconds, and it takes one
void FakeDallasTemp::take_reading() {
  for (int i = 0; i < 6000; i++) {
    sensor.update(now_ms++);
  }
}
