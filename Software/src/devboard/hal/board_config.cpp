#include "board_config.h"

#ifdef HW_UNIFIED

#include <Arduino.h>
#include <LittleFS.h>
#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <new>
#include <utility>
#include "../../lib/bblanchon-ArduinoJson/ArduinoJson.h"
#include "../utils/logging.h"

BoardConfig board_config;

namespace {

// ── Pin capabilities ─────────────────────────────────────────────────────────
//
// Everything here is a property of the chip, not of any particular board, which
// is why it lives in code rather than in the configuration file.

// How the firmware uses a pin. Decides which strapping rule applies: driving a
// strapping pin and letting external equipment drive it are different hazards,
// and a bus pin is driven by us but only after boot.
enum class PinRole : uint8_t { Output, Input, Bus };

#ifdef CONFIG_IDF_TARGET_ESP32

#define CHIP_NAME "ESP32"
#define CHIP_MCU "esp32"  // board.mcu in the files for this chip
#define CHIP_RTC_PINS "IO0, 2, 4, 12-15, 25-27, 32, 33"
#define CHIP_ADC1_PINS "IO32-39"
#define CHIP_UART0_FINDING                                                                                 \
  " is UART0, which boards wire to their USB serial port: ROM bootloader output appears here after every " \
  "reset, and USB logging stops once this port is set up"

bool pin_exists(int pin) {
  // 24 and 28-31 do not exist, and only the ESP32-PICO-V3 has a pin for GPIO20.
  return (pin >= 0 && pin <= 19) || (pin >= 21 && pin <= 23) || (pin >= 25 && pin <= 27) || (pin >= 32 && pin <= 39);
}

bool pin_is_flash(int pin) {
  return pin >= 6 && pin <= 11;
}

bool pin_is_input_only(int pin) {
  // These have no pull resistors either.
  return pin >= 34 && pin <= 39;
}

bool pin_is_usb(int) {
  return false;  // no USB port of its own
}

bool pin_is_wrover_psram(int pin) {
  return pin == 16 || pin == 17;
}

bool pin_is_rtc(int pin) {
  return pin == 0 || pin == 2 || pin == 4 || (pin >= 12 && pin <= 15) || (pin >= 25 && pin <= 27) ||
         (pin >= 32 && pin <= 39);
}

bool pin_has_latch(int pin) {
  // gpio_hold_en() reaches the other outputs as well, which have latches of their own.
  return !pin_is_input_only(pin);
}

bool pin_is_adc1(int pin) {
  return pin >= 32 && pin <= 39;
}

bool pin_is_uart0(int pin) {
  return pin == 1 || pin == 3;
}

bool pin_is_pulled_up_at_reset(int pin) {
  return pin == 0 || pin == 1 || pin == 3 || pin == 5 || pin == 14 || pin == 15;
}

// The strapping pins but for GPIO0, whose rule in take() is the same on every
// chip: what this use of one risks, or nullptr when it does no harm.
const char* strapping_finding(int pin, PinRole role) {
  switch (pin) {
    case 2:
      // Only looked at when GPIO0 asks for download mode.
      return role == PinRole::Input ? " straps the boot mode; equipment driving it high at reset keeps the chip out of "
                                      "download mode, so it cannot be flashed over serial"
                                    : nullptr;
    case 12:
      return role == PinRole::Input
                 ? " straps the flash voltage; equipment driving it high at reset keeps the chip from booting"
                 : " straps the flash voltage; anything pulling it high at reset keeps the chip from booting";
    case 5:   // timing of an SDIO slave, which this firmware is not
    case 15:  // the same, and whether the ROM prints its boot log
    default:
      return nullptr;
  }
}

#else  // ESP32-S3

#define CHIP_NAME "ESP32-S3"
#define CHIP_MCU "esp32s3"
#define CHIP_RTC_PINS "IO0-21"
#define CHIP_ADC1_PINS "IO1-10"
#define CHIP_UART0_FINDING " is UART0, so ROM bootloader output appears here after every reset"

bool pin_exists(int pin) {
  // GPIO0-21 and GPIO26-48. 22-25 are not bonded out on the S3.
  return (pin >= 0 && pin <= 21) || (pin >= 26 && pin <= 48);
}

bool pin_is_flash(int pin) {
  return pin >= 26 && pin <= 32;
}

bool pin_is_input_only(int) {
  return false;
}

bool pin_is_usb(int pin) {
  // D- and D+ of the USB Serial/JTAG port, which has them from reset.
  return pin == 19 || pin == 20;
}

bool pin_is_wrover_psram(int) {
  return false;  // those modules have an ESP32
}

bool pin_is_rtc(int pin) {
  return pin >= 0 && pin <= 21;
}

bool pin_has_latch(int pin) {
  return pin_is_rtc(pin);
}

bool pin_is_adc1(int pin) {
  return pin >= 1 && pin <= 10;
}

bool pin_is_uart0(int pin) {
  return pin == 43 || pin == 44;
}

bool pin_is_pulled_up_at_reset(int) {
  // GPIO0, 43 and 44 are, but only GPIO20 is reported on this chip, with the USB pins.
  return false;
}

// The strapping pins but for GPIO0, whose rule in take() is the same on every
// chip: what this use of one risks, or nullptr when it does no harm.
const char* strapping_finding(int pin, PinRole role) {
  const bool input = role == PinRole::Input;
  switch (pin) {
    case 3:
      // Sampled at reset, when an output of ours is still high impedance, so
      // only a pin something else drives can move the strap. Ignored anyway
      // unless EFUSE_STRAP_JTAG_SEL has been burned.
      return input ? " straps the JTAG source; equipment driving it at reset can change it" : nullptr;
    case 45:
      return input ? " straps the VDD_SPI voltage; equipment driving it high at reset changes how the chip boots"
                   : " straps the VDD_SPI voltage; its level at reset decides how the chip boots";
    case 46:
      return input ? " straps the boot mode; equipment driving it high at reset changes how the chip boots"
                   : " straps the boot mode; its level at reset decides how the chip boots";
    default:
      return nullptr;
  }
}

#endif  // CONFIG_IDF_TARGET_ESP32

// ── GPIO expanders ───────────────────────────────────────────────────────────

// Whether a pin of a port may be on this type of expander.
bool may_be_on_expander(const ExpanderModel& model, const char* type, const char* role) {
  for (const auto& port : model.pin_roles) {
    if (strcmp(port.type, type) == 0) {
      return std::any_of(std::begin(port.pins), std::end(port.pins),
                         [role](const char* pin) { return pin && strcmp(pin, role) == 0; });
    }
  }
  return false;
}

// An expander's pins go by the letter of their bank and a digit: with banks A and
// B, bit 0 is A0 and bit 15 is B7. Without banks they go by their number alone.
std::string expander_pin_name(const ExpanderModel& model, int bit) {
  const std::string number = std::to_string(bit % model.bank_size);
  return *model.banks ? model.banks[bit / model.bank_size] + number : number;
}

// The bit of a pin by its name, or -1 for what is none.
int expander_pin_bit(const ExpanderModel& model, const std::string& name) {
  const int count = model.bank_size * std::max<int>(1, strlen(model.banks));
  for (int bit = 0; bit < std::min(count, EXPANDER_PIN_COUNT); bit++) {
    if (expander_pin_name(model, bit) == name) {
      return bit;
    }
  }
  return -1;
}

// The name of a pin as a file gives it: "B1", or 5 on an expander without banks.
std::string expander_pin_text(JsonVariantConst pin) {
  return pin.is<int>() ? std::to_string(pin.as<int>()) : std::string(pin | "");
}

// ── Validation state ─────────────────────────────────────────────────────────

class Validator {
 public:
  Validator(std::vector<ConfigIssue>& issues, bool strict, const std::vector<IoExpanderConfig>& expanders)
      : issues_(issues), strict_(strict), expanders_(expanders) {}

  void warn(const std::string& port, const std::string& text) {
    // In strict mode the user has asked for every finding to stop the port.
    issues_.push_back({strict_ ? ConfigIssueLevel::Error : ConfigIssueLevel::Warning, port, text});
    if (strict_) {
      port_failed_ = true;
    }
  }

  void error(const std::string& port, const std::string& text) {
    issues_.push_back({ConfigIssueLevel::Error, port, text});
    port_failed_ = true;
  }

