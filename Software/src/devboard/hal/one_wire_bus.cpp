#include "one_wire_bus.h"

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

#include <stdio.h>
#include <algorithm>

namespace {
// Commands every 1-Wire device takes after a reset
constexpr uint8_t MATCH_ROM = 0x55;
constexpr uint8_t SEARCH_ROM = 0xF0;

// Failed passes after which a search settles for what it has found
constexpr int SEARCH_RETRIES = 3;

int hex_digit(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}
}  // namespace

bool parse_one_wire_address(const char* text, uint64_t& address) {
  if (text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) {
    return false;
  }
  uint64_t value = 0;
  int digits = 0;
  for (const char* c = text + 2; *c != '\0'; c++) {
    const int digit = hex_digit(*c);
    if (digit < 0 || ++digits > 16) {
      return false;
    }
    value = (value << 4) | digit;
  }
  if (digits != 16) {
    return false;
  }
  address = value;
  return true;
}

std::string one_wire_address_text(uint64_t address) {
  // In two halves: the firmware's nano printf has no 64-bit formats
  char text[19];
  snprintf(text, sizeof(text), "0x%08lx%08lx", (unsigned long)(address >> 32), (unsigned long)(address & 0xFFFFFFFF));
  return text;
}

bool one_wire_address_valid(uint64_t address) {
  uint8_t bytes[7];
  for (size_t i = 0; i < sizeof(bytes); i++) {
    bytes[i] = address >> (8 * i);
  }
  // A line held low reads as zeros, whose checksum is zero too
  return address != 0 && one_wire_crc8(bytes, sizeof(bytes)) == address >> 56;
}

const char* one_wire_sensor_model(uint64_t address) {
  switch (one_wire_family(address)) {
    case ONE_WIRE_FAMILY_DS18S20:
      return "DS18S20";
    case ONE_WIRE_FAMILY_DS1822:
      return "DS1822";
    case ONE_WIRE_FAMILY_DS18B20:
      return "DS18B20";
    default:
      return nullptr;
  }
}

uint8_t one_wire_crc8(const uint8_t* data, size_t length) {
  uint8_t crc = 0;
  for (size_t i = 0; i < length; i++) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; bit++) {
      crc = crc & 1 ? (crc >> 1) ^ 0x8C : crc >> 1;  // x^8 + x^5 + x^4 + 1, lowest bit first
    }
  }
  return crc;
}

void OneWireBus::write_byte(uint8_t value) {
  for (int bit = 0; bit < 8; bit++) {
    write_bit((value >> bit) & 1);
  }
}

uint8_t OneWireBus::read_byte() {
  uint8_t value = 0;
  for (int bit = 0; bit < 8; bit++) {
    value |= read_bit() << bit;
  }
  return value;
}

bool OneWireBus::select(uint64_t address) {
  if (!reset()) {
    return false;
  }
  write_byte(MATCH_ROM);
  for (int byte = 0; byte < 8; byte++) {
    write_byte(address >> (8 * byte));
  }
  return true;
}

/* Finds one device. For every bit of the address, all devices still in the pass send its value and
   then the opposite: two lows mean that there are devices with a 0 and with a 1. The pass picks one,
   and the devices with the other drop out until the next reset.

   address and branch are those of the previous pass, which is followed up to branch, the last bit
   where it picked a 0 over a 1 (-1 for none). There the 1 is picked. A failed pass changes neither. */
bool OneWireBus::search_pass(uint64_t& address, int& branch) {
  if (!reset()) {
    return false;
  }
  write_byte(SEARCH_ROM);
  uint64_t found = 0;
  int next_branch = -1;
  for (int bit = 0; bit < 64; bit++) {
    const bool value = read_bit();
    const bool opposite = read_bit();
    if (value && opposite) {
      return false;  // nobody is left in the pass
    }
    bool pick = value;
    if (!value && !opposite) {
      pick = bit < branch ? (address >> bit) & 1 : bit == branch;
      if (!pick) {
        next_branch = bit;
      }
    }
    found |= (uint64_t)pick << bit;
    write_bit(pick);
  }
  if (!one_wire_address_valid(found)) {
    return false;
  }
  address = found;
  branch = next_branch;
  return true;
}

std::vector<uint64_t> OneWireBus::search(size_t max_devices) {
  std::vector<uint64_t> found;
  uint64_t address = 0;
  int branch = -1;
  int failures = 0;
  while (found.size() < max_devices && failures < SEARCH_RETRIES) {
    if (!search_pass(address, branch) || std::find(found.begin(), found.end(), address) != found.end()) {
      failures++;
      continue;
    }
    found.push_back(address);
    if (branch < 0) {
      break;
    }
  }
  return found;
}

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#ifdef HW_UNIFIED_S3

#include "../utils/events.h"
#include "../utils/logging.h"
#include "board_config.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "hal.h"
#include "hal/gpio_ll.h"

