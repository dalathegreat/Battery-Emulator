#include "spi_bus.h"

#ifdef HW_UNIFIED_S3

#include "board_config.h"
#include "driver/gpio.h"
#include "hal.h"

bool reserve_spi_bus(uint8_t bus) {
  static bool reserved[2] = {false, false};
  const int index = bus == FSPI ? 0 : 1;
  if (reserved[index]) {
    return true;
  }
  const SpiBus& lines = board_config.spi_buses[index];
  if (!esp32hal->alloc_pins(index == 0 ? "SPI bus fspi" : "SPI bus hspi", lines.sck, lines.mosi, lines.miso)) {
    return false;
  }
  reserved[index] = true;
  return true;
}

void park_spi_chip_selects() {
  const gpio_num_t selects[] = {board_config.mcp2515.cs, board_config.mcp2518fd[0].cs, board_config.mcp2518fd[1].cs,
                                board_config.sd_cs};
  for (gpio_num_t pin : selects) {
    if (pin != GPIO_NUM_NC) {
      gpio_set_level(pin, 1);
      gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    }
  }
}

#endif  // HW_UNIFIED_S3
