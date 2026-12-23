#ifndef _DALLAS_TEMP_H_
#define _DALLAS_TEMP_H_

// Unified firmware only. The host tests build the logic, on a simulated bus.
#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

#include <atomic>
#include <string>
#include <vector>
#include "../hal/one_wire_bus.h"

// A DS18B20, DS18S20 or DS1822 temperature sensor on a 1-Wire bus
class DallasTemp {
 public:
  // An address of 0 stands for the only device on the bus. The number is the data of the sensor's event.
  DallasTemp(OneWireBus& bus, const std::string& id, const std::string& name, uint64_t address, uint8_t resolution,
             uint16_t update_interval_s, uint8_t number = 1);

  // Starts a reading when one is due, and collects it a second later. True when that used the bus,
  // which takes up to 35 ms.
  bool update(uint32_t now_ms);

  const char* id() const { return id_.c_str(); }
  const char* name() const { return name_.c_str(); }
  uint64_t address() const { return address_; }  // 0 until a sensor without one in its port is found

  // The last reading in °C. False before the first one and while the sensor fails.
  bool temperature(float& celsius) const;

 private:
  enum class Step : uint8_t { First, Convert, Collect, Wait };

  // The steps of a reading. Each returns what went wrong, or nullptr.
  const char* find_address();
  const char* start_conversion();
  const char* collect();

  void report(const char* failure);

  OneWireBus& bus_;
  const std::string id_;
  const std::string name_;
  const uint64_t fixed_address_;  // the one in its port, if any
  const uint8_t resolution_;
  const uint32_t update_interval_ms_;
  const uint8_t number_;
  std::atomic<uint64_t> address_;

  Step step_ = Step::First;
  uint32_t due_ms_ = 0;          // when the current reading was due
  uint32_t converting_ms_ = 0;   // when its conversion started
  uint8_t attempts_ = 0;         // failed ones at the current reading
  bool failing_ = false;         // the last reading failed, which has been logged
  bool has_worked_ = false;      // since boot
  uint64_t logged_address_ = 0;  // where a sensor without an address in its port was found

  // In 1/16 °C. Read from other tasks.
  static constexpr int16_t NO_READING = INT16_MIN;
  std::atomic<int16_t> reading_{NO_READING};
};

// The sensor whose port has this id, or nullptr. The host tests, without a board config, have their own.
const DallasTemp* find_dallas_temp(const char* id);

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#ifdef HW_UNIFIED_S3
// Sets up the sensors of the board config's dallas_temp ports. Call after init_one_wire_buses().
void init_dallas_temps();

// Keeps the readings current. Call from one task only, often: a call serves one sensor at most.
void update_dallas_temps();

// The sensors, in the order of the file
const std::vector<DallasTemp*>& dallas_temps();
#endif  // HW_UNIFIED_S3

#endif  // _DALLAS_TEMP_H_
