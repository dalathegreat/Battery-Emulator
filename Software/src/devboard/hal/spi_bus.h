#ifndef _SPI_BUS_H_
#define _SPI_BUS_H_

#ifdef HW_UNIFIED_S3

#include <soc/gpio_num.h>
#include <cstdint>

// Reserves an SPI bus's sck, mosi and miso, and the INT line its MCP2518FDs
// share if it has one, as the board config's spi port for it gives them, the
// first time a device on the bus is set up. The devices sharing the bus then
// only reserve their own chip select and interrupt pins.
bool reserve_spi_bus(uint8_t bus);

// Reserves the bus a CAN controller sits on, then its own pins: its chip
// select, and its interrupt unless that is the INT line the bus shares.
bool reserve_spi_device(const char* name, uint8_t bus, gpio_num_t cs, gpio_num_t intr);

// The INT line the MCP2518FDs on a bus share, or GPIO_NUM_NC.
gpio_num_t spi_bus_shared_int(uint8_t bus);

// Drives every configured SPI chip select high, before anything talks on a bus,
// so that a chip whose select line idles low never takes another device's
// traffic for its own.
void park_spi_chip_selects();

#endif  // HW_UNIFIED_S3
#endif  // _SPI_BUS_H_