  // Validates one pin and records who claimed it. Returns GPIO_NUM_NC when the
  // pin cannot be used, so the caller can carry on collecting further findings
  // instead of bailing out on the first one.
  gpio_num_t take(const std::string& port, const char* role_name, int pin, PinRole role) {
    if (pin < 0) {
      return GPIO_NUM_NC;  // absent, which is legitimate for optional pins
    }
    if (io_on_expander(pin)) {
      return take_on_expander(port, role_name, pin, role);
    }
    if (!pin_exists(pin)) {
      error(port, std::string(role_name) + ": IO" + std::to_string(pin) + " does not exist on the " CHIP_NAME);
      return GPIO_NUM_NC;
    }
    if (pin_is_flash(pin)) {
      error(port, std::string(role_name) + ": IO" + std::to_string(pin) + " is wired to the SPI flash");
      return GPIO_NUM_NC;
    }
    if (role != PinRole::Input && pin_is_input_only(pin)) {
      error(port, std::string(role_name) + ": IO" + std::to_string(pin) + " can only be an input on the " CHIP_NAME);
      return GPIO_NUM_NC;
    }

    auto claimed = claims_.find(pin);
    if (claimed != claims_.end()) {
      error(port, std::string(role_name) + ": IO" + std::to_string(pin) + " is already used by " + claimed->second);
      return GPIO_NUM_NC;
    }
    claims_[pin] = port + " " + role_name;

    if (pin == 0) {
      // GPIO0 has an internal pull-up and selects download mode when it is low
      // at reset. Driving it ourselves cannot move that, since the pin is high
      // impedance until the firmware runs - a status LED here is fine. What
      // does move it is equipment holding it low while the chip resets, which
      // leaves the board in download mode instead of booting. The boot button
      // is the exception: a momentary switch is only ever held deliberately,
      // and it is what this pin is for.
      if (role == PinRole::Input && type_ != "longpress_reset") {
        error(port, std::string(role_name) +
                        ": IO0 selects download mode when held low at reset, so it cannot read an "
                        "external signal. Only the boot button belongs here.");
      }
    } else if (const char* strap = strapping_finding(pin, role)) {
      warn(port, std::string(role_name) + ": IO" + std::to_string(pin) + strap);
    }

    if (pin_is_uart0(pin)) {
      warn(port, std::string(role_name) + ": IO" + std::to_string(pin) + CHIP_UART0_FINDING);
    }

    if (pin_is_wrover_psram(pin)) {
      warn(port,
           std::string(role_name) + ": IO" + std::to_string(pin) +
               " is wired to the PSRAM on ESP32-WROVER series modules and cannot be used for anything else there");
    }

    if (pin_is_usb(pin)) {
      port_on_usb_pins_ = true;
      warn(port, std::string(role_name) + ": IO" + std::to_string(pin) +
                     " is a USB line, so USB-JTAG is disabled while this port is active: no USB serial, and flashing "
                     "over USB needs BOOT held at reset");
      if (pin == 20 && role == PinRole::Output) {
        warn(port, std::string(role_name) +
                       ": IO20 is held high by the USB pull-up from reset until the firmware starts, which can "
                       "switch on what it drives");
      }
    }

    if (role == PinRole::Output && pin_is_pulled_up_at_reset(pin) && switches_on_high(role_name)) {
      warn(port, std::string(role_name) + ": IO" + std::to_string(pin) +
                     " is pulled up from reset until the firmware starts, which can switch on what it drives");
    }

    return static_cast<gpio_num_t>(pin);
  }

  // An input can only have the pull resistors its pin has, or those of the chip that the pin is on.
  void check_pull(const std::string& port, gpio_num_t pin, uint8_t pull) {
    if (io_on_expander(pin)) {
      if (pull == INPUT_PULLDOWN && !expanders_[expander_of(pin)].model->pull_down) {
        error(port,
              std::string("pull cannot be down on the ") + expanders_[expander_of(pin)].model->type +
                  ", which has pull-ups only: set it to none and fit a resistor to GND, or to up for a signal that "
                  "pulls the input to GND");
      }
    } else if (pull != INPUT && pin_is_input_only(pin)) {
      error(port, "IO" + std::to_string(pin) +
                      " has no pull resistors: fit one on the board, and set pull to none to say that it is there");
    }
  }

  void begin_port(const char* type, JsonObjectConst port) {
    port_failed_ = false;
    port_on_usb_pins_ = false;
    type_ = type;
    port_ = port;
  }

  const std::string& type() const { return type_; }
  bool port_failed() const { return port_failed_; }
  bool port_on_usb_pins() const { return port_on_usb_pins_; }
  bool claimed(int pin) const { return claims_.count(pin) != 0; }

 private:
  // As take(), for a pin on a GPIO expander.
  gpio_num_t take_on_expander(const std::string& port, const char* role_name, int pin, PinRole role) {
    const IoExpanderConfig& expander = expanders_[expander_of(pin)];
    const int bit = expander_bit(pin);
    const std::string label =
        std::string(role_name) + ": " + expander.id + " " + expander_pin_name(*expander.model, bit);

    auto claimed = claims_.find(pin);
    if (claimed != claims_.end()) {
      error(port, label + " is already used by " + claimed->second);
      return GPIO_NUM_NC;
    }
    claims_[pin] = port + " " + role_name;
    if (role == PinRole::Input && ((expander.model->output_only >> bit) & 1)) {
      error(port, label + " can only be an output of the " + expander.model->type);
      return GPIO_NUM_NC;
    }
    return static_cast<gpio_num_t>(pin);
  }

  // Whether a high level on this output of the port switches something on, such
  // as a contactor or the BMS supply.
  bool switches_on_high(const char* role_name) const {
    static const char* const switching_types[] = {"contactor_control",
                                                  "contactor_second_battery",
                                                  "contactor_third_battery",
                                                  "bms_power",
                                                  "precharge_control",
                                                  "battery_wakeup",
                                                  "chademo"};
    bool switches = false;
    for (const char* type : switching_types) {
      switches |= type_ == type;
    }
    JsonVariantConst active_low = port_["active_low"];
    for (JsonVariantConst inverted : active_low.as<JsonArrayConst>()) {
      switches &= strcmp(inverted | "", role_name) != 0;
    }
    return switches && !(active_low | false);
  }

