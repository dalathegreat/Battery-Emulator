#include "datalayer.h"

#include <atomic>

#ifndef UNIT_TEST
#include <freertos/FreeRTOS.h>
#endif

DataLayer datalayer;

namespace {
#ifdef UNIT_TEST
std::atomic_flag contactor_temperature_lock = ATOMIC_FLAG_INIT;

class ContactorTemperatureLockGuard {
 public:
  ContactorTemperatureLockGuard() {
    while (contactor_temperature_lock.test_and_set(std::memory_order_acquire)) {
    }
  }
  ~ContactorTemperatureLockGuard() { contactor_temperature_lock.clear(std::memory_order_release); }
};
#else
portMUX_TYPE contactor_temperature_lock = portMUX_INITIALIZER_UNLOCKED;

class ContactorTemperatureLockGuard {
 public:
  ContactorTemperatureLockGuard() { portENTER_CRITICAL(&contactor_temperature_lock); }
  ~ContactorTemperatureLockGuard() { portEXIT_CRITICAL(&contactor_temperature_lock); }
};
#endif
}  // namespace

void set_contactor_temperature_data(DATALAYER_BATTERY_STATUS_TYPE& status, int16_t temperature_dC, bool valid) {
  ContactorTemperatureLockGuard guard;
  status.temperature_contactor = valid ? temperature_dC : 0;
  status.temperature_contactor_valid = valid;
}

void get_contactor_temperature_data(const DATALAYER_BATTERY_STATUS_TYPE& status, int16_t& temperature_dC,
                                    bool& valid) {
  ContactorTemperatureLockGuard guard;
  temperature_dC = status.temperature_contactor;
  valid = status.temperature_contactor_valid;
}
