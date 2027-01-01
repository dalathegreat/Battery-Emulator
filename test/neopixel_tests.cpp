#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <new>
#include <vector>

#include "../Software/src/lib/adafruit-Adafruit_NeoPixel/Adafruit_NeoPixel.h"
#include "Arduino.h"

static std::vector<int> pins_touched;

// The LED object is created with new, so it starts out in memory that still holds old data. The
// constructor used to take its previous pin from there and make that pin an input: when it was
// GPIO27, a data line of the flash on the ESP32-S3, the board hung at boot.
TEST(NeoPixel, ConstructorTouchesOnlyItsOwnPin) {
  alignas(Adafruit_NeoPixel) int16_t memory[sizeof(Adafruit_NeoPixel) / sizeof(int16_t)];
  std::fill(std::begin(memory), std::end(memory), int16_t{27});

  pins_touched.clear();
  pin_mode_hook = [](uint8_t pin, uint8_t) {
    pins_touched.push_back(pin);
  };
  new (memory) Adafruit_NeoPixel(35, 1);
  pin_mode_hook = nullptr;

  EXPECT_EQ(pins_touched, std::vector<int>{35});
}
