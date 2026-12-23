#ifndef _ONE_WIRE_BUS_H_
#define _ONE_WIRE_BUS_H_

// Unified firmware only. The host tests build the protocol, on a simulated bus.
#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

#include <soc/gpio_num.h>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

/* The address of a 1-Wire device as one number: a checksum in the top byte, then the serial number,
   and the family code in the lowest byte. Written as "0x" and 16 hex digits. No device has 0. */
bool parse_one_wire_address(const char* text, uint64_t& address);  // false when it is not written that way
std::string one_wire_address_text(uint64_t address);
bool one_wire_address_valid(uint64_t address);  // whether the checksum matches

inline uint8_t one_wire_family(uint64_t address) {
  return address & 0xFF;
}
constexpr uint8_t ONE_WIRE_FAMILY_DS18S20 = 0x10;  // and the DS1820 before it
constexpr uint8_t ONE_WIRE_FAMILY_DS1822 = 0x22;
constexpr uint8_t ONE_WIRE_FAMILY_DS18B20 = 0x28;

// Which of the supported temperature sensors has this address, or nullptr for any other device
const char* one_wire_sensor_model(uint64_t address);

// The checksum of 1-Wire addresses and of the sensors' memory
uint8_t one_wire_crc8(const uint8_t* data, size_t length);

// The master's side of a 1-Wire bus. A subclass provides the reset pulse and the single bits.
class OneWireBus {
 public:
  explicit OneWireBus(gpio_num_t pin) : pin(pin) {}
  virtual ~OneWireBus() = default;

  const gpio_num_t pin;

  // Starts every transaction. True when at least one device answers.
  virtual bool reset() = 0;
  virtual void write_bit(bool bit) = 0;
  virtual bool read_bit() = 0;

  // Whether something pulls the line low between transactions, so that none can work
  virtual bool held_low() const = 0;

  void write_byte(uint8_t value);
  uint8_t read_byte();

  // Resets the bus and picks the one device that takes the next command. True when any device is
  // there, so not a sign that this one is.
  bool select(uint64_t address);

  // The addresses of the devices on the bus, up to max_devices. Takes about 15 ms for each.
  std::vector<uint64_t> search(size_t max_devices = 32);

 private:
  bool search_pass(uint64_t& address, int& branch);
};

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#ifdef HW_UNIFIED_S3
// Claims and sets up the pins of the board config's one_wire ports
void init_one_wire_buses();

// The bus of board_config.one_wire[index]
OneWireBus& one_wire_bus(size_t index);

// Lists the addresses of the devices on every bus in the log
void log_one_wire_devices();
#endif  // HW_UNIFIED_S3

#endif  // _ONE_WIRE_BUS_H_
