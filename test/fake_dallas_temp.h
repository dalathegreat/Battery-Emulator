#ifndef FAKE_DALLAS_TEMP_H
#define FAKE_DALLAS_TEMP_H

#include "../Software/src/devboard/dallas_temp/dallas_temp.h"

// Answers whatever it is sent with the memory of a sensor
class FakeSensorBus : public OneWireBus {
 public:
  FakeSensorBus() : OneWireBus(GPIO_NUM_4) {}

  bool reset() override {
    next_bit = 0;
    return present;
  }
  void write_bit(bool) override {}
  bool read_bit() override;
  bool held_low() const override { return false; }

  bool present = true;
  uint8_t memory[9] = {0, 0, 127, 0x80, 0x7F, 0xFF, 0x0C, 0x10, 0};

 private:
  int next_bit = 0;
};

// A temperature sensor on a bus of its own, which has a port in the board config for as long as it exists
class FakeDallasTemp {
 public:
  explicit FakeDallasTemp(const char* id);
  ~FakeDallasTemp();

  void reads(float celsius);  // the next reading gives this temperature
  void fails();               // the next reading gets no answer

  const DallasTemp& port() const { return sensor; }

 private:
  void take_reading();

  FakeSensorBus bus;
  DallasTemp sensor;
  uint32_t now_ms = 0;
};

#endif
