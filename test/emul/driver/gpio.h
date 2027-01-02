#pragma once

#include <cstdint>

#include "../Arduino.h"
#include "../soc/gpio_num.h"

// Recorded like a digitalWrite(), see get_pin_writes()
inline int gpio_set_level(gpio_num_t pin, uint32_t level) {
  digitalWrite(pin, level);
  return 0;
}

inline int gpio_hold_dis(gpio_num_t) {
  return 0;
}