  std::vector<ConfigIssue>& issues_;
  bool strict_;
  const std::vector<IoExpanderConfig>& expanders_;
  bool port_failed_ = false;
  bool port_on_usb_pins_ = false;
  std::string type_;
  JsonObjectConst port_;
  std::map<int, std::string> claims_;
};

// Port names come from an uploaded file and are printed straight into the
// settings page dropdowns, which do not escape their option text. Dropping the
// characters that could close a tag or an attribute keeps that safe without
// mangling any name a real board would use.
std::string sanitize_label(const char* raw, const char* fallback) {
  std::string out;
  for (const char* c = raw; *c != '\0'; c++) {
    if (*c == '<' || *c == '>' || *c == '"' || *c == '\'' || *c == '&') {
      continue;
    }
    out += *c;
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out.empty() ? std::string(fallback) : out;
}

int pin_of(JsonObjectConst gpio, const char* key) {
  return gpio[key] | -1;
}

// The pins a port names: those of the ESP32 under gpio, and those on GPIO
// expanders under keys such as mcp23017_io.
struct PortPins {
  JsonObjectConst gpio;
  std::vector<std::pair<std::string, int>> expander_pins;  // role and pin, or -1 when that pin cannot be used

  bool isNull() const { return gpio.isNull(); }
  operator JsonObjectConst() const { return gpio; }
};

bool on_expander(const PortPins& pins, const char* key) {
  return std::any_of(pins.expander_pins.begin(), pins.expander_pins.end(),
                     [key](const auto& pin) { return pin.first == key; });
}

int pin_of(const PortPins& pins, const char* key) {
  for (const auto& [role, pin] : pins.expander_pins) {
    if (role == key) {
      return pin;
    }
  }
  return pin_of(pins.gpio, key);
}

// A port gives its pins on expanders of one type as an object, or as a list of
// them when they are on several. Anything else reads as an object without keys.
std::vector<JsonObjectConst> expander_entries(JsonVariantConst io) {
  std::vector<JsonObjectConst> entries;
  if (io.is<JsonArrayConst>()) {
    for (JsonVariantConst entry : io.as<JsonArrayConst>()) {
      entries.push_back(entry.as<JsonObjectConst>());
    }
  } else if (!io.isNull()) {
    entries.push_back(io.as<JsonObjectConst>());
  }
  return entries;
}

// Reads the pins a port takes from GPIO expanders, for each type of expander:
//   "mcp23017_io": {"mcp23017_id": "expander_1", "precharge": "B1"}
void read_expander_pins(const BoardConfig& cfg, JsonObjectConst port, const char* type, const char* name,
                        PortPins& pins, Validator& v, std::span<const ExpanderModel> models = EXPANDER_MODELS) {
  // The numbers these pins go by are none that a file can give as a pin of the ESP32
  for (JsonPairConst kv : pins.gpio) {
    const int pin = kv.value() | -1;
    if (io_on_expander(pin)) {
      v.error(name, std::string(kv.key().c_str()) + ": IO" + std::to_string(pin) + " does not exist on the " CHIP_NAME);
      pins.expander_pins.push_back({kv.key().c_str(), -1});
    }
  }

  for (const ExpanderModel& model : models) {
    const std::string io_key = std::string(model.type) + "_io";
    const std::string id_key = std::string(model.type) + "_id";
    if (!port[id_key].isNull()) {
      v.error(name, id_key + " belongs in " + io_key + ", next to the pins to use on that expander");
    }
    for (JsonObjectConst entry : expander_entries(port[io_key])) {
      const char* id = entry[id_key] | "";
      size_t index = 0;
      while (index < cfg.expanders.size() && (cfg.expanders[index].model != &model || cfg.expanders[index].id != id)) {
        index++;
      }
      const bool found = index < cfg.expanders.size();
      if (*id == '\0') {
        v.error(name, io_key + " needs " + id_key + ": the id of the " + model.type + " port its pins are on");
      } else if (!found) {
        v.error(name, id_key + " \"" + id + "\" is not the id of an enabled " + model.type + " port");
      }

      bool empty = true;
      for (JsonPairConst kv : entry) {
        const char* role = kv.key().c_str();
        if (id_key == role) {
          continue;
        }
        empty = false;
        int pin = -1;
        const int bit = expander_pin_bit(model, expander_pin_text(kv.value()));
        if (!may_be_on_expander(model, type, role)) {
          v.error(name, std::string(role) + " of " + type + " cannot be on a GPIO expander of type " + model.type);
        } else if (pin_of(pins.gpio, role) >= 0 || on_expander(pins, role)) {
          v.error(name, std::string(role) + " is given twice");
        } else if (bit < 0) {
          const std::string quote = *model.banks ? "\"" : "";
          v.error(name, std::string(role) + " must be a pin of the " + model.type + ", such as " + quote +
                            expander_pin_name(model, 0) + quote);
        } else if (found) {
          pin = expander_pin(index, bit);
        }
        pins.expander_pins.push_back({role, pin});
      }
      if (empty && *id != '\0') {
        v.error(name, io_key + " names no pins to use on " + id);
      }
    }
  }
}

// The pins each port type cannot work without: the ones board-config-schema-1.json
// requires in its gpio object, or allows on a GPIO expander instead. The two must
// list the same.
struct RequiredPins {
  const char* type;
  const char* pins[5];
};
const RequiredPins kRequiredPins[] = {
    {"statusled", {"pin"}},
    {"i2c", {"sda", "scl"}},
    {"contactor_control", {"positive", "negative", "precharge"}},
    {"contactor_second_battery", {"pin"}},
    {"contactor_third_battery", {"pin"}},
    {"bms_power", {"pin"}},
    {"precharge_control", {"hia4v1", "inverter_disconnect"}},
    {"sma_enable", {"pin"}},
    {"inverter_off_grid", {"pin"}},
    {"nativecan", {"tx", "rx"}},
    {"spi", {"sck", "mosi", "miso"}},
    {"mcp2515", {"cs", "int"}},
    {"mcp2518fd", {"cs", "int"}},
    {"rs485", {"tx", "rx"}},
    {"e_stop", {"pin"}},
    {"longpress_reset", {"pin"}},
    {"battery_wakeup", {"wup1"}},
    {"chademo", {"pin2", "pin4", "pin7", "pin10", "lock"}},
    {"current_sensor_adc", {"pin"}},
    {"sdcard", {"cs"}},
    {"powersupply_ac_ok", {"pin"}},
    {"powersupply_bat_low", {"pin"}},
};

// The finding for the required pins a port leaves out, such as "tx and rx are
// required"; empty when it gives them all.
std::string missing_pins(const char* type, const PortPins& gpio) {
  std::vector<const char*> missing;
  for (const auto& required : kRequiredPins) {
    if (strcmp(required.type, type) == 0) {
      for (const char* pin : required.pins) {
        if (pin && pin_of(gpio, pin) < 0 && !on_expander(gpio, pin)) {
          missing.push_back(pin);
        }
      }
    }
  }
  std::string s;
  for (size_t i = 0; i < missing.size(); i++) {
    s += i == 0 ? "" : (i + 1 == missing.size() ? " and " : ", ");
    s += missing[i];
  }
  return missing.empty() ? s : s + (missing.size() == 1 ? " is required" : " are required");
}

// Renders whatever pins a port names, whatever its type, as "role: IOn", or as
// "role: expander_1 B1" on a GPIO expander, then the id a bus port or an expander
// has or the id of the bus a device names, so the page shows which devices sit on
// which bus whether they are enabled or not.
// Generic on purpose: a hand-written formatter per type is one more place for a
// port to go missing.
std::string describe_port(JsonObjectConst port) {
  const char* id = port["id"] | "";
  const char* bus = port["bus"] | "";
  std::vector<std::pair<std::string, int>> pins;
  for (JsonPairConst kv : port["gpio"].as<JsonObjectConst>()) {
    int pin = kv.value() | -1;
    if (pin >= 0) {
      pins.push_back({kv.key().c_str(), pin});
    }
  }
  std::vector<std::pair<std::string, std::string>> places;
  for (const auto& [role, pin] : pins) {
    places.push_back({role, "IO" + std::to_string(pin)});
  }
  for (const ExpanderModel& model : EXPANDER_MODELS) {
    const std::string id_key = std::string(model.type) + "_id";
    for (JsonObjectConst entry : expander_entries(port[std::string(model.type) + "_io"])) {
      const std::string expander = entry[id_key] | "";
      for (JsonPairConst kv : entry) {
        if (id_key != kv.key().c_str()) {
          places.push_back({kv.key().c_str(), expander + " " + expander_pin_text(kv.value())});
        }
      }
    }
  }
  // A port whose only pin is called "pin" says nothing more with the role name.
  // Any other role is kept, so a port that gives one of several pins, such as
  // wup2 of battery_wakeup, still says which.
  if (places.size() == 1 && places[0].first == "pin" && !*id && !*bus) {
    return places[0].second;
  }
  std::string s;
  auto add = [&s](const std::string& part) {
    s += (s.empty() ? "" : ", ") + part;
  };
  for (const auto& [role, place] : places) {
    add(role + ": " + place);
  }
  if (*id) {
    add(std::string("id: ") + id);
  }
  if (*bus) {
    add(std::string("bus id: ") + bus);
  }
  return s.empty() ? "no pins" : s;
}

// Reads an input port's "pull" key into the pinMode() that applies it, so the
// pin can rely on the chip's own resistor on a board that has none fitted.
uint8_t pull_mode(JsonObjectConst port, const char* fallback, const char* name, std::vector<ConfigIssue>& issues) {
  const char* pull = port["pull"] | fallback;
  if (strcmp(pull, "up") != 0 && strcmp(pull, "down") != 0 && strcmp(pull, "none") != 0) {
    issues.push_back({ConfigIssueLevel::Warning, name,
                      std::string("pull \"") + pull + "\" is not up, down or none, using " + fallback});
    pull = fallback;
  }
  if (strcmp(pull, "up") == 0) {
    return INPUT_PULLUP;
  }
  return strcmp(pull, "down") == 0 ? INPUT_PULLDOWN : INPUT;
}

// Marks outputs that the board's hardware inverts: "active_low": true flips all
// of a port's outputs, a list such as ["en"] only the ones it names.
void read_active_low(BoardConfig& cfg, JsonVariantConst value, const char* name,
                     std::initializer_list<std::pair<const char*, gpio_num_t>> outputs,
                     std::vector<ConfigIssue>& issues) {
  if (value.is<bool>()) {
    if (value.as<bool>()) {
      for (const auto& output : outputs) {
        cfg.set_active_low(output.second);
      }
    }
    return;
  }
  if (!value.is<JsonArrayConst>()) {
    if (!value.isNull()) {
      issues.push_back({ConfigIssueLevel::Warning, name, "active_low must be true, false or a list of pin names"});
    }
    return;
  }
  for (JsonVariantConst item : value.as<JsonArrayConst>()) {
    const char* role = item | "";
    bool known = false;
    for (const auto& output : outputs) {
      if (strcmp(role, output.first) == 0) {
        cfg.set_active_low(output.second);
        known = true;
      }
    }
    if (!known) {
      issues.push_back({ConfigIssueLevel::Warning, name,
                        std::string("active_low names \"") + role + "\", which is not an output of this port"});
    }
  }
}

// Takes an interface back out of the settings dropdowns, for a port that was
// accepted while reading the file and rejected once every port had been read.
void drop_interface(BoardConfig& cfg, comm_interface iface) {
  for (size_t i = 0; i < cfg.interfaces.size(); i++) {
    if (cfg.interfaces[i] == iface) {
      cfg.interfaces.erase(cfg.interfaces.begin() + i);
      cfg.interface_names.erase(cfg.interface_names.begin() + i);
      return;
    }
  }
}

// A bus port as read - an spi or i2c port, which device ports name by its id.
struct BusPort {
  std::string id;
  std::string name;
  size_t row = 0;
  bool spi = false;
  int controller = -1;  // spi only: its place in SPI_CONTROLLERS, or -1 for whichever is free
  gpio_num_t pins[3] = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};  // sck, mosi, miso - or sda, scl
  uint32_t hz = 0;                                               // i2c only: SCL clock for every device on the bus
  bool usable = true;
};

// A device port that sits on a bus, until the bus ports have been settled.
struct BusUser {
  enum class Kind : uint8_t { Can, Sd, I2c };
  Kind kind;
  size_t row;
  std::string name;
  std::string bus;                                // the id it names
  McpPorts* can = nullptr;                        // Kind::Can
  comm_interface iface = comm_interface::Modbus;  // Kind::Can
  gpio_num_t* sda = nullptr;                      // Kind::I2c
  gpio_num_t* scl = nullptr;
  uint32_t* hz = nullptr;
};

// Bus ids are names for device ports to point at, not text for the web UI, so
// they keep to characters that read the same in any file.
bool valid_bus_id(const char* id) {
  size_t length = strlen(id);
  if (length == 0 || length > 32) {
    return false;
  }
  for (const char* c = id; *c != '\0'; c++) {
    if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-') {
      return false;
    }
  }
  return true;
}

