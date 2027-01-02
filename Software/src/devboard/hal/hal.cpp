#include "hal.h"

#include <Arduino.h>

// Board headers are included at file scope. They used to be included inside
// init_hal(), which only worked as long as each one held nothing but a class
// definition: a free function in a header included there is a function
// definition inside a function body, which C++ does not allow, and any type
// declared there becomes local to init_hal() rather than global.
#if defined(HW_UNIFIED)
#include "board_config.h"
#include "driver/gpio.h"
#include "hw_unified.h"
#include "io_expander.h"
#include "spi_bus.h"
#elif defined(HW_LILYGO)
#include "hw_lilygo.h"
#elif defined(HW_LILYGO2CAN)
#include "hw_lilygo2can.h"
#elif defined(HW_STARK)
#include "hw_stark.h"
#elif defined(HW_3LB)
#include "hw_3LB.h"
#elif defined(HW_BECOM)
#include "hw_becom.h"
#elif defined(HW_WAVESHARE)
#include "hw_waveshare.h"
#elif defined(HW_DEVKIT)
#include "hw_devkit.h"
#elif defined(HW_DFROBOT_EDGE101)
#include "hw_dfrobot_edge101.h"
#else
#error "No HW defined."
#endif

Esp32Hal* esp32hal = nullptr;

#if defined(HW_UNIFIED) && defined(CONFIG_IDF_TARGET_ESP32S3)
// Takes IO19 and IO20 off the USB port right away. A port the settings leave unused never sets its pins up,
// and USB would go on holding IO20 high. gpio_config() turns off both the USB pads and that pull-up.
static void release_usb_pins() {
  gpio_config_t config = {};
  config.pin_bit_mask = (1ULL << GPIO_NUM_19) | (1ULL << GPIO_NUM_20);
  config.mode = GPIO_MODE_DISABLE;
  gpio_config(&config);
}
#endif

void init_hal() {
#if defined(HW_UNIFIED)
  // Reads and validates the stored board config before anything asks the HAL for
  // a pin. When there is no file, every accessor returns GPIO_NUM_NC and the
  // firmware comes up in minimal mode.
  init_board_config();
#ifdef CONFIG_IDF_TARGET_ESP32S3
  if (board_config.usb_pins_claimed) {
    release_usb_pins();
  }
#endif
  esp32hal = new UnifiedHal();
  park_spi_chip_selects();
  init_io_expanders();
#elif defined(HW_LILYGO)
  esp32hal = new LilyGoHal();
#elif defined(HW_LILYGO2CAN)
  esp32hal = new LilyGo2CANHal();
#elif defined(HW_STARK)
  esp32hal = new StarkHal();
#elif defined(HW_3LB)
  esp32hal = new ThreeLBHal();
#elif defined(HW_BECOM)
  esp32hal = new BEComHal();
#elif defined(HW_WAVESHARE)
  esp32hal = new WaveshareS3Rs485CanHal();
#elif defined(HW_DEVKIT)
  esp32hal = new DevKitHal();
#elif defined(HW_DFROBOT_EDGE101)
  esp32hal = new DFRobotEdge101Hal();
#endif
}

bool Esp32Hal::system_booted_up() {
  return milliseconds(millis()) > BOOTUP_TIME();
}
