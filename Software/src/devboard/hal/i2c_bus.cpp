#include "i2c_bus.h"

#ifdef HW_UNIFIED_S3

#include "../utils/logging.h"
#include "hal.h"
#include "soc/soc_caps.h"

namespace {

struct SharedI2cBus {
  gpio_num_t sda;
  gpio_num_t scl;
  i2c_master_bus_handle_t handle;
};

// One per I2C controller, which is as many buses as the chip can run.
SharedI2cBus buses[SOC_I2C_NUM];
size_t bus_count = 0;

}  // namespace

i2c_master_bus_handle_t shared_i2c_bus(gpio_num_t sda, gpio_num_t scl) {
  for (size_t i = 0; i < bus_count; i++) {
    if (buses[i].sda == sda && buses[i].scl == scl) {
      return buses[i].handle;
    }
  }
  if (bus_count == SOC_I2C_NUM) {
    logging.printf("I2C: no controller left for a bus on SDA %d, SCL %d\n", sda, scl);
    return nullptr;
  }
  if (!esp32hal->alloc_pins("I2C bus", sda, scl)) {
    return nullptr;
  }

  i2c_master_bus_config_t bus_config = {
      .i2c_port = -1,  // autoselect
      .sda_io_num = sda,
      .scl_io_num = scl,
      .clk_source = I2C_CLK_SRC_DEFAULT,
      .glitch_ignore_cnt = 7,
      .intr_priority = 0,
      .trans_queue_depth = 0,
      .flags =
          {
              .enable_internal_pullup = true,
              .allow_pd = false,
          },
  };
  i2c_master_bus_handle_t handle = nullptr;
  if (i2c_new_master_bus(&bus_config, &handle) != ESP_OK) {
    logging.printf("I2C: could not create a bus on SDA %d, SCL %d\n", sda, scl);
    return nullptr;
  }
  buses[bus_count++] = {sda, scl, handle};
  return handle;
}

#endif  // HW_UNIFIED_S3
