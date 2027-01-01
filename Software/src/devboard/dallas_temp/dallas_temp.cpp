#include "dallas_temp.h"

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

#include "../utils/events.h"
#include "../utils/logging.h"

namespace {
// The sensors' commands
constexpr uint8_t CONVERT_T = 0x44;
constexpr uint8_t WRITE_SCRATCHPAD = 0x4E;
constexpr uint8_t READ_SCRATCHPAD = 0xBE;

// 750 ms at the most, whatever the resolution, and time to spare for a command held up on its way
constexpr uint32_t CONVERSION_MS = 1000;

constexpr uint8_t ATTEMPTS = 3;  // at each reading

// The alarm limits have no use here, except that finding other ones tells that the sensor lost power
constexpr uint8_t ALARM_HIGH = 127;
constexpr uint8_t ALARM_LOW = 0x80;  // -128

constexpr int16_t POWER_ON_READING = 85 * 16;  // what the sensor reads until its first conversion

const char* const NO_ANSWER = "no answer, check its wiring and its address";
const char* const NO_DEVICE = "no device found on its bus";
const char* const STOPPED_ANSWERING = "it stopped answering, check its wiring";
const char* const DISTURBED = "disturbed readings, check its wiring and the pull-up resistor";
const char* const RESTARTED = "it restarted while measuring, check its supply";
const char* const BUS_HELD_LOW = "its bus is held low, check for a short or a sensor connected the wrong way round";

// The event a failure raises, or EVENT_NOF_EVENTS for none
EVENTS_ENUM_TYPE event_of(const char* failure) {
  if (failure == BUS_HELD_LOW) {
    return EVENT_ONEWIRE_BUS_ERROR;
  }
  if (failure == STOPPED_ANSWERING || failure == DISTURBED || failure == RESTARTED) {
    return EVENT_DALLAS_TEMP_ERROR;
  }
  return EVENT_NOF_EVENTS;
}

/* The temperature in 1/16 °C. A DS18S20 rounds it to 1/2 °C, and gives the rest in two counters:
   whole degrees - 0.25 + (count per degree - count remaining) / count per degree */
int16_t decode_temperature(const uint8_t* scratchpad, bool ds18s20) {
  const int16_t raw = scratchpad[0] | (scratchpad[1] << 8);
  if (!ds18s20) {
    return raw;
  }
  const int count_remaining = scratchpad[6];
  const int count_per_degree = scratchpad[7];
  if (count_per_degree == 0) {
    return raw * 8;
  }
  return (raw >> 1) * 16 - 4 + 16 * (count_per_degree - count_remaining) / count_per_degree;
}
}  // namespace

DallasTemp::DallasTemp(OneWireBus& bus, const std::string& id, const std::string& name, uint64_t address,
                       uint8_t resolution, uint16_t update_interval_s, uint8_t number)
    : bus_(bus),
      id_(id),
      name_(name),
      fixed_address_(address),
      resolution_(resolution),
      update_interval_ms_(update_interval_s * 1000UL),
      number_(number),
      address_(address) {}

bool DallasTemp::temperature(float& celsius) const {
  const int16_t reading = reading_;
  if (reading == NO_READING) {
    return false;
  }
  celsius = reading / 16.0f;
  return true;
}

bool DallasTemp::update(uint32_t now_ms) {
  if ((step_ == Step::Wait && now_ms - due_ms_ < update_interval_ms_) ||
      (step_ == Step::Collect && now_ms - converting_ms_ < CONVERSION_MS)) {
    return false;
  }
  if (step_ == Step::Wait || step_ == Step::First) {
    due_ms_ = now_ms;
    attempts_ = 0;
    step_ = Step::Convert;
  }

  const char* failure;
  if (step_ == Step::Collect) {
    failure = collect();
    step_ = Step::Wait;
  } else if (address_ == 0) {
    failure = find_address();
  } else {
    failure = start_conversion();
    converting_ms_ = now_ms;
    step_ = Step::Collect;
  }

  if (failure != nullptr) {
    step_ = Step::Convert;
    if (++attempts_ == ATTEMPTS) {
      step_ = Step::Wait;
      reading_ = NO_READING;
      address_ = fixed_address_;  // without one, the sensor is looked for again
      if (bus_.held_low()) {
        failure = BUS_HELD_LOW;
      } else if (has_worked_ && (failure == NO_ANSWER || failure == NO_DEVICE)) {
        failure = STOPPED_ANSWERING;
      }
      report(failure);
    }
  }
  return true;
}