// Reads an I2C device port's "address": a number, or a string such as "0x3C"
// to match the datasheets, since JSON has no hex numbers. Returns fallback when
// the port gives none, and -1, having said why, when it is no 7-bit address.
int read_i2c_address(JsonObjectConst port, int fallback, const char* name, std::vector<ConfigIssue>& issues) {
  JsonVariantConst value = port["address"];
  if (value.isNull()) {
    return fallback;
  }
  long address = -1;
  if (value.is<int>()) {
    address = value.as<int>();
  } else if (value.is<const char*>()) {
    const char* text = value.as<const char*>();
    char* end = nullptr;
    address = strtol(text, &end, 0);
    if (end == text || *end != '\0') {
      address = -1;
    }
  }
  if (address < 0x08 || address > 0x77) {
    issues.push_back({ConfigIssueLevel::Error, name,
                      "address must be a 7-bit I2C address, 0x08-0x77, as a number or a string such as \"0x3C\""});
    return -1;
  }
  return address;
}

// The finding for a device whose bus is missing or is no enabled port of that kind.
std::string missing_bus(const std::string& id, const char* kind) {
  if (id.empty()) {
    return std::string("bus is required: the id of the ") + kind + " port it sits on";
  }
  return "bus \"" + id + "\" is not the id of an enabled " + kind + " port";
}

// Reads the I2C bus a GPIO expander is on, and its address there.
bool read_i2c_connection(const BoardConfig& cfg, const std::vector<BusPort>& buses, JsonObjectConst port,
                         const char* name, IoExpanderConfig& expander, Validator& v, std::vector<ConfigIssue>& issues) {
  const ExpanderModel& model = *expander.model;
  const int address = read_i2c_address(port, 0, name, issues);
  if (address < 0) {
    return false;
  }
  if (address < model.first_i2c_address || address > model.last_i2c_address) {
    char text[80];
    snprintf(text, sizeof(text), "address must be 0x%02X-0x%02X, as the address pins of the %s are wired",
             model.first_i2c_address, model.last_i2c_address, model.type);
    v.error(name, text);
  }
  expander.address = address;

  const std::string bus = port["bus"] | "";
  const auto on = std::find_if(buses.begin(), buses.end(), [&](const BusPort& b) { return !b.spi && b.id == bus; });
  if (on == buses.end()) {
    v.error(name, missing_bus(bus, "i2c"));
    return false;
  }
  expander.sda = on->pins[0];
  expander.scl = on->pins[1];
  expander.i2c_hz = on->hz;
  for (const IoExpanderConfig& other : cfg.expanders) {
    if (other.sda == expander.sda && other.address == expander.address) {
      v.error(name, "address is the same as that of " + other.id + ", on the same bus");
    }
  }
  return true;
}

// Reads the port of a GPIO expander, whose pins other ports then name by its id.
bool read_expander(BoardConfig& cfg, const std::vector<BusPort>& buses, JsonObjectConst port, const PortPins& gpio,
                   const char* name, const ExpanderModel& model, Validator& v, std::vector<ConfigIssue>& issues) {
  IoExpanderConfig expander;
  expander.model = &model;
  expander.id = port["id"] | "";
  if (!valid_bus_id(expander.id.c_str())) {
    v.error(name, std::string("id is required, in letters, digits, _ and -: ports name it in ") + model.type + "_id");
  }

  // For a chip that is not on I2C, what it is wired to has to be looked up here instead
  if (model.first_i2c_address != 0 && !read_i2c_connection(cfg, buses, port, name, expander, v, issues)) {
    return false;
  }

  // One interrupt pin can serve several expanders. They must not drive it against each other then, so all of them
  // only pull it low.
  expander.open_drain_interrupt = port["open_drain_interrupt"] | false;
  bool all_open_drain = expander.open_drain_interrupt;
  std::vector<IoExpanderConfig*> sharing;
  const int interrupt_pin = pin_of(gpio, "interrupt_pin");
  const int reset_pin = pin_of(gpio, "reset_pin");
  for (IoExpanderConfig& other : cfg.expanders) {
    if (interrupt_pin >= 0 && other.interrupt_pin == interrupt_pin) {
      sharing.push_back(&other);
      all_open_drain &= other.open_drain_interrupt;
    }
    if (reset_pin >= 0 && other.reset_pin == reset_pin) {
      expander.reset_pin = other.reset_pin;  // One can serve several expanders as well
    }
  }
  if (expander.reset_pin == GPIO_NUM_NC) {
    expander.reset_pin = v.take(name, "reset_pin", reset_pin, PinRole::Output);
  }
  if (sharing.empty()) {
    expander.interrupt_pin = v.take(name, "interrupt_pin", interrupt_pin, PinRole::Input);
  } else {
    expander.interrupt_pin = sharing[0]->interrupt_pin;
    if (!all_open_drain) {
      v.warn(name, "interrupt_pin is shared with " + sharing[0]->id +
                       ", so open_drain_interrupt is used on both, which takes a pull-up resistor to 3.3 V");
    }
  }
  if (cfg.expanders.size() == MAX_IO_EXPANDERS) {
    v.error(name, "the firmware supports " + std::to_string(MAX_IO_EXPANDERS) + " GPIO expanders at most");
  }

  if (v.port_failed()) {
    return false;
  }
  for (IoExpanderConfig* other : sharing) {
    other->open_drain_interrupt = expander.open_drain_interrupt = true;
  }
  cfg.expanders.push_back(expander);
  return true;
}

// A device port still written the way files were before bus ports had ids.
bool lists_spi_lines(JsonObjectConst gpio, const char* clock, const char* out, const char* in) {
  return pin_of(gpio, clock) >= 0 || pin_of(gpio, out) >= 0 || pin_of(gpio, in) >= 0;
}

