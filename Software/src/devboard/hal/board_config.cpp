#include "board_config.h"

#ifdef HW_UNIFIED_S3

#include <Arduino.h>
#include <LittleFS.h>
#include <map>
#include <memory>
#include <new>
#include <utility>
#include "../../lib/bblanchon-ArduinoJson/ArduinoJson.h"
#include "../utils/logging.h"

BoardConfig board_config;

namespace {

// ── ESP32-S3 pin capabilities ────────────────────────────────────────────────
//
// Everything here is a property of the chip, not of any particular board, which
// is why it lives in code rather than in the configuration file.

// How the firmware uses a pin. Decides which strapping rule applies: driving a
// strapping pin and letting external equipment drive it are different hazards,
// and a bus pin is driven by us but only after boot.
enum class PinRole : uint8_t { Output, Input, Bus };

bool pin_exists(int pin) {
  // GPIO0-21 and GPIO26-48. 22-25 are not bonded out on the S3.
  return (pin >= 0 && pin <= 21) || (pin >= 26 && pin <= 48);
}

bool pin_is_flash(int pin) {
  return pin >= 26 && pin <= 32;
}

bool pin_is_usb(int pin) {
  // USB Serial/JTAG, claimed because the unified image builds with USB CDC on boot.
  return pin == 19 || pin == 20;
}

bool pin_is_rtc(int pin) {
  return pin >= 0 && pin <= 21;
}

bool pin_is_adc1(int pin) {
  return pin >= 1 && pin <= 10;
}

bool pin_is_uart0(int pin) {
  return pin == 43 || pin == 44;
}

const char* strapping_reason(int pin) {
  switch (pin) {
    case 0:
      return "boot mode";
    case 3:
      return "JTAG source select";
    case 45:
      return "VDD_SPI voltage";
    case 46:
      return "boot mode";
    default:
      return nullptr;
  }
}

// ── Validation state ─────────────────────────────────────────────────────────

class Validator {
 public:
  Validator(std::vector<ConfigIssue>& issues, bool strict) : issues_(issues), strict_(strict) {}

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
    if (!pin_exists(pin)) {
      error(port, std::string(role_name) + ": GPIO" + std::to_string(pin) + " does not exist on the ESP32-S3");
      return GPIO_NUM_NC;
    }
    if (pin_is_flash(pin)) {
      error(port, std::string(role_name) + ": GPIO" + std::to_string(pin) + " is wired to the SPI flash");
      return GPIO_NUM_NC;
    }
    if (pin_is_usb(pin)) {
      error(port, std::string(role_name) + ": GPIO" + std::to_string(pin) + " is the USB Serial/JTAG port");
      return GPIO_NUM_NC;
    }

    auto claimed = claims_.find(pin);
    if (claimed != claims_.end()) {
      error(port, std::string(role_name) + ": GPIO" + std::to_string(pin) + " is already used by " + claimed->second);
      return GPIO_NUM_NC;
    }
    claims_[pin] = port + " " + role_name;

    const char* strap = strapping_reason(pin);
    if (strap != nullptr) {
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
                          ": GPIO0 selects download mode when held low at reset, so it cannot read an "
                          "external signal. Only the boot button belongs here.");
        }
      } else if (pin == 3) {
        // Sampled at reset, when an output of ours is still high impedance, so
        // only a pin something else drives can move the strap. Ignored anyway
        // unless EFUSE_STRAP_JTAG_SEL has been burned.
        if (role == PinRole::Input) {
          warn(port,
               std::string(role_name) + ": GPIO3 straps the JTAG source; equipment driving it at reset can change it");
        }
      } else if (role == PinRole::Input) {
        warn(port, std::string(role_name) + ": GPIO" + std::to_string(pin) + " straps the " + strap +
                       "; equipment driving it high at reset changes how the chip boots");
      } else {
        warn(port, std::string(role_name) + ": GPIO" + std::to_string(pin) + " straps the " + strap +
                       "; its level at reset decides how the chip boots");
      }
    }

    if (pin_is_uart0(pin)) {
      warn(port, std::string(role_name) + ": GPIO" + std::to_string(pin) +
                     " is UART0, so ROM bootloader output appears here after every reset");
    }

    return static_cast<gpio_num_t>(pin);
  }

  void begin_port(const char* type) {
    port_failed_ = false;
    type_ = type;
  }

  const std::string& type() const { return type_; }
  bool port_failed() const { return port_failed_; }
  bool claimed(int pin) const { return claims_.count(pin) != 0; }

 private:
  std::vector<ConfigIssue>& issues_;
  bool strict_;
  bool port_failed_ = false;
  std::string type_;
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