/* Logs a failure once until the sensor works again, and along with an event that was not active yet. The event is
   raised at every failed reading, so it comes back if it is cleared too early, and it is never cleared here. */
void DallasTemp::report(const char* failure) {
  const EVENTS_ENUM_TYPE event = event_of(failure);
  const bool raises_event = event != EVENT_NOF_EVENTS;
  if (!failing_ || (raises_event && get_event_pointer(event)->state != EVENT_STATE_ACTIVE_LATCHED)) {
    failing_ = true;
    LOG_SET_NEXT_SEVERITY(4);  // warning
    logging.printf("Temperature sensor %s: %s\n", name(), failure);
  }
  if (raises_event) {
    set_event_latched(event, event == EVENT_ONEWIRE_BUS_ERROR ? (int16_t)bus_.pin : number_);
  }
}

const char* DallasTemp::find_address() {
  const std::vector<uint64_t> found = bus_.search(2);
  if (found.empty()) {
    return NO_DEVICE;
  }
  if (found.size() > 1) {
    return "several devices on its bus, so its port needs an address";
  }
  if (one_wire_sensor_model(found[0]) == nullptr) {
    return "the device on its bus is not a supported sensor";
  }
  address_ = found[0];
  if (found[0] != logged_address_) {
    logged_address_ = found[0];
    LOG_SET_NEXT_SEVERITY(6);  // info
    logging.printf("Temperature sensor %s: found at %s\n", name(), one_wire_address_text(found[0]).c_str());
  }
  return nullptr;
}

// Sets the resolution every time, as the sensor forgets it without power
const char* DallasTemp::start_conversion() {
  if (!bus_.select(address_)) {
    return NO_ANSWER;
  }
  bus_.write_byte(WRITE_SCRATCHPAD);
  bus_.write_byte(ALARM_HIGH);
  bus_.write_byte(ALARM_LOW);
  if (one_wire_family(address_) != ONE_WIRE_FAMILY_DS18S20) {  // which always measures at its full resolution
    bus_.write_byte(((resolution_ - 9) << 5) | 0x1F);
  }
  if (!bus_.select(address_)) {
    return NO_ANSWER;
  }
  bus_.write_byte(CONVERT_T);
  return nullptr;
}

const char* DallasTemp::collect() {
  if (!bus_.select(address_)) {
    return NO_ANSWER;
  }
  bus_.write_byte(READ_SCRATCHPAD);
  uint8_t scratchpad[9];  // temperature, alarm limits, configuration, reserved byte, two counters, checksum
  bool answered = false;
  for (uint8_t& byte : scratchpad) {
    byte = bus_.read_byte();
    answered = answered || byte != 0xFF;
  }
  if (!answered) {
    return NO_ANSWER;
  }
  // A line held low reads as zeros, whose checksum is zero too, but these bits are always set
  if (one_wire_crc8(scratchpad, 8) != scratchpad[8] || (scratchpad[4] & 0x1F) != 0x1F) {
    return DISTURBED;
  }
  int16_t reading = decode_temperature(scratchpad, one_wire_family(address_) == ONE_WIRE_FAMILY_DS18S20);
  if (reading == POWER_ON_READING && (scratchpad[2] != ALARM_HIGH || scratchpad[3] != ALARM_LOW)) {
    return RESTARTED;
  }
  reading &= ~((1 << (12 - resolution_)) - 1);  // the bits below the resolution, which may be undefined
  reading_ = reading;
  has_worked_ = true;
  if (failing_) {
    failing_ = false;
    LOG_SET_NEXT_SEVERITY(5);  // notice
    logging.printf("Temperature sensor %s: working now\n", name());
  }
  return nullptr;
}

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#ifdef HW_UNIFIED_S3

#include <Arduino.h>
#include "../hal/board_config.h"

static std::vector<DallasTemp*> sensors;

void init_dallas_temps() {
  for (const DallasTempPort& port : board_config.dallas_temps) {
    sensors.push_back(new DallasTemp(one_wire_bus(port.bus), port.id, port.name, port.address, port.resolution,
                                     port.update_interval_s, sensors.size() + 1));
  }
}

void update_dallas_temps() {
  for (DallasTemp* sensor : sensors) {
    if (sensor->update(millis())) {
      return;
    }
  }
}

const std::vector<DallasTemp*>& dallas_temps() {
  return sensors;
}

const DallasTemp* find_dallas_temp(const char* id) {
  for (const DallasTemp* sensor : sensors) {
    if (strcmp(sensor->id(), id) == 0) {
      return sensor;
    }
  }
  return nullptr;
}

#endif  // HW_UNIFIED_S3
