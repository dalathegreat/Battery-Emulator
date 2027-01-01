#ifndef _IO_EXPANDER_H_
#define _IO_EXPANDER_H_

/* GPIO expanders: chips on a bus that add inputs and outputs, which drivers use through io_pins.h like the pins
   of the ESP32. Unified firmware only. The host tests build everything but the task that talks to them.

   To add a chip, on I2C, SPI or anything else:
   - derive its driver from ExpanderChip and give it a row in EXPANDER_MODELS. From that row the board config
     parser takes ports of the new type, and pins from them as <type>_io on other ports;
   - a chip that is not on I2C also needs what it is wired to looked up there, in read_expander(), and the pins it
     cannot do without in kRequiredPins;
   - list in the row's pin_roles what the chip and its bus are fast enough for. A pin that is in no other type's
     list also needs its driver to reach it through io_pins.h, which has no PWM so far;
   - add the type to known_port_types(), the board config schema and its README, and the wiki. */

#if defined(HW_UNIFIED) || defined(UNIT_TEST)

#include <soc/gpio_num.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>
#include "io_pins.h"

struct IoExpanderConfig;
class ExpanderChip;

// Make the driver of a chip, on the bus the config names.
ExpanderChip* create_mcp23017(const IoExpanderConfig& config);

// The pins of a port type, by their names in its gpio, that may be on an expander instead of on the ESP32.
struct ExpanderPinRoles {
  const char* type;
  const char* pins[3];
};

// What the board config parser has to know of a chip.
struct ExpanderModel {
  const char* type;               // its port type
  const char* banks = "";         // the letters of its banks: "AB" for A0-A7 and B0-B7. Without any, pins are numbers
  uint8_t bank_size = 8;          // the pins in a bank, or on the chip without banks. An expander has 16 at most
  uint16_t output_only = 0;       // the pins that cannot be inputs, one bit each
  bool pull_down = false;         // whether its inputs have a pull-down, next to the pull-up they all have
  uint8_t first_i2c_address = 0;  // of those it can have. 0 for a chip that is not on I2C
  uint8_t last_i2c_address = 0;
  std::span<const ExpanderPinRoles> pin_roles;  // the pins of other ports that may be on it
  ExpanderChip* (*create)(const IoExpanderConfig& config) = nullptr;
};

// An MCP23017 switches or reads a pin a moment later than the ESP32 does its own, which is no matter for these, but
// rules out bus, serial, PWM, ADC and LED data lines. The int of a CAN controller would not do either, so with that
// on an expander its driver polls the controller instead, see comm_can.cpp.
inline constexpr ExpanderPinRoles MCP23017_PIN_ROLES[] = {
    {"contactor_control", {"positive", "negative", "precharge"}},
    {"contactor_second_battery", {"pin"}},
    {"contactor_third_battery", {"pin"}},
    {"bms_power", {"pin"}},
    {"sma_enable", {"pin", "led"}},
    {"inverter_off_grid", {"pin"}},
    {"nativecan", {"se"}},
    {"mcp2515", {"int"}},
    {"mcp2518fd", {"int"}},
    {"rs485", {"en", "se", "pin_5v_en"}},
    {"e_stop", {"pin"}},
    {"battery_wakeup", {"wup1", "wup2"}},
    {"powersupply_ac_ok", {"pin"}},
    {"powersupply_bat_low", {"pin"}},
};

inline constexpr ExpanderModel EXPANDER_MODELS[] = {
    {
        .type = "mcp23017",
        .banks = "AB",
        .bank_size = 8,
        // A7 and B7: a level that changes while it is being read can corrupt SDA, so since 2022 the datasheet has
        // them as outputs only. While no port uses them they stay inputs all the same, as driving them could switch
        // what is wired there, and exchange() repeats a read that looks off.
        .output_only = 0x8080,
        .first_i2c_address = 0x20,
        .last_i2c_address = 0x27,
        .pin_roles = MCP23017_PIN_ROLES,
        .create = create_mcp23017,
    },
};

inline const ExpanderModel* find_expander_model(const char* type) {
  for (const ExpanderModel& model : EXPANDER_MODELS) {
    if (strcmp(model.type, type) == 0) {
      return &model;
    }
  }
  return nullptr;
}

// An expander as the board config describes it.
struct IoExpanderConfig {
  const ExpanderModel* model = nullptr;
  std::string id;  // what ports call it
  uint8_t address = 0;
  gpio_num_t sda = GPIO_NUM_NC;  // the lines of the bus it is on
  gpio_num_t scl = GPIO_NUM_NC;
  uint32_t i2c_hz = 400000;                // its bus's SCL clock
  gpio_num_t interrupt_pin = GPIO_NUM_NC;  // goes low when an input changed; without one the inputs are polled
  bool open_drain_interrupt = false;
  gpio_num_t reset_pin = GPIO_NUM_NC;  // keeps the chip in reset while it is low

  // What ports use its pins for, one bit each
  uint16_t active_low = 0;  // outputs that are on while low
  uint16_t contactors = 0;  // outputs that must not come back on by themselves
  uint16_t held = 0;        // outputs that stay as they are across a restart of the ESP32
};

// What the pins of an expander do, one bit each. Those that are not outputs are inputs. On a chip without inputs its
// driver has to keep them off instead: low, or high for those in IoExpanderConfig::active_low.
struct ExpanderPins {
  uint16_t outputs = 0;
  uint16_t levels = 0;    // of the outputs
  uint16_t pull_ups = 0;  // inputs with the chip's pull-up on
  uint16_t watched = 0;   // inputs whose changes the interrupt line reports

