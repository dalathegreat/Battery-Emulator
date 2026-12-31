#ifndef _IO_PINS_H_
#define _IO_PINS_H_

#include <Arduino.h>
#include <cstdint>

/* Access to the pins that a board config may put on a GPIO expander instead of on the ESP32. Drivers use these
   in place of pinMode(), digitalWrite() and digitalRead(), and do not have to know where a pin is: one on an
   expander has a gpio_num_t like any other, with a number beyond the ESP32's own.

   Which pins of which ports may be on an expander is up to its type: see pin_roles in io_expander.h. Only the
   Unified firmware has expanders. For the other boards these are the Arduino functions. */

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

/* The numbers of the pins on expanders, 16 for each. They start beyond the ESP32's pins and beyond what the
   Arduino core gives a meaning of its own, such as RGB_BUILTIN, and end before GPIO_NUM_NC in a uint8_t. */
constexpr int EXPANDER_FIRST_PIN = 112;
constexpr int EXPANDER_PIN_COUNT = 16;
constexpr int MAX_IO_EXPANDERS = 8;

constexpr int expander_pin(int expander, int bit) {
  return EXPANDER_FIRST_PIN + expander * EXPANDER_PIN_COUNT + bit;
}
constexpr int expander_of(int pin) {
  return (pin - EXPANDER_FIRST_PIN) / EXPANDER_PIN_COUNT;
}
constexpr int expander_bit(int pin) {
  return (pin - EXPANDER_FIRST_PIN) % EXPANDER_PIN_COUNT;
}

// Whether the pin is on an expander, which has no PWM, and where the ESP32's interrupts and pad hold do not reach.
constexpr bool io_on_expander(int pin) {
  return pin >= EXPANDER_FIRST_PIN && pin < expander_pin(MAX_IO_EXPANDERS, 0);
}

// As pinMode(). An output on an expander only starts to drive with its first io_write(), at that level.
void io_pin_mode(int pin, uint8_t mode);

// As digitalWrite(). A task of its own passes it on to an expander, so this never waits for a bus.
void io_write(int pin, uint8_t level);

// As digitalRead(). For a pin on an expander it is the level last read from it, also while it does not answer.
int io_read(int pin);

// Whether an output is at the level last written, and an input has been read since it was set up. On an expander
// that takes a moment, and does not happen while it does not answer.
bool io_settled(int pin);

// Whether an expander let go of this contactor while it was on, because it lost power or was reset. The contactor
// is not switched on again by itself, as that would skip its precharge. Asking lets io_write() drive it again.
bool io_take_dropped(int pin);

#else

constexpr bool io_on_expander(int) {
  return false;
}
inline void io_pin_mode(int pin, uint8_t mode) {
  pinMode(pin, mode);
}
inline void io_write(int pin, uint8_t level) {
  digitalWrite(pin, level);
}
inline int io_read(int pin) {
  return digitalRead(pin);
}
constexpr bool io_settled(int) {
  return true;
}
constexpr bool io_take_dropped(int) {
  return false;
}

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#endif  // _IO_PINS_H_
