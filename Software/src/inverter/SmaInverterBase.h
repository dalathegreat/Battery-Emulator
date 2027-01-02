#ifndef _SMA_INVERTER_BASE_H
#define _SMA_INVERTER_BASE_H

#include <Arduino.h>
#include "../datalayer/datalayer.h"
#include "../devboard/hal/hal.h"
#include "../devboard/hal/io_pins.h"
#include "../devboard/utils/system_clock.h"
#ifdef HW_UNIFIED_S3
#include "../devboard/hal/board_config.h"
#endif
#include "CanInverterProtocol.h"

class SmaInverterBase : public CanInverterProtocol {
 public:
  SmaInverterBase() { contactorEnablePin = esp32hal->INVERTER_CONTACTOR_ENABLE_PIN(); }
  bool allows_contactor_closing() override {
#ifdef HW_UNIFIED_S3
    // Not allowed either while the pin is on a GPIO expander that has not answered yet
    return io_settled(contactorEnablePin) &&
           io_read(contactorEnablePin) == (board_config.sma_enable_active_low ? 0 : 1);
#else
    return io_read(contactorEnablePin) == 1;
#endif
  }

  // SMA inverters can take a while to boot before they start sending CAN.
  bool needs_can_startup_grace() override { return true; }

  virtual bool setup() override {
    datalayer.system.status.inverter_allows_contactor_closing = false;  // The inverter needs to allow first

    if (!esp32hal->alloc_pins("SMA inverter", contactorEnablePin)) {
      return false;
    }
#ifdef HW_UNIFIED_S3
    io_pin_mode(contactorEnablePin, board_config.sma_enable_pull);
#else
    io_pin_mode(contactorEnablePin, INPUT);
#endif

    contactorLedPin = esp32hal->INVERTER_CONTACTOR_ENABLE_LED_PIN();
    if (contactorLedPin != GPIO_NUM_NC) {
      if (!esp32hal->alloc_pins("SMA inverter", contactorLedPin)) {
        return false;
      }
      io_pin_mode(contactorLedPin, OUTPUT);
      io_write(contactorLedPin, LOW);  // Turn LED off, until inverter allows contactor closing
    }

    return true;
  }

 protected:
  void control_contactor_led() {
    if (contactorLedPin != GPIO_NUM_NC) {
      if (datalayer.system.status.inverter_allows_contactor_closing) {
        io_write(contactorLedPin,
                 HIGH);  // Turn on LED to indicate that SMA inverter allows contactor closing
      } else {
        io_write(contactorLedPin,
                 LOW);  // Turn off LED to indicate that SMA inverter does not allow contactor closing
      }
    }
  }

  // 0x420: the inverter's clock, every 100 ms: Unix seconds, big-endian, in bytes 0-3, taken as UTC like
  // the other inverters' (captures show the format, not the time zone). The first time sets the ESP32's
  // clock, and then one an hour does
  void offer_inverter_time(const CAN_frame& rx_frame) {
    if (rx_frame.DLC >= 4) {
      clock_sync.offer(((uint32_t)rx_frame.data.u8[0] << 24) | ((uint32_t)rx_frame.data.u8[1] << 16) |
                       ((uint32_t)rx_frame.data.u8[2] << 8) | rx_frame.data.u8[3]);
    }
  }

 private:
  gpio_num_t contactorEnablePin;
  gpio_num_t contactorLedPin;
  HourlyClockSync clock_sync;
};

#endif
