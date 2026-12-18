#include "spi_bus.h"

#ifdef HW_UNIFIED_S3

#include "../../lib/mcp2515_lite/async_spi_bus.h"
#include "board_config.h"
#include "driver/gpio.h"
#include "hal.h"

static_assert(kSpiBusMaxDevices == ASYNC_SPI_BUS_MAX_DEVICES,
              "the board config lets a bus carry as many CAN controllers as AsyncSpiBus serves");
static_assert(ASYNC_SPI_BUS_SHARED_INT, "an spi port's int needs the drivers built with ASYNC_SPI_BUS_SHARED_INT=1");

bool reserve_spi_bus(uint8_t bus) {
  static bool reserved[2] = {false, false};
  const int index = bus == FSPI ? 0 : 1;
  if (reserved[index]) {
    return true;
  }
  const SpiBus& lines = board_config.spi_buses[index];
  const char* name = index == 0 ? "SPI bus fspi" : "SPI bus hspi";
  if (lines.intr == GPIO_NUM_NC ? !esp32hal->alloc_pins(name, lines.sck, lines.mosi, lines.miso)
                                : !esp32hal->alloc_pins(name, lines.sck, lines.mosi, lines.miso, lines.intr)) {
    return false;
  }
  reserved[index] = true;
  return true;
}

bool reserve_spi_device(const char* name, uint8_t bus, gpio_num_t cs, gpio_num_t intr) {
  if (!reserve_spi_bus(bus)) {
    return false;
  }
  return intr == spi_bus_shared_int(bus) ? esp32hal->alloc_pins(name, cs) : esp32hal->alloc_pins(name, cs, intr);
}

gpio_num_t spi_bus_shared_int(uint8_t bus) {
  return board_config.spi_buses[bus == FSPI ? 0 : 1].intr;
}

void park_spi_chip_selects() {
  const gpio_num_t selects[] = {board_config.mcp2515.cs,      board_config.mcp2518fd[0].cs,
                                board_config.mcp2518fd[1].cs, board_config.mcp2518fd[2].cs,
                                board_config.mcp2518fd[3].cs, board_config.sd_cs};
  for (gpio_num_t pin : selects) {
    if (pin != GPIO_NUM_NC) {
      gpio_set_level(pin, 1);
      gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    }
  }
}

#endif  // HW_UNIFIED_S3