// Settles the buses once every port has been read, so a bus port may come
// anywhere in the file, before or after the devices that name it.
//
// SPI ports that name a controller get it first, the rest whichever of the two
// is left. Then every device gets the lines of the bus port its "bus" names.
// What may share a bus is up to the drivers: the CAN controllers' SPI driver
// takes a bus's peripheral over entirely, so a bus with an MCP2515 or MCP2518FD
// on it carries CAN controllers only, and the SD card, which goes through the
// Arduino SPI class, needs a bus without them. The chip has two I2C
// controllers, so two i2c ports at most.
void resolve_buses(BoardConfig& cfg, std::vector<ConfigIssue>& issues, std::vector<BusPort>& buses,
                   std::vector<BusUser>& users) {
  auto reject = [&](size_t row, const std::string& who, const std::string& text) {
    issues.push_back({ConfigIssueLevel::Error, who, text});
    cfg.rows[row].status = PortStatus::Invalid;
  };

  // SPI controllers
  std::string controller_of[2];
  for (BusPort& b : buses) {
    if (b.spi && b.controller >= 0) {
      if (!controller_of[b.controller].empty()) {
        reject(b.row, b.name,
               std::string("spi_bus ") + SPI_CONTROLLERS[b.controller].name + " is already taken by " +
                   controller_of[b.controller]);
        b.usable = false;
        continue;
      }
      controller_of[b.controller] = b.name;
    }
  }
  for (BusPort& b : buses) {
    if (b.spi && b.controller < 0) {
      b.controller = controller_of[0].empty() ? 0 : controller_of[1].empty() ? 1 : -1;
      if (b.controller < 0) {
        reject(b.row, b.name,
               "the " CHIP_NAME " has two SPI buses, taken by " + controller_of[0] + " and " + controller_of[1]);
        b.usable = false;
        continue;
      }
      controller_of[b.controller] = b.name;
    }
  }
  for (BusPort& b : buses) {
    if (b.spi && b.usable) {
      SpiBus& bus = cfg.spi_buses[b.controller];
      bus.enabled = true;
      bus.name = b.name;
      bus.sck = b.pins[0];
      bus.mosi = b.pins[1];
      bus.miso = b.pins[2];
      cfg.rows[b.row].pins += std::string(" (") + SPI_CONTROLLERS[b.controller].name + ")";
    }
  }

  auto find = [&](const BusUser& user) -> const BusPort* {
    for (const BusPort& b : buses) {
      if (b.usable && b.id == user.bus && b.spi == (user.kind != BusUser::Kind::I2c)) {
        return &b;
      }
    }
    return nullptr;
  };
  auto missing = [&](const BusUser& user) {
    return missing_bus(user.bus, user.kind == BusUser::Kind::I2c ? "i2c" : "spi");
  };

  // The CAN controllers first, so the SD card can be kept off their buses.
  std::string can_on[2];
  for (const BusUser& user : users) {
    if (user.kind != BusUser::Kind::Can) {
      continue;
    }
    const BusPort* b = find(user);
    if (b == nullptr) {
      reject(user.row, user.name, missing(user));
      drop_interface(cfg, user.iface);
      *user.can = McpPorts();
      continue;
    }
    McpPorts& m = *user.can;
    m.bus = SPI_CONTROLLERS[b->controller].bus;
    m.sck = b->pins[0];
    m.sdi = b->pins[1];
    m.sdo = b->pins[2];
    can_on[b->controller] = user.name;
  }
  for (const BusUser& user : users) {
    if (user.kind == BusUser::Kind::Can) {
      continue;
    }
    const BusPort* b = find(user);
    std::string text = b == nullptr ? missing(user) : "";
    if (b != nullptr && user.kind == BusUser::Kind::Sd && !can_on[b->controller].empty()) {
      text = b->name + " carries " + can_on[b->controller] + "; the SD card needs a bus without CAN controllers";
    }
    if (!text.empty()) {
      reject(user.row, user.name, text);
      if (user.kind == BusUser::Kind::Sd) {
        cfg.sd_cs = GPIO_NUM_NC;
      }
      continue;
    }
    if (user.kind == BusUser::Kind::Sd) {
      cfg.sd_bus = SPI_CONTROLLERS[b->controller].bus;
      cfg.sd_sclk = b->pins[0];
      cfg.sd_mosi = b->pins[1];
      cfg.sd_miso = b->pins[2];
    } else {
      *user.sda = b->pins[0];
      *user.scl = b->pins[1];
      *user.hz = b->hz;
    }
  }
}

// ── Parsing ──────────────────────────────────────────────────────────────────

// The ports in the order to read them, each with its place in the file. The ports
// that use the pins of a GPIO expander need to find it, and an expander needs its
// bus, so those are read ahead of the rest. All others stay in the order of the
// file, which decides who gets a pin that two of them name.
std::vector<std::pair<JsonObjectConst, size_t>> reading_order(JsonArrayConst ports) {
  std::vector<std::string> expander_buses;
  for (JsonObjectConst port : ports) {
    if ((port["enabled"] | false) && find_expander_model(port["type"] | "") != nullptr) {
      expander_buses.push_back(port["bus"] | "");
    }
  }
  auto stage_of = [&](JsonObjectConst port) {
    const char* type = port["type"] | "";
    const char* id = port["id"] | "";
    if (strcmp(type, "i2c") == 0 && std::count(expander_buses.begin(), expander_buses.end(), id) > 0) {
      return 0;
    }
    return find_expander_model(type) != nullptr ? 1 : 2;
  };

  std::vector<std::pair<JsonObjectConst, size_t>> order;
  for (int stage = 0; stage <= 2; stage++) {
    size_t place = 0;
    for (JsonObjectConst port : ports) {
      if (stage_of(port) == stage) {
        order.push_back({port, place});
      }
      place++;
    }
  }
  return order;
}