  bool operator==(const ExpanderPins&) const = default;
};

// The driver of an expander chip. Everything returns false when the chip did not answer.
class ExpanderChip {
 public:
  virtual ~ExpanderChip() = default;

  // Sets up the whole chip, the levels before what is an output, so that no output starts at the wrong level.
  virtual bool write_all(const ExpanderPins& pins) = 0;

  virtual bool write_levels(uint16_t levels) = 0;

  // Reads back what the chip is set to, and the level on each pin, which also releases its interrupt line. intact
  // is false when any other setting is not as write_all() leaves it.
  // For a chip that cannot be read, its driver gives what it wrote last, with intact false until it did. The firmware
  // does not notice then when the chip is gone or was reset, and cannot hold its outputs across a restart.
  virtual bool read(ExpanderPins& pins, bool& intact, uint16_t& levels) = 0;
};

/* An expander as the rest of the firmware sees it.

   What its pins are to do and what the chip has confirmed are kept apart, as its bus is slow and can fail. Drivers
   only change what is wanted, from any task and without waiting. service() then gets the chip to do it, always
   from the same task, and reads everything back, which also shows a chip that lost its setup in a power dip. */
class IoExpander {
 public:
  IoExpander(ExpanderChip& chip, const IoExpanderConfig& config) : chip(chip), config(config) {}

  const char* id() const { return config.id.c_str(); }
  gpio_num_t interrupt_pin() const { return config.interrupt_pin; }

  // For drivers, through io_pins.h, which describes them. write() returns whether it changes anything.
  void set_input(int bit, bool pull_up);
  void set_output(int bit);
  bool write(int bit, bool level);
  bool read(int bit) const { return (pin_levels >> bit) & 1; }
  bool settled(int bit) const;
  bool take_dropped(int bit);

  // Sets the reset pin high and takes the chip over, which may still drive what it did before the ESP32 restarted:
  // releases all outputs but the held ones. Returns whether the chip answered.
  bool begin();

  // Releases the held outputs that no driver has set up since.
  void release_unclaimed();

  // Releases all outputs, or all but the held ones, and ignores further writes. For a restart.
  void release_all(bool but_held);
  bool released() const { return ((outputs ^ driven) >> 16) == 0; }

  // Gets the chip to do what is wanted, and reads its inputs. Returns whether that worked.
  bool service();

  // How long service() can wait, in ms. line_low: the interrupt line says that an input changed.
  uint32_t due_in(bool line_low) const;

  // Whether its interrupt line can have something to say.
  bool watches_line() const { return config.interrupt_pin != GPIO_NUM_NC && inputs != 0; }

  // Whether it has not answered for so long that it counts as gone, while a driver uses its pins.
  bool missing() const { return gone && (claimed != 0 || inputs != 0); }

  // True once after the chip was found to have lost its outputs, as it does when its power dips.
  bool take_reset() { return was_reset.exchange(false); }

  // Whether contactors opened because of that, and no driver has asked for them with take_dropped() yet.
  bool has_dropped() const { return dropped != 0; }

 private:
  ExpanderChip& chip;
  const IoExpanderConfig config;

  // What the drivers want. Each pair of masks is in one word, so that service() always sees both of a change.
  std::atomic<uint32_t> outputs{0};  // high half: the outputs that are to drive, low half: their levels
  std::atomic<uint32_t> inputs{0};   // high half: the inputs in use, low half: those with the pull-up on
  std::atomic<uint32_t> claimed{0};  // the outputs a driver has set up
  std::atomic<uint32_t> dropped{0};  // contactors the chip let go of while they were on

  // What service() found, for the drivers
  std::atomic<uint32_t> driven{0};   // the outputs that the chip confirmed, in the format of outputs
  std::atomic<uint32_t> sampled{0};  // the inputs that have been read since they were set up
  std::atomic<uint32_t> pin_levels{0};
  std::atomic<bool> gone{false};
  std::atomic<bool> was_reset{false};

  // Used by service() alone
  ExpanderPins confirmed;
  uint16_t sent_levels = 0;  // these may have got through even if the chip did not confirm them
  bool failing = false;
  uint32_t failing_since = 0;
  uint32_t last_service = 0;

  ExpanderPins wanted() const;
  bool exchange();
};

// The expanders, in the order of board_config.expanders, which numbers their pins.
std::vector<IoExpander*>& io_expanders();

// What the board config calls an expander, by its index in io_expanders(). Empty when there is no such one.
const char* io_expander_id(size_t index);

// Raises EVENT_GPIO_EXPANDER_MISSING while an expander in use does not answer, and EVENT_GPIO_EXPANDER_RESET each
// time one was reset, with its index in io_expanders(). Call every 10 ms, after handle_contactors(), which raises
// the latter itself when it opened contactors.
void monitor_io_expanders();

#endif  // HW_UNIFIED || UNIT_TEST

#ifdef HW_UNIFIED

// Sets up the expanders of the board config, before anything uses their pins, and releases the outputs that are
// still on from before a restart, as the ESP32 does with its own when it resets.
void init_io_expanders();

// Hands the expanders to a task of their own. Until then, during setup(), a driver's calls go to the chip at once.
// Call when all drivers have set up their pins.
void start_io_expanders();

// Has the coming restart leave the held outputs as they are.
void hold_io_expander_outputs();

#endif  // HW_UNIFIED
#endif  // _IO_EXPANDER_H_
