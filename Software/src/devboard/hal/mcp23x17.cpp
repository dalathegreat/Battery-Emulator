#include "mcp23x17.h"

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

namespace {

// Registers. Each is a pair, for pins A0-A7 and then for B0-B7, but for IOCON, which is one register at both.
enum : uint8_t {
  IODIR = 0x00,    // 1: input
  IPOL = 0x02,     // 1: input reads inverted
  GPINTEN = 0x04,  // 1: a change drives the interrupt line
  INTCON = 0x08,   // 0: any change does, 1: only a level other than the one in DEFVAL
  IOCON = 0x0A,
  GPPU = 0x0C,  // 1: pull-up on
  GPIO_LEVELS = 0x12,
  OLAT = 0x14,  // Levels of the outputs
  REGISTER_COUNT = 0x16,
};
constexpr uint8_t IOCON_IN_BANK_1 = 0x05;  // Where IOCON is while its BANK bit is set

constexpr uint8_t IOCON_MIRROR = 0x40;      // INTA and INTB both report every change, so either can be wired
constexpr uint8_t IOCON_OPEN_DRAIN = 0x04;  // They only pull low, and leave high to a pull-up

uint8_t iocon_for(const IoExpanderConfig& config) {
  uint8_t iocon = config.interrupt_pin != GPIO_NUM_NC ? IOCON_MIRROR : 0;
  return config.open_drain_interrupt ? iocon | IOCON_OPEN_DRAIN : iocon;
}

void put(uint8_t* pair, uint16_t pins) {
  pair[0] = pins;
  pair[1] = pins >> 8;
}

uint16_t get(const uint8_t* pair) {
  return pair[0] | pair[1] << 8;
}

}  // namespace

Mcp23x17::Mcp23x17(const IoExpanderConfig& config) : iocon(iocon_for(config)) {}

bool Mcp23x17::write_all(const ExpanderPins& pins) {
  uint8_t setup[GPPU + 2] = {};
  put(&setup[IODIR], ~pins.outputs);
  put(&setup[GPINTEN], pins.watched);
  setup[IOCON] = setup[IOCON + 1] = iocon;
  put(&setup[GPPU], pins.pull_ups);

  // IOCON goes first, as it decides how the other registers are reached. Clearing it where it is with BANK set
  // rescues a chip in which noise has set that bit, and only clears interrupt enables that follow otherwise.
  const uint8_t none = 0;
  return write_registers(IOCON_IN_BANK_1, &none, 1) && write_registers(IOCON, &iocon, 1) && write_levels(pins.levels) &&
         write_registers(IODIR, setup, sizeof(setup));
}

bool Mcp23x17::write_levels(uint16_t levels) {
  uint8_t pair[2];
  put(pair, levels);
  return write_registers(OLAT, pair, sizeof(pair));
}

bool Mcp23x17::read(ExpanderPins& pins, bool& intact, uint16_t& levels) {
  uint8_t registers[REGISTER_COUNT];
  if (!read_registers(IODIR, registers, sizeof(registers))) {
    return false;
  }
  pins.outputs = ~get(&registers[IODIR]);
  pins.levels = get(&registers[OLAT]);
  pins.pull_ups = get(&registers[GPPU]);
  pins.watched = get(&registers[GPINTEN]);
  intact = registers[IOCON] == iocon && get(&registers[IPOL]) == 0 && get(&registers[INTCON]) == 0;
  levels = get(&registers[GPIO_LEVELS]);
  return true;
}

// Long enough for the transfer itself, up to 25 bytes, after one of the display's, up to 130 bytes, on the same bus
Mcp23017::Mcp23017(const IoExpanderConfig& config, i2c_master_bus_handle_t bus)
    : Mcp23x17(config), timeout_ms(10 + 1500000 / config.i2c_hz) {
  i2c_device_config_t device_config = {};
  device_config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  device_config.device_address = config.address;
  device_config.scl_speed_hz = config.i2c_hz;
  if (bus == nullptr || i2c_master_bus_add_device(bus, &device_config, &device) != ESP_OK) {
    device = nullptr;
  }
}

bool Mcp23017::read_registers(uint8_t first, uint8_t* values, size_t count) {
  return device != nullptr && i2c_master_transmit_receive(device, &first, 1, values, count, timeout_ms) == ESP_OK;
}

bool Mcp23017::write_registers(uint8_t first, const uint8_t* values, size_t count) {
  uint8_t bytes[1 + REGISTER_COUNT] = {first};
  memcpy(&bytes[1], values, count);
  return device != nullptr && i2c_master_transmit(device, bytes, 1 + count, timeout_ms) == ESP_OK;
}

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#ifdef HW_UNIFIED_S3

#include "i2c_bus.h"

ExpanderChip* create_mcp23017(const IoExpanderConfig& config) {
  return new Mcp23017(config, shared_i2c_bus(config.sda, config.scl));
}

#endif  // HW_UNIFIED_S3
