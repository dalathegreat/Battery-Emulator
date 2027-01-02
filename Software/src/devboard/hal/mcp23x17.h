#ifndef _MCP23X17_H_
#define _MCP23X17_H_

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

#include "driver/i2c_master.h"
#include "io_expander.h"

/* Microchip's MCP23x17, a GPIO expander with 16 pins: what their registers do, whatever bus they are on. The
   MCP23017 below has them on I2C. The MCP23S17 has the same ones on SPI. */
class Mcp23x17 : public ExpanderChip {
 public:
  explicit Mcp23x17(const IoExpanderConfig& config);

  bool write_all(const ExpanderPins& pins) override;
  bool write_levels(uint16_t levels) override;
  bool read(ExpanderPins& pins, bool& intact, uint16_t& levels) override;

 protected:
  // Read and write registers that follow each other, starting with first.
  virtual bool read_registers(uint8_t first, uint8_t* values, size_t count) = 0;
  virtual bool write_registers(uint8_t first, const uint8_t* values, size_t count) = 0;

 private:
  const uint8_t iocon;  // The chip's configuration register
};

class Mcp23017 : public Mcp23x17 {
 public:
  // Without a bus, when it could not be set up, this is a chip that does not answer.
  Mcp23017(const IoExpanderConfig& config, i2c_master_bus_handle_t bus);

 protected:
  bool read_registers(uint8_t first, uint8_t* values, size_t count) override;
  bool write_registers(uint8_t first, const uint8_t* values, size_t count) override;

 private:
  i2c_master_dev_handle_t device = nullptr;
  const int timeout_ms;
};

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#endif  // _MCP23X17_H_
