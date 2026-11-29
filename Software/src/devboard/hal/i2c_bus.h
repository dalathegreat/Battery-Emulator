#ifndef _I2C_BUS_H_
#define _I2C_BUS_H_

#ifdef HW_UNIFIED_S3

#include <soc/gpio_num.h>
#include "driver/i2c_master.h"

// The I2C master bus on these pins, created the first time a device asks for
// it. Devices on the same pair of pins - the display and the precharge DAC on a
// board's one I2C header - get the same bus, rather than each trying to claim
// the pins for a bus of its own. Returns nullptr, having logged why, when the
// bus cannot be set up.
i2c_master_bus_handle_t shared_i2c_bus(gpio_num_t sda, gpio_num_t scl);

#endif  // HW_UNIFIED_S3
#endif  // _I2C_BUS_H_