// Fills cfg, which the caller passes in freshly constructed. Returns false when
// the document cannot be used at all, as opposed to individual ports being
// rejected.
bool parse_document(const char* json, size_t length, BoardConfig& cfg, std::vector<ConfigIssue>& issues) {
  if (length == 0 || length > BOARD_CONFIG_MAX_BYTES) {
    issues.push_back({ConfigIssueLevel::Error, "",
                      "File is empty or larger than the " + std::to_string(BOARD_CONFIG_MAX_BYTES) + " byte limit"});
    return false;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, json, length);
  if (err) {
    issues.push_back({ConfigIssueLevel::Error, "", std::string("Not valid JSON: ") + err.c_str()});
    return false;
  }

  int version = doc["config_version"] | 0;
  if (version != 1) {
    issues.push_back({ConfigIssueLevel::Error, "",
                      "config_version is " + std::to_string(version) + ", this firmware understands 1"});
    return false;
  }

  const char* mcu = doc["board"]["mcu"] | "";
  if (strcmp(mcu, CHIP_MCU) != 0) {
    issues.push_back(
        {ConfigIssueLevel::Error, "", std::string("board.mcu is \"") + mcu + "\", this firmware runs on " CHIP_MCU});
    return false;
  }

  const int flash_mb = doc["board"]["flash_mb"] | 0;
  const int board_flash_mb = ESP.getFlashChipSize() / (1024 * 1024);  // 0 when the flash chip's id does not tell
  if (board_flash_mb > 0 && flash_mb > board_flash_mb) {
    issues.push_back({ConfigIssueLevel::Error, "",
                      "board.flash_mb is " + std::to_string(flash_mb) + ", this board has " +
                          std::to_string(board_flash_mb) + " MB of flash"});
    return false;
  }

  JsonArrayConst ports = doc["ports"];
  if (ports.isNull() || ports.size() == 0) {
    issues.push_back({ConfigIssueLevel::Error, "", "No ports defined"});
    return false;
  }

  cfg.name = doc["board"]["name"] | "Unnamed board";
  cfg.pin_layout = doc["board"]["pin_layout"] | "";
  cfg.revision = doc["board"]["revision"] | "";
  cfg.notes = doc["board"]["notes"] | "";

  Validator v(issues, doc["strict"] | false, cfg.expanders);
  std::map<std::string, int> enabled_count;
  std::vector<BusPort> buses;
  std::vector<BusUser> bus_users;

  auto add_interface = [&cfg](comm_interface iface, const char* name, const char* type) {
    cfg.interfaces.push_back(iface);
    cfg.interface_names.push_back(sanitize_label(name, type));
    cfg.rows.back().has_interface = true;
    cfg.rows.back().interface = iface;
  };

  const auto order = reading_order(ports);
  for (const auto& [port, place] : order) {
    const char* type = port["type"] | "";
    const char* name = port["name"] | type;
    bool enabled = port["enabled"] | false;
    const ExpanderModel* expander_model = find_expander_model(type);
    PortPins gpio{port["gpio"], {}};

    cfg.rows.push_back({type, name, describe_port(port), PortStatus::Inactive});

    if (!enabled) {
      continue;  // described but not claimed, so its pins are free for others
    }

    // Two enabled ports of the same type would both want the same HAL slot.
    // Bus ports may be several of a type, but each id names one bus.
    std::string key = type;
    std::string per;
    bool bus_port = strcmp(type, "spi") == 0 || strcmp(type, "i2c") == 0;
    if (strcmp(type, "mcp2518fd") == 0) {
      key += std::to_string(port["interface"] | 1);
      per = " for interface " + std::to_string(port["interface"] | 1);
    } else if (bus_port) {
      key = std::string("bus ") + (port["id"] | "");
      per = std::string(" with id \"") + (port["id"] | "") + "\"";
    } else if (expander_model != nullptr) {  // of which there may be several too, each with an id
      key += std::string(" ") + (port["id"] | "");
      per = std::string(" with id \"") + (port["id"] | "") + "\"";
    }
    if (++enabled_count[key] > 1) {
      issues.push_back({ConfigIssueLevel::Error, name,
                        std::string("A second ") + (bus_port ? "bus" : std::string("\"") + type + "\"") +
                            " port is already enabled" + per + "; only one may be"});
      cfg.rows.back().status = PortStatus::Invalid;
      continue;
    }

    v.begin_port(type, port);
    read_expander_pins(cfg, port, type, name, gpio, v);

    // A port without a pin its type cannot work without is rejected, rather than
    // left active with nothing behind it. The branches below still check the
    // pins it does give, so every finding about the port shows at once.
    std::string missing = missing_pins(type, gpio);
    if (!missing.empty()) {
      v.error(name, missing);
    }

    // The dispatch below leaves every rejected port through a bare return, so
    // whether it was applied is the lambda's result rather than something each
    // branch has to remember to record. A type added here also goes into
    // known_port_types(), so the hardware page lists it.
    bool applied = [&]() -> bool {
      if (strcmp(type, "statusled") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.led = pin;
        cfg.led_count = port["led_count"] | 1;
        cfg.led_max_brightness = port["max_brightness"] | 40;
        const char* order = port["color_order"] | "rgb";
        if (strcmp(order, "grb") == 0) {
          cfg.led_grb = true;
        } else if (strcmp(order, "rgb") != 0) {
          issues.push_back({ConfigIssueLevel::Warning, name,
                            std::string("color_order \"") + order + "\" is not \"rgb\" or \"grb\", using rgb"});
        }

      } else if (strcmp(type, "i2c") == 0) {
        const char* id = port["id"] | "";
        if (!valid_bus_id(id)) {
          issues.push_back({ConfigIssueLevel::Error, name,
                            "id is required, in letters, digits, _ and -: device ports name it in bus"});
          return false;
        }
        BusPort bus;
        bus.id = id;
        bus.name = name;
        bus.row = cfg.rows.size() - 1;
        bus.pins[0] = v.take(name, "sda", pin_of(gpio, "sda"), PinRole::Bus);
        bus.pins[1] = v.take(name, "scl", pin_of(gpio, "scl"), PinRole::Bus);
        if (v.port_failed())
          return false;
        if (std::count_if(buses.begin(), buses.end(), [](const BusPort& b) { return !b.spi; }) == 2) {
          issues.push_back({ConfigIssueLevel::Error, name,
                            "the " CHIP_NAME " has two I2C controllers, both taken by other i2c ports"});
          return false;
        }
        // The ESP32-S3 runs I2C at up to 800 kHz; the default is the fast-mode
        // 400 kHz the display and the DAC are specified for.
        JsonVariantConst freq = port["freq_hz"];
        long hz = freq.isNull() ? 400000 : freq.is<long>() ? freq.as<long>() : -1;
        if (hz < 1000 || hz > 800000) {
          issues.push_back({ConfigIssueLevel::Error, name, "freq_hz must be 1000-800000, in Hz"});
          return false;
        }
        if (hz > 400000) {
          issues.push_back({ConfigIssueLevel::Warning, name,
                            "freq_hz is above 400 kHz, as fast as the SSD1306, the MCP23017 at 3.3 V, and the "
                            "MCP4725 outside its high-speed mode, are specified to go"});
        }
        bus.hz = hz;
        buses.push_back(bus);

      } else if (expander_model != nullptr) {
        return read_expander(cfg, buses, port, gpio, name, *expander_model, v, issues);

      } else if (strcmp(type, "display_ssd1306") == 0 || strcmp(type, "precharge_dac") == 0) {
        if (!gpio.isNull()) {
          issues.push_back(
              {ConfigIssueLevel::Error, name, "lists sda and scl: put them on an i2c port and name its id in bus"});
          return false;
        }
        bool display = type[0] == 'd';
        // Without an address the display is looked for where the other boards
        // look, 0x3C and then 0x3D, and the DAC is taken to be at its usual 0x61.
        int address = read_i2c_address(port, display ? 0 : 0x61, name, issues);
        if (address < 0) {
          return false;
        }
        if (display) {
          cfg.display_address = address;
          cfg.display_rotate_180 = port["rotate_180"] | false;
        } else {
          cfg.precharge_dac_address = address;
        }
        BusUser user{BusUser::Kind::I2c, cfg.rows.size() - 1, name, port["bus"] | ""};
        user.sda = display ? &cfg.display_sda : &cfg.precharge_dac_sda;
        user.scl = display ? &cfg.display_scl : &cfg.precharge_dac_scl;
        user.hz = display ? &cfg.display_i2c_hz : &cfg.precharge_dac_i2c_hz;
        bus_users.push_back(user);

      } else if (strcmp(type, "contactor_control") == 0) {
        gpio_num_t pos = v.take(name, "positive", pin_of(gpio, "positive"), PinRole::Output);
        gpio_num_t neg = v.take(name, "negative", pin_of(gpio, "negative"), PinRole::Output);
        gpio_num_t pre = v.take(name, "precharge", pin_of(gpio, "precharge"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.positive = pos;
        cfg.negative = neg;
        cfg.precharge = pre;
        read_active_low(cfg, port["active_low"], name, {{"positive", pos}, {"negative", neg}, {"precharge", pre}},
                        issues);
        for (gpio_num_t pin : {pos, neg, pre}) {
          cfg.mark_on_expander(pin, &IoExpanderConfig::contactors);
        }

      } else if (strcmp(type, "contactor_second_battery") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.second_battery = pin;
        read_active_low(cfg, port["active_low"], name, {{"pin", pin}}, issues);
        cfg.mark_on_expander(pin, &IoExpanderConfig::contactors);

      } else if (strcmp(type, "contactor_third_battery") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.third_battery = pin;
        read_active_low(cfg, port["active_low"], name, {{"pin", pin}}, issues);
        cfg.mark_on_expander(pin, &IoExpanderConfig::contactors);

      } else if (strcmp(type, "bms_power") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Output);
        bool hold = port["reset_hold"] | false;
        if (hold && pin != GPIO_NUM_NC && !io_on_expander(pin) && !pin_is_rtc(pin)) {
          // The port stays usable, the latch does not: RTC hold only reaches these pins.
          // A GPIO expander needs no latch, as it does not restart with the ESP32.
          // Reported as a warning for that reason - failing the whole port here would
          // take BMS power away over a feature the board can simply do without.
          issues.push_back({ConfigIssueLevel::Warning, name,
                            "reset_hold needs an RTC-capable pin (" CHIP_RTC_PINS "), so the latch is dropped"});
          hold = false;
        }
        if (hold && io_on_expander(pin)) {
          // Its reset pin does need the latch, if it has one: see hold_io_expander_outputs()
          const gpio_num_t reset_pin = cfg.expanders[expander_of(pin)].reset_pin;
          if (reset_pin != GPIO_NUM_NC && !pin_has_latch(reset_pin)) {
            issues.push_back({ConfigIssueLevel::Warning, name,
                              "reset_hold needs the reset_pin of the expander on an RTC-capable pin (" CHIP_RTC_PINS
                              "), so the latch is dropped"});
            hold = false;
          }
        }
        if (v.port_failed())
          return false;
        cfg.bms_power = pin;
        read_active_low(cfg, port["active_low"], name, {{"pin", pin}}, issues);
        cfg.bms_power_always_on = port["always_on"] | false;
        cfg.bms_power_reset_hold = hold;
        if (hold) {
          cfg.mark_on_expander(pin, &IoExpanderConfig::held);
        }

      } else if (strcmp(type, "precharge_control") == 0) {
        gpio_num_t hia = v.take(name, "hia4v1", pin_of(gpio, "hia4v1"), PinRole::Output);
        gpio_num_t dis = v.take(name, "inverter_disconnect", pin_of(gpio, "inverter_disconnect"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.hia4v1 = hia;
        cfg.inverter_disconnect = dis;

      } else if (strcmp(type, "sma_enable") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Input);
        gpio_num_t led = v.take(name, "led", pin_of(gpio, "led"), PinRole::Output);
        const uint8_t pull = pull_mode(port, "none", name, issues);
        v.check_pull(name, pin, pull);
        if (v.port_failed())
          return false;
        cfg.sma_enable = pin;
        cfg.sma_led = led;
        cfg.sma_enable_pull = pull;
        cfg.sma_enable_active_low = port["active_low"] | false;

      } else if (strcmp(type, "inverter_off_grid") == 0) {
        // The inverter's 12 or 24 V backup output lights an optocoupler, whose transistor pulls the
        // input up to 3.3 V while the inverter runs off grid, so the chip's pull-down holds it low
        // otherwise. An optocoupler pulling the input to GND instead goes with pull up and active_low.
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Input);
        const uint8_t pull = pull_mode(port, "down", name, issues);
        v.check_pull(name, pin, pull);
        if (v.port_failed())
          return false;
        cfg.inverter_off_grid = pin;
        cfg.inverter_off_grid_pull = pull;
        cfg.inverter_off_grid_active_low = port["active_low"] | false;
        JsonVariantConst delay = port["return_delay"];
        long seconds = delay.isNull() ? 0 : delay.is<long>() ? delay.as<long>() : -1;
        if (seconds < 0 || seconds > 300) {
          const long used = seconds > 300 ? 300 : 0;
          issues.push_back({ConfigIssueLevel::Warning, name,
                            "return_delay must be 0-300, in seconds, so " + std::to_string(used) + " is used"});
          seconds = used;
        }
        cfg.inverter_off_grid_return_delay_s = seconds;

      } else if (strcmp(type, "nativecan") == 0) {
        gpio_num_t tx = v.take(name, "tx", pin_of(gpio, "tx"), PinRole::Bus);
        gpio_num_t rx = v.take(name, "rx", pin_of(gpio, "rx"), PinRole::Input);
        gpio_num_t se = v.take(name, "se", pin_of(gpio, "se"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.can_tx = tx;
        cfg.can_rx = rx;
        cfg.can_se = se;
        read_active_low(cfg, port["active_low"], name, {{"se", se}}, issues);
        add_interface(comm_interface::CanNative, name, type);

      } else if (strcmp(type, "spi") == 0) {
        const char* id = port["id"] | "";
        if (!valid_bus_id(id)) {
          issues.push_back({ConfigIssueLevel::Error, name,
                            "id is required, in letters, digits, _ and -: device ports name it in bus"});
          return false;
        }
        BusPort bus;
        bus.id = id;
        bus.name = name;
        bus.row = cfg.rows.size() - 1;
        bus.spi = true;
        const char* controller = port["spi_bus"] | "";
        for (int i = 0; i < 2; i++) {
          if (strcmp(controller, SPI_CONTROLLERS[i].name) == 0) {
            bus.controller = i;
          }
        }
        if (*controller != '\0' && bus.controller < 0) {
          issues.push_back({ConfigIssueLevel::Error, name,
                            std::string("spi_bus must be \"") + SPI_CONTROLLERS[0].name + "\" or \"" +
                                SPI_CONTROLLERS[1].name + "\", or left out for whichever is free"});
          return false;
        }
        bus.pins[0] = v.take(name, "sck", pin_of(gpio, "sck"), PinRole::Bus);
        bus.pins[1] = v.take(name, "mosi", pin_of(gpio, "mosi"), PinRole::Bus);
        bus.pins[2] = v.take(name, "miso", pin_of(gpio, "miso"), PinRole::Input);
        if (v.port_failed())
          return false;
        buses.push_back(bus);

      } else if (strcmp(type, "mcp2515") == 0) {
        McpPorts m;
        if (!port["spi_bus"].isNull() || lists_spi_lines(gpio, "sck", "mosi", "miso")) {
          issues.push_back(
              {ConfigIssueLevel::Error, name,
               "lists bus lines or spi_bus: put sck, mosi and miso on an spi port and name its id in bus"});
          return false;
        }
        m.cs = v.take(name, "cs", pin_of(gpio, "cs"), PinRole::Output);
        m.intr = v.take(name, "int", pin_of(gpio, "int"), PinRole::Input);
        if (io_on_expander(m.intr)) {
          v.warn(name,
                 "int is on a GPIO expander, too slow for this chip, which holds one received frame. So the chip is "
                 "polled instead, which takes CPU time, and can lose frames on a busy bus");
        }
        m.rst = v.take(name, "rst", pin_of(gpio, "rst"), PinRole::Output);
        if (v.port_failed())
          return false;
        m.enabled = true;
        m.name = name;
        m.freq = port["freq_hz"] | 0;
        cfg.mcp2515 = m;
        BusUser user{BusUser::Kind::Can, cfg.rows.size() - 1, name, port["bus"] | ""};
        user.can = &cfg.mcp2515;
        user.iface = comm_interface::CanAddonMcp2515;
        bus_users.push_back(user);
        add_interface(comm_interface::CanAddonMcp2515, name, type);

      } else if (strcmp(type, "mcp2518fd") == 0) {
        int index = (port["interface"] | 1) - 1;
        if (index < 0 || index > 1) {
          issues.push_back({ConfigIssueLevel::Error, name, "interface must be 1 or 2"});
          return false;
        }
        McpPorts m;
        if (!port["spi_bus"].isNull() || lists_spi_lines(gpio, "sck", "sdi", "sdo")) {
          issues.push_back({ConfigIssueLevel::Error, name,
                            "lists bus lines or spi_bus: put sck, sdi and sdo on an spi port, as sck, mosi and miso, "
                            "and name its id in bus"});
          return false;
        }
        m.cs = v.take(name, "cs", pin_of(gpio, "cs"), PinRole::Output);
        m.intr = v.take(name, "int", pin_of(gpio, "int"), PinRole::Input);
        if (v.port_failed())
          return false;
        m.enabled = true;
        m.name = name;
        m.freq = port["freq_hz"] | 0;
        m.clkodiv = port["clkodiv"] | 0b11;
        cfg.mcp2518fd[index] = m;
        BusUser user{BusUser::Kind::Can, cfg.rows.size() - 1, name, port["bus"] | ""};
        user.can = &cfg.mcp2518fd[index];
        user.iface = index == 0 ? comm_interface::CanFdAddonMcp2518 : comm_interface::CanFdAddonMcp2518_2;
        bus_users.push_back(user);
        add_interface(index == 0 ? comm_interface::CanFdAddonMcp2518 : comm_interface::CanFdAddonMcp2518_2, name, type);

      } else if (strcmp(type, "rs485") == 0) {
        gpio_num_t tx = v.take(name, "tx", pin_of(gpio, "tx"), PinRole::Bus);
        gpio_num_t rx = v.take(name, "rx", pin_of(gpio, "rx"), PinRole::Input);
        gpio_num_t de = v.take(name, "de_re", pin_of(gpio, "de_re"), PinRole::Output);
        gpio_num_t en = v.take(name, "en", pin_of(gpio, "en"), PinRole::Output);
        gpio_num_t se = v.take(name, "se", pin_of(gpio, "se"), PinRole::Output);
        gpio_num_t en5v = v.take(name, "pin_5v_en", pin_of(gpio, "pin_5v_en"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.rs485_tx = tx;
        cfg.rs485_rx = rx;
        cfg.rs485_de = de;
        cfg.rs485_en = en;
        cfg.rs485_se = se;
        cfg.pin_5v_en = en5v;
        // The direction pin keeps de_active_high, which predates this key.
        read_active_low(cfg, port["active_low"], name, {{"en", en}, {"se", se}, {"pin_5v_en", en5v}}, issues);
        cfg.rs485_de_active_high = port["de_active_high"] | true;
        add_interface(comm_interface::RS485, name, type);

      } else if (strcmp(type, "e_stop") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Input);
        const uint8_t pull = pull_mode(port, "none", name, issues);
        v.check_pull(name, pin, pull);
        if (v.port_failed())
          return false;
        cfg.equipment_stop = pin;
        cfg.equipment_stop_pull = pull;
        cfg.equipment_stop_active_low = port["active_low"] | true;

      } else if (strcmp(type, "longpress_reset") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Input);
        const uint8_t pull = pull_mode(port, "up", name, issues);
        v.check_pull(name, pin, pull);
        if (v.port_failed())
          return false;
        cfg.ap_button = pin;
        cfg.ap_button_pull = pull;

      } else if (strcmp(type, "battery_wakeup") == 0) {
        gpio_num_t w1 = v.take(name, "wup1", pin_of(gpio, "wup1"), PinRole::Output);
        gpio_num_t w2 = v.take(name, "wup2", pin_of(gpio, "wup2"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.wup1 = w1;
        cfg.wup2 = w2;

      } else if (strcmp(type, "chademo") == 0) {
        gpio_num_t p2 = v.take(name, "pin2", pin_of(gpio, "pin2"), PinRole::Output);
        gpio_num_t p4 = v.take(name, "pin4", pin_of(gpio, "pin4"), PinRole::Input);
        gpio_num_t p7 = v.take(name, "pin7", pin_of(gpio, "pin7"), PinRole::Input);
        gpio_num_t p10 = v.take(name, "pin10", pin_of(gpio, "pin10"), PinRole::Output);
        gpio_num_t lock = v.take(name, "lock", pin_of(gpio, "lock"), PinRole::Output);
        gpio_num_t ct = v.take(name, "ct", pin_of(gpio, "ct"), PinRole::Input);
        if (ct != GPIO_NUM_NC && !pin_is_adc1(ct)) {
          v.error(name, "ct must be on ADC1 (" CHIP_ADC1_PINS "); ADC2 is unusable while Wi-Fi is up");
        }
        if (v.port_failed())
          return false;
        cfg.chademo_2 = p2;
        cfg.chademo_4 = p4;
        cfg.chademo_7 = p7;
        cfg.chademo_10 = p10;
        cfg.chademo_lock = lock;
        cfg.chademo_ct = ct;

      } else if (strcmp(type, "current_sensor_adc") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Input);
        if (pin != GPIO_NUM_NC && !pin_is_adc1(pin)) {
          v.error(name, "pin must be on ADC1 (" CHIP_ADC1_PINS "); ADC2 is unusable while Wi-Fi is up");
        }
        if (v.port_failed())
          return false;
        cfg.current_sensor_adc = pin;

      } else if (strcmp(type, "sdcard") == 0) {
        if (!port["spi_bus"].isNull() || lists_spi_lines(gpio, "sclk", "mosi", "miso")) {
          issues.push_back({ConfigIssueLevel::Error, name,
                            "lists bus lines or spi_bus: put sclk, mosi and miso on an spi port, as sck, mosi and "
                            "miso, and name its id in bus"});
          return false;
        }
        gpio_num_t cs = v.take(name, "cs", pin_of(gpio, "cs"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.sd_cs = cs;
        bus_users.push_back({BusUser::Kind::Sd, cfg.rows.size() - 1, name, port["bus"] | ""});

      } else if (strcmp(type, "powersupply_ac_ok") == 0 || strcmp(type, "powersupply_bat_low") == 0) {
        // The power supply's open collector or relay contact pulls the input low while it
        // signals, as the Mean Well DRC series does, so the chip's pull-up and active low suit
        // it as wired. A supply that signals the other way round sets active_low to false.
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Input);
        const uint8_t pull = pull_mode(port, "up", name, issues);
        v.check_pull(name, pin, pull);
        if (v.port_failed())
          return false;
        PsuInput& input = strcmp(type, "powersupply_ac_ok") == 0 ? cfg.psu_ac_ok : cfg.psu_bat_low;
        input.pin = pin;
        input.pull = pull;
        input.active_low = port["active_low"] | true;

      } else {
        issues.push_back({ConfigIssueLevel::Warning, name, std::string("Unknown port type \"") + type + "\", ignored"});
        return false;
      }
      return true;
    }();

    cfg.rows.back().status = applied ? PortStatus::Active : PortStatus::Invalid;
    cfg.rows.back().on_usb_pins = v.port_on_usb_pins();
  }

  resolve_buses(cfg, issues, buses, bus_users);
  cfg.gpio0_claimed = v.claimed(0);
  // Active ports only: a rejected one, in a strict file for instance, must not cost the board its USB.
  for (const PortRow& row : cfg.rows) {
    cfg.usb_pins_claimed |= row.on_usb_pins && row.status == PortStatus::Active;
  }

  // From the order they were read in to that of the file
  std::vector<PortRow> rows(cfg.rows.size());
  for (size_t i = 0; i < rows.size(); i++) {
    rows[order[i].second] = std::move(cfg.rows[i]);
  }
  cfg.rows = std::move(rows);

  cfg.valid = true;
  return true;
}

}  // namespace

const char* name_for_port_status(PortStatus status) {
  switch (status) {
    case PortStatus::Active:
      return "active";
    case PortStatus::Invalid:
      return "invalid";
    default:
      return "not enabled";
  }
}

const std::vector<const char*>& known_port_types() {
  static const std::vector<const char*> types = {"statusled",
                                                 "i2c",
                                                 "mcp23017",
                                                 "display_ssd1306",
                                                 "precharge_dac",
                                                 "contactor_control",
                                                 "contactor_second_battery",
                                                 "contactor_third_battery",
                                                 "bms_power",
                                                 "precharge_control",
                                                 "sma_enable",
                                                 "inverter_off_grid",
                                                 "nativecan",
                                                 "spi",
                                                 "mcp2515",
                                                 "mcp2518fd",
                                                 "rs485",
                                                 "e_stop",
                                                 "longpress_reset",
                                                 "battery_wakeup",
                                                 "chademo",
                                                 "current_sensor_adc",
                                                 "sdcard",
                                                 "powersupply_ac_ok",
                                                 "powersupply_bat_low"};
  return types;
}

const char* BoardConfig::name_for_interface(comm_interface iface) const {
  for (size_t i = 0; i < interfaces.size(); i++) {
    if (interfaces[i] == iface) {
      return interface_names[i].c_str();
    }
  }
  return "";
}

bool BoardConfig::has_errors() const {
  for (const auto& issue : issues) {
    if (issue.level == ConfigIssueLevel::Error) {
      return true;
    }
  }
  return false;
}

bool interface_for_description(const char* description, comm_interface& out) {
  static const struct {
    CAN_Interface can;
    comm_interface comm;
  } can_ports[] = {
      {CAN_NATIVE, comm_interface::CanNative},
      {CANFD_NATIVE, comm_interface::CanFdNative},
      {CAN_ADDON_MCP2515, comm_interface::CanAddonMcp2515},
      {CANFD_ADDON_MCP2518, comm_interface::CanFdAddonMcp2518},
      {CANFD_ADDON_MCP2518_2, comm_interface::CanFdAddonMcp2518_2},
  };
  for (const auto& port : can_ports) {
    if (strcmp(description, getCANInterfaceName(port.can)) == 0) {
      out = port.comm;
      return true;
    }
  }
  // RS485 and Modbus RTU protocols both run on the RS485 transceiver.
  if (strncmp(description, "RS485", 5) == 0) {
    out = comm_interface::RS485;
    return true;
  }
  return false;
}

bool validate_board_config(const char* json, size_t length, std::vector<ConfigIssue>& issues) {
  issues.clear();
  // On the heap: the upload handler runs this on the 4 KB AsyncTCP task stack.
  std::unique_ptr<BoardConfig> scratch(new (std::nothrow) BoardConfig());
  if (!scratch) {
    issues.push_back({ConfigIssueLevel::Error, "", "Not enough memory to check the file"});
    return false;
  }
  if (!parse_document(json, length, *scratch, issues)) {
    return false;
  }
  for (const auto& issue : issues) {
    if (issue.level == ConfigIssueLevel::Error) {
      // Individual ports may fail and the file still be worth storing, but the
      // upload page reports them so the user can fix the file before rebooting.
      return true;
    }
  }
  return true;
}

void erase_board_config() {
  // Formats rather than removing the files one by one, so nothing is left behind
  // by a name this build does not know about.
  if (LittleFS.format()) {
    logging.println("Board config: filesystem formatted");
  } else {
    logging.println("Board config: filesystem could not be formatted");
  }
  // On the heap: both factory resets run this on a 4 KB task stack.
  std::unique_ptr<BoardConfig> fresh(new (std::nothrow) BoardConfig());
  if (fresh) {
    board_config = std::move(*fresh);
  }
}

bool store_board_config(const char* json, size_t length) {
  LittleFS.remove(BOARD_CONFIG_BACKUP_PATH);
  if (LittleFS.exists(BOARD_CONFIG_PATH)) {
    LittleFS.rename(BOARD_CONFIG_PATH, BOARD_CONFIG_BACKUP_PATH);
  }

  File f = LittleFS.open(BOARD_CONFIG_PATH, "w");
  if (!f) {
    logging.println("Board config: could not open " BOARD_CONFIG_PATH " for writing");
    LittleFS.rename(BOARD_CONFIG_BACKUP_PATH, BOARD_CONFIG_PATH);
    return false;
  }
  size_t written = f.write(reinterpret_cast<const uint8_t*>(json), length);
  f.close();

  if (written != length) {
    logging.printf("Board config: wrote %u of %u bytes, restoring the previous file\n", (unsigned)written,
                   (unsigned)length);
    LittleFS.remove(BOARD_CONFIG_PATH);
    LittleFS.rename(BOARD_CONFIG_BACKUP_PATH, BOARD_CONFIG_PATH);
    return false;
  }

  logging.printf("Board config: stored %u bytes\n", (unsigned)written);
  return true;
}

void init_board_config() {
  // The partition is labelled spiffs for backwards compatibility with the
  // existing partition tables, but LittleFS is what we put in it: it mounts in
  // milliseconds where SPIFFS scans the whole partition, and it survives a power
  // cut mid-write. Formatting on first boot after an upgrade takes a few
  // seconds and happens here, before any task that could be starved by it.
  if (!LittleFS.begin(true, "/littlefs", 10, "spiffs")) {
    logging.println("Board config: filesystem could not be mounted, staying unconfigured");
    return;
  }

  File f = LittleFS.open(BOARD_CONFIG_PATH, "r");
  if (!f || f.isDirectory()) {
    logging.println("Board config: no " BOARD_CONFIG_PATH ", booting minimal - upload one from the web UI");
    return;
  }

  size_t length = f.size();
  if (length == 0 || length > BOARD_CONFIG_MAX_BYTES) {
    logging.printf("Board config: %s is %u bytes, refusing to parse it\n", BOARD_CONFIG_PATH, (unsigned)length);
    f.close();
    return;
  }

  std::unique_ptr<char[]> buffer(new (std::nothrow) char[length + 1]);
  if (!buffer) {
    logging.println("Board config: not enough heap to read the file");
    f.close();
    return;
  }
  f.readBytes(buffer.get(), length);
  buffer[length] = '\0';
  f.close();

  std::vector<ConfigIssue> issues;
  board_config = BoardConfig();
  bool usable = parse_document(buffer.get(), length, board_config, issues);
  board_config.issues = issues;

  if (!usable) {
    // The file was valid when it was uploaded, so something changed under it.
    // Keep it for inspection rather than leaving the user guessing.
    board_config = BoardConfig();
    board_config.issues = issues;
    LittleFS.remove(BOARD_CONFIG_INVALID_PATH);
    LittleFS.rename(BOARD_CONFIG_PATH, BOARD_CONFIG_INVALID_PATH);
    logging.println("Board config: file rejected, kept as " BOARD_CONFIG_INVALID_PATH ", booting minimal");
    for (const auto& issue : issues) {
      logging.printf("  %s\n", issue.text.c_str());
    }
    return;
  }

  logging.printf("Board config: loaded \"%s\"\n", board_config.title().c_str());
  for (const auto& issue : board_config.issues) {
    logging.printf("  %s: %s %s\n", issue.level == ConfigIssueLevel::Error ? "ERROR" : "warning", issue.port.c_str(),
                   issue.text.c_str());
  }
}

#endif  // HW_UNIFIED