// Renders whatever pins a port names, whatever its type. Generic on purpose: a
// hand-written formatter per type is one more place for a port to go missing.
std::string describe_gpio(JsonObjectConst gpio) {
  std::vector<std::pair<std::string, int>> pins;
  for (JsonPairConst kv : gpio) {
    int pin = kv.value() | -1;
    if (pin >= 0) {
      pins.push_back({kv.key().c_str(), pin});
    }
  }
  if (pins.empty()) {
    return "no pins";
  }
  // A port with one pin has nothing to distinguish it from, so its role name
  // carries no information - it is just "pin" on every such port. Roles are
  // only worth the space once there is more than one to tell apart.
  if (pins.size() == 1) {
    return "GPIO" + std::to_string(pins[0].second);
  }
  std::string s;
  for (const auto& [role, pin] : pins) {
    if (!s.empty()) {
      s += ", ";
    }
    s += role;
    s += " GPIO";
    s += std::to_string(pin);
  }
  return s;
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

const char* spi_bus_name(uint8_t bus) {
  return bus == FSPI ? "fspi" : "hspi";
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

// Settles which pins each SPI CAN controller runs on once every port has been
// read. The two MCP2518FD interfaces share a bus when they name the same
// spi_bus: one of them lists sck, sdi and sdo and the other only its own cs and
// int, in whichever order the file has them. The sharing one is given the bus
// lines here, exactly as main's HAL hands the second interface the first one's
// pins, so it still comes up when it is the only one in use. Without them it
// would open the bus on GPIO -1.
//
// The SPI driver keeps the lines of whichever controller opened a bus first and
// ignores any others, so two ports on one bus that both list lines are refused
// rather than one of them silently running on the other's. The MCP2515 cannot
// share a bus at all: the CAN setup reserves its lines for it alone.
void resolve_spi_buses(BoardConfig& cfg, std::vector<ConfigIssue>& issues, const size_t fd_rows[2],
                       size_t mcp2515_row) {
  static const comm_interface fd_iface[2] = {comm_interface::CanFdAddonMcp2518, comm_interface::CanFdAddonMcp2518_2};
  auto reject = [&](McpPorts& m, size_t row, comm_interface iface, const std::string& text) {
    issues.push_back({ConfigIssueLevel::Error, m.name, text});
    cfg.rows[row].status = PortStatus::Invalid;
    m = McpPorts();
    drop_interface(cfg, iface);
  };

  McpPorts* fd = cfg.mcp2518fd;
  if (fd[0].enabled && fd[1].enabled && fd[0].bus == fd[1].bus) {
    bool lines0 = fd[0].sck != GPIO_NUM_NC;
    bool lines1 = fd[1].sck != GPIO_NUM_NC;
    if (lines0 && lines1) {
      reject(fd[1], fd_rows[1], fd_iface[1],
             std::string("shares spi_bus ") + spi_bus_name(fd[1].bus) + " with " + fd[0].name +
                 ", which already lists sck, sdi and sdo; leave them out here");
    } else if (lines0 != lines1) {
      int from = lines0 ? 0 : 1;
      int to = 1 - from;
      fd[to].sck = fd[from].sck;
      fd[to].sdi = fd[from].sdi;
      fd[to].sdo = fd[from].sdo;
      cfg.rows[fd_rows[to]].pins += " (sck, sdi and sdo shared with " + fd[from].name + ")";
    }
  }
  for (int i = 0; i < 2; i++) {
    if (fd[i].enabled && fd[i].sck == GPIO_NUM_NC) {
      reject(fd[i], fd_rows[i], fd_iface[i],
             std::string("sck, sdi and sdo are required, unless the other mcp2518fd interface on spi_bus ") +
                 spi_bus_name(fd[i].bus) + " lists them");
    }
  }

  McpPorts& mcp = cfg.mcp2515;
  for (int i = 0; i < 2 && mcp.enabled; i++) {
    if (fd[i].enabled && fd[i].bus == mcp.bus) {
      reject(mcp, mcp2515_row, comm_interface::CanAddonMcp2515,
             std::string("spi_bus ") + spi_bus_name(mcp.bus) + " is used by " + fd[i].name +
                 "; an MCP2515 needs a bus of its own");
    }
  }
}

// The sdcard port, as read, until its bus is settled.
struct SdPort {
  size_t row = 0;
  std::string name;
  std::string bus;  // as the file gives it, "" to pick a free one
};

// Gives the SD card an SPI bus of its own once the CAN controllers have theirs.
// The SD library and the CAN controllers' SPI driver both take a bus's
// peripheral over entirely, so the card cannot share one with them. With no
// spi_bus in the file, it gets whichever bus they leave free.
void resolve_sd_bus(BoardConfig& cfg, std::vector<ConfigIssue>& issues, const SdPort& sd) {
  if (cfg.sd_cs == GPIO_NUM_NC) {
    return;
  }
  const McpPorts* controllers[] = {&cfg.mcp2515, &cfg.mcp2518fd[0], &cfg.mcp2518fd[1]};
  auto user_of = [&](uint8_t bus) -> const McpPorts* {
    for (const McpPorts* m : controllers) {
      if (m->enabled && m->bus == bus) {
        return m;
      }
    }
    return nullptr;
  };
  auto reject = [&](const std::string& text) {
    issues.push_back({ConfigIssueLevel::Error, sd.name, text});
    cfg.rows[sd.row].status = PortStatus::Invalid;
    cfg.sd_miso = cfg.sd_mosi = cfg.sd_sclk = cfg.sd_cs = GPIO_NUM_NC;
  };

  if (!sd.bus.empty()) {
    uint8_t bus = sd.bus == "hspi" ? HSPI : FSPI;
    if (const McpPorts* m = user_of(bus)) {
      reject("spi_bus " + sd.bus + " is used by " + m->name + "; the SD card needs a bus of its own");
      return;
    }
    cfg.sd_bus = bus;
    return;
  }
  for (uint8_t bus : {FSPI, HSPI}) {
    if (user_of(bus) == nullptr) {
      cfg.sd_bus = bus;
      cfg.rows[sd.row].pins += std::string(" (on ") + spi_bus_name(bus) + ")";
      return;
    }
  }
  reject(std::string("no SPI bus is left for the SD card: fspi is used by ") + user_of(FSPI)->name + " and hspi by " +
         user_of(HSPI)->name);
}

// An I2C device port that leaves its gpio out, to sit on the shared i2c port.
struct I2cUser {
  size_t row;
  std::string name;
  gpio_num_t* sda;
  gpio_num_t* scl;
};

// Puts the I2C devices that named no pins of their own on the shared bus, once
// every port has been read, so the i2c port may come anywhere in the file.
void resolve_i2c_bus(BoardConfig& cfg, std::vector<ConfigIssue>& issues, const std::vector<I2cUser>& users,
                     const std::string& bus_name) {
  for (const auto& user : users) {
    if (cfg.i2c_sda == GPIO_NUM_NC) {
      issues.push_back({ConfigIssueLevel::Error, user.name,
                        "names no sda and scl of its own, and no enabled i2c port is there to share"});
      cfg.rows[user.row].status = PortStatus::Invalid;
      continue;
    }
    *user.sda = cfg.i2c_sda;
    *user.scl = cfg.i2c_scl;
    cfg.rows[user.row].pins = "on " + bus_name;
  }
}

// ── Parsing ──────────────────────────────────────────────────────────────────

// Fills out, which may be nullptr when we only want the findings. Returns false
// when the document cannot be used at all, as opposed to individual ports being
// rejected.
bool parse_document(const char* json, size_t length, BoardConfig* out, std::vector<ConfigIssue>& issues) {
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
  if (strcmp(mcu, "esp32s3") != 0) {
    issues.push_back(
        {ConfigIssueLevel::Error, "", std::string("board.mcu is \"") + mcu + "\", this firmware runs on esp32s3"});
    return false;
  }

  JsonArrayConst ports = doc["ports"];
  if (ports.isNull() || ports.size() == 0) {
    issues.push_back({ConfigIssueLevel::Error, "", "No ports defined"});
    return false;
  }

  BoardConfig scratch;
  BoardConfig& cfg = (out != nullptr) ? *out : scratch;
  cfg = BoardConfig();
  cfg.name = doc["board"]["name"] | "Unnamed board";
  cfg.revision = doc["board"]["revision"] | "";
  cfg.notes = doc["board"]["notes"] | "";

  Validator v(issues, doc["strict"] | false);
  std::map<std::string, int> enabled_count;
  size_t fd_rows[2] = {0, 0};
  size_t mcp2515_row = 0;
  SdPort sd;
  std::vector<I2cUser> i2c_users;
  std::string i2c_name;

  auto add_interface = [&cfg](comm_interface iface, const char* name, const char* type) {
    cfg.interfaces.push_back(iface);
    cfg.interface_names.push_back(sanitize_label(name, type));
    cfg.rows.back().has_interface = true;
    cfg.rows.back().interface = iface;
  };

  for (JsonObjectConst port : ports) {
    const char* type = port["type"] | "";
    const char* name = port["name"] | type;
    bool enabled = port["enabled"] | false;
    JsonObjectConst gpio = port["gpio"];

    cfg.rows.push_back({type, name, describe_gpio(gpio), PortStatus::Inactive});

    if (!enabled) {
      continue;  // described but not claimed, so its pins are free for others
    }

    // Two enabled ports of the same type would both want the same HAL slot.
    std::string key = type;
    if (strcmp(type, "mcp2518fd") == 0) {
      key += std::to_string(port["interface"] | 1);
    }
    if (++enabled_count[key] > 1) {
      issues.push_back({ConfigIssueLevel::Error, name,
                        std::string("A second \"") + type + "\" port is already enabled; only one may be"});
      cfg.rows.back().status = PortStatus::Invalid;
      continue;
    }

    v.begin_port(type);

    // The dispatch below leaves every rejected port through a bare return, so
    // whether it was applied is the lambda's result rather than something each
    // branch has to remember to record.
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
        gpio_num_t sda = v.take(name, "sda", pin_of(gpio, "sda"), PinRole::Bus);
        gpio_num_t scl = v.take(name, "scl", pin_of(gpio, "scl"), PinRole::Bus);
        if (!v.port_failed() && (sda == GPIO_NUM_NC || scl == GPIO_NUM_NC)) {
          v.error(name, "sda and scl are required");
        }
        if (v.port_failed())
          return false;
        cfg.i2c_sda = sda;
        cfg.i2c_scl = scl;
        i2c_name = name;

      } else if (strcmp(type, "display_ssd1306") == 0) {
        cfg.display_rotate_180 = port["rotate_180"] | false;
        if (gpio.isNull()) {
          i2c_users.push_back({cfg.rows.size() - 1, name, &cfg.display_sda, &cfg.display_scl});
          return true;
        }
        gpio_num_t sda = v.take(name, "sda", pin_of(gpio, "sda"), PinRole::Bus);
        gpio_num_t scl = v.take(name, "scl", pin_of(gpio, "scl"), PinRole::Bus);
        if (v.port_failed())
          return false;
        cfg.display_sda = sda;
        cfg.display_scl = scl;

      } else if (strcmp(type, "precharge_dac") == 0) {
        int address = port["address"] | 0x61;
        if (address < 0x08 || address > 0x77) {
          v.error(name, "address must be a 7-bit I2C address, 8-119 (0x08-0x77)");
        }
        if (gpio.isNull()) {
          if (v.port_failed())
            return false;
          i2c_users.push_back({cfg.rows.size() - 1, name, &cfg.precharge_dac_sda, &cfg.precharge_dac_scl});
        } else {
          gpio_num_t sda = v.take(name, "sda", pin_of(gpio, "sda"), PinRole::Bus);
          gpio_num_t scl = v.take(name, "scl", pin_of(gpio, "scl"), PinRole::Bus);
          if (!v.port_failed() && (sda == GPIO_NUM_NC || scl == GPIO_NUM_NC)) {
            v.error(name, "sda and scl go together; leave both out to sit on the i2c port");
          }
          if (v.port_failed())
            return false;
          cfg.precharge_dac_sda = sda;
          cfg.precharge_dac_scl = scl;
        }
        cfg.precharge_dac_address = address;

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

      } else if (strcmp(type, "contactor_second_battery") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.second_battery = pin;
        read_active_low(cfg, port["active_low"], name, {{"pin", pin}}, issues);

      } else if (strcmp(type, "contactor_third_battery") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.third_battery = pin;
        read_active_low(cfg, port["active_low"], name, {{"pin", pin}}, issues);

      } else if (strcmp(type, "bms_power") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Output);
        bool hold = port["reset_hold"] | false;
        if (hold && pin != GPIO_NUM_NC && !pin_is_rtc(pin)) {
          // The port stays usable, the latch does not: RTC hold only reaches GPIO0-21.
          // Reported as a warning for that reason - failing the whole port here would
          // take BMS power away over a feature the board can simply do without.
          issues.push_back({ConfigIssueLevel::Warning, name,
                            "reset_hold needs an RTC-capable pin (GPIO0-21), so the latch is dropped"});
          hold = false;
        }
        if (v.port_failed())
          return false;
        cfg.bms_power = pin;
        read_active_low(cfg, port["active_low"], name, {{"pin", pin}}, issues);
        cfg.bms_power_always_on = port["always_on"] | false;
        cfg.bms_power_reset_hold = hold;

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
        if (v.port_failed())
          return false;
        cfg.sma_enable = pin;
        cfg.sma_led = led;
        cfg.sma_enable_pull = pull_mode(port, "none", name, issues);
        cfg.sma_enable_active_low = port["active_low"] | false;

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

      } else if (strcmp(type, "mcp2515") == 0) {
        McpPorts m;
        m.sck = v.take(name, "sck", pin_of(gpio, "sck"), PinRole::Bus);
        m.sdi = v.take(name, "mosi", pin_of(gpio, "mosi"), PinRole::Bus);
        m.sdo = v.take(name, "miso", pin_of(gpio, "miso"), PinRole::Input);
        m.cs = v.take(name, "cs", pin_of(gpio, "cs"), PinRole::Output);
        m.intr = v.take(name, "int", pin_of(gpio, "int"), PinRole::Input);
        m.rst = v.take(name, "rst", pin_of(gpio, "rst"), PinRole::Output);
        if (v.port_failed())
          return false;
        if (m.sck == GPIO_NUM_NC || m.sdi == GPIO_NUM_NC || m.sdo == GPIO_NUM_NC || m.cs == GPIO_NUM_NC) {
          issues.push_back({ConfigIssueLevel::Error, name, "sck, mosi, miso and cs are required"});
          return false;
        }
        m.enabled = true;
        m.name = name;
        m.bus = (strcmp(port["spi_bus"] | "hspi", "fspi") == 0) ? FSPI : HSPI;
        m.freq = port["freq_hz"] | 0;
        cfg.mcp2515 = m;
        mcp2515_row = cfg.rows.size() - 1;
        add_interface(comm_interface::CanAddonMcp2515, name, type);

      } else if (strcmp(type, "mcp2518fd") == 0) {
        int index = (port["interface"] | 1) - 1;
        if (index < 0 || index > 1) {
          issues.push_back({ConfigIssueLevel::Error, name, "interface must be 1 or 2"});
          return false;
        }
        McpPorts m;
        int listed = (pin_of(gpio, "sck") >= 0) + (pin_of(gpio, "sdi") >= 0) + (pin_of(gpio, "sdo") >= 0);
        if (listed != 0 && listed != 3) {
          v.error(name, "sck, sdi and sdo go together; leave all three out to share the other interface's bus");
        }
        m.sck = v.take(name, "sck", pin_of(gpio, "sck"), PinRole::Bus);
        m.sdi = v.take(name, "sdi", pin_of(gpio, "sdi"), PinRole::Bus);
        m.sdo = v.take(name, "sdo", pin_of(gpio, "sdo"), PinRole::Input);
        m.cs = v.take(name, "cs", pin_of(gpio, "cs"), PinRole::Output);
        m.intr = v.take(name, "int", pin_of(gpio, "int"), PinRole::Input);
        if (v.port_failed())
          return false;
        if (m.cs == GPIO_NUM_NC || m.intr == GPIO_NUM_NC) {
          issues.push_back({ConfigIssueLevel::Error, name, "cs and int are required"});
          return false;
        }
        m.enabled = true;
        m.name = name;
        m.bus = (strcmp(port["spi_bus"] | "fspi", "hspi") == 0) ? HSPI : FSPI;
        m.freq = port["freq_hz"] | 0;
        m.clkodiv = port["clkodiv"] | 0b11;
        cfg.mcp2518fd[index] = m;
        fd_rows[index] = cfg.rows.size() - 1;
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
        if (v.port_failed())
          return false;
        cfg.equipment_stop = pin;
        cfg.equipment_stop_pull = pull_mode(port, "none", name, issues);

      } else if (strcmp(type, "longpress_reset") == 0) {
        gpio_num_t pin = v.take(name, "pin", pin_of(gpio, "pin"), PinRole::Input);
        if (v.port_failed())
          return false;
        cfg.ap_button = pin;
        cfg.ap_button_pull = pull_mode(port, "up", name, issues);

      } else if (strcmp(type, "battery_wakeup") == 0) {
        gpio_num_t w1 = v.take(name, "wup1", pin_of(gpio, "wup1"), PinRole::Output);
        gpio_num_t w2 = v.take(name, "wup2", pin_of(gpio, "wup2"), PinRole::Output);
        if (v.port_failed())
          return false;
        cfg.wup1 = w1;
        cfg.wup2 = w2;

      } else if (strcmp(type, "chademo") == 0) {
        gpio_num_t p2 = v.take(name, "pin2", pin_of(gpio, "pin2"), PinRole::Input);
        gpio_num_t p4 = v.take(name, "pin4", pin_of(gpio, "pin4"), PinRole::Input);
        gpio_num_t p7 = v.take(name, "pin7", pin_of(gpio, "pin7"), PinRole::Output);
        gpio_num_t p10 = v.take(name, "pin10", pin_of(gpio, "pin10"), PinRole::Output);
        gpio_num_t lock = v.take(name, "lock", pin_of(gpio, "lock"), PinRole::Output);
        gpio_num_t ct = v.take(name, "ct", pin_of(gpio, "ct"), PinRole::Input);
        if (ct != GPIO_NUM_NC && !pin_is_adc1(ct)) {
          v.error(name, "ct must be on ADC1 (GPIO1-10); ADC2 is unusable while Wi-Fi is up");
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
          v.error(name, "pin must be on ADC1 (GPIO1-10); ADC2 is unusable while Wi-Fi is up");
        }
        if (v.port_failed())
          return false;
        cfg.current_sensor_adc = pin;

      } else if (strcmp(type, "sdcard") == 0) {
        gpio_num_t miso = v.take(name, "miso", pin_of(gpio, "miso"), PinRole::Input);
        gpio_num_t mosi = v.take(name, "mosi", pin_of(gpio, "mosi"), PinRole::Bus);
        gpio_num_t sclk = v.take(name, "sclk", pin_of(gpio, "sclk"), PinRole::Bus);
        gpio_num_t cs = v.take(name, "cs", pin_of(gpio, "cs"), PinRole::Output);
        if (!v.port_failed() &&
            (miso == GPIO_NUM_NC || mosi == GPIO_NUM_NC || sclk == GPIO_NUM_NC || cs == GPIO_NUM_NC)) {
          v.error(name, "miso, mosi, sclk and cs are required");
        }
        if (v.port_failed())
          return false;
        cfg.sd_miso = miso;
        cfg.sd_mosi = mosi;
        cfg.sd_sclk = sclk;
        cfg.sd_cs = cs;
        sd.row = cfg.rows.size() - 1;
        sd.name = name;
        sd.bus = port["spi_bus"] | "";

      } else {
        issues.push_back({ConfigIssueLevel::Warning, name, std::string("Unknown port type \"") + type + "\", ignored"});
        return false;
      }
      return true;
    }();

    cfg.rows.back().status = applied ? PortStatus::Active : PortStatus::Invalid;
  }

  resolve_spi_buses(cfg, issues, fd_rows, mcp2515_row);
  resolve_sd_bus(cfg, issues, sd);
  resolve_i2c_bus(cfg, issues, i2c_users, i2c_name);
  cfg.gpio0_claimed = v.claimed(0);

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
  if (!parse_document(json, length, nullptr, issues)) {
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
  board_config = BoardConfig();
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
  // milliseconds where SPIFFS scans the whole 3.4 MB, and it survives a power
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
  bool usable = parse_document(buffer.get(), length, &board_config, issues);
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

  logging.printf("Board config: loaded \"%s\"\n", board_config.name.c_str());
  for (const auto& issue : board_config.issues) {
    logging.printf("  %s: %s %s\n", issue.level == ConfigIssueLevel::Error ? "ERROR" : "warning", issue.port.c_str(),
                   issue.text.c_str());
  }
}

#endif  // HW_UNIFIED_S3