namespace {

// In us, with what the sensors' datasheets ask for
constexpr uint32_t RESET_LOW_US = 500;       // 480 or more
constexpr uint32_t PRESENCE_SAMPLE_US = 70;  // devices pull low from at most 60 to at least 75 after the reset pulse
constexpr uint32_t RESET_REST_US = 430;      // 480 or more from the end of the reset pulse
constexpr uint32_t SLOT_US = 75;             // 60 or more, and then time for the line to rise
constexpr uint32_t WRITE_0_LOW_US = 60;      // 60 to 120
constexpr uint32_t WRITE_1_LOW_US = 5;       // 1 to 15
constexpr uint32_t READ_LOW_US = 3;          // 1 or more
constexpr uint32_t READ_SAMPLE_US = 13;      // a device holds its bit for 15 from the start of the slot

// Timed by the CPU, with interrupts off for 75 us at most, on the core of the calling task only
class GpioOneWireBus : public OneWireBus {
 public:
  explicit GpioOneWireBus(const OneWirePort& port) : OneWireBus(port.pin), id(port.id) {}

  const std::string id;

  void begin() {
    if (!esp32hal->alloc_pins("1-Wire bus", pin)) {
      return;
    }
    gpio_config_t config = {};
    config.pin_bit_mask = 1ULL << pin;
    config.mode = GPIO_MODE_INPUT_OUTPUT_OD;
    config.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_set_level(pin, 1);
    ready = gpio_config(&config) == ESP_OK;
  }

  bool held_low() const override { return ready && gpio_ll_get_level(&GPIO, pin) == 0; }

  bool IRAM_ATTR reset() override {
    if (!ready || held_low()) {
      return false;
    }
    gpio_ll_set_level(&GPIO, pin, 0);
    esp_rom_delay_us(RESET_LOW_US);
    portENTER_CRITICAL(&mux);
    gpio_ll_set_level(&GPIO, pin, 1);
    esp_rom_delay_us(PRESENCE_SAMPLE_US);
    const bool present = gpio_ll_get_level(&GPIO, pin) == 0;
    portEXIT_CRITICAL(&mux);
    esp_rom_delay_us(RESET_REST_US);
    return present && !held_low();
  }

  void IRAM_ATTR write_bit(bool bit) override {
    const uint32_t low_us = bit ? WRITE_1_LOW_US : WRITE_0_LOW_US;
    portENTER_CRITICAL(&mux);
    gpio_ll_set_level(&GPIO, pin, 0);
    esp_rom_delay_us(low_us);
    gpio_ll_set_level(&GPIO, pin, 1);
    portEXIT_CRITICAL(&mux);
    esp_rom_delay_us(SLOT_US - low_us);
  }

  bool IRAM_ATTR read_bit() override {
    portENTER_CRITICAL(&mux);
    gpio_ll_set_level(&GPIO, pin, 0);
    esp_rom_delay_us(READ_LOW_US);
    gpio_ll_set_level(&GPIO, pin, 1);
    esp_rom_delay_us(READ_SAMPLE_US - READ_LOW_US);
    const bool bit = gpio_ll_get_level(&GPIO, pin) != 0;
    portEXIT_CRITICAL(&mux);
    esp_rom_delay_us(SLOT_US - READ_SAMPLE_US);
    return bit;
  }

 private:
  bool ready = false;
  portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
};

std::vector<GpioOneWireBus*> buses;  // one for each of board_config.one_wire

}  // namespace

void init_one_wire_buses() {
  for (const OneWirePort& port : board_config.one_wire) {
    buses.push_back(new GpioOneWireBus(port));
    buses.back()->begin();
  }
}

OneWireBus& one_wire_bus(size_t index) {
  return *buses[index];
}

void log_one_wire_devices() {
  for (GpioOneWireBus* bus : buses) {
    const std::vector<uint64_t> found = bus->search();
    if (found.empty()) {
      const bool held_low = bus->held_low();
      LOG_SET_NEXT_SEVERITY(4);  // warning
      logging.printf("1-Wire bus %s on IO%d: %s\n", bus->id.c_str(), (int)bus->pin,
                     held_low ? "held low, check for a short or a sensor connected the wrong way round"
                              : "no devices found, check the wiring and the pull-up resistor");
      if (held_low) {
        set_event_latched(EVENT_ONEWIRE_BUS_ERROR, bus->pin);
      }
      continue;
    }
    LOG_SET_NEXT_SEVERITY(6);  // info
    logging.printf("1-Wire bus %s on IO%d: %u device(s) found\n", bus->id.c_str(), (int)bus->pin,
                   (unsigned)found.size());
    for (uint64_t address : found) {
      const char* model = one_wire_sensor_model(address);
      LOG_SET_NEXT_SEVERITY(6);  // info
      logging.printf("1-Wire bus %s: %s (%s)\n", bus->id.c_str(), one_wire_address_text(address).c_str(),
                     model != nullptr ? model : "not supported");
    }
  }
}

#endif  // HW_UNIFIED_S3
