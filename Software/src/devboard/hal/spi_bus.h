#ifndef _SPI_BUS_H_
#define _SPI_BUS_H_

#ifdef HW_UNIFIED_S3

#include <cstdint>

// Reserves an SPI bus's sck, mosi and miso, as the board config's spi port for
// it gives them, the first time a device on the bus is set up. The devices
// sharing the bus then only reserve their own chip select and interrupt pins.
bool reserve_spi_bus(uint8_t bus);

// Drives every configured SPI chip select high, before anything talks on a bus,
// so that a chip whose select line idles low never takes another device's
// traffic for its own.
void park_spi_chip_selects();

#endif  // HW_UNIFIED_S3
#endif  // _SPI_BUS_H_
