#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#ifdef HW_UNIFIED

#include <Arduino.h>
#include <SPI.h>
#include <soc/gpio_num.h>
#include <cstdint>
#include <string>
#include <vector>
#include "../utils/types.h"
#include "io_expander.h"

// Paths on the filesystem partition. The active file is board.json; the two
// others exist so that neither a bad upload nor a firmware upgrade that
// tightens validation can destroy a configuration the user cannot get back.
#define BOARD_CONFIG_PATH "/board.json"
#define BOARD_CONFIG_BACKUP_PATH "/board.json.bak"
#define BOARD_CONFIG_INVALID_PATH "/board.invalid.json"

// Largest configuration we will accept. The four shipped files are 3-5 kB; the
// cap is here so a bad upload cannot exhaust the heap during parsing.
#define BOARD_CONFIG_MAX_BYTES 16384

// How bad a validation finding is.
enum class ConfigIssueLevel : uint8_t {
  Warning,  // logged, port still enabled
  Error,    // port not enabled; the rest of the file still loads
};

// What became of a port the file described.
enum class PortStatus : uint8_t {
  Inactive,  // present in the file but not enabled, so its pins stay free
  Active,    // enabled and applied
  Invalid,   // enabled but rejected, so nothing was applied
};

const char* name_for_port_status(PortStatus status);

// Every port type this firmware understands, in the order the port reference in
// the wiki describes them. The hardware page lists the ones a file does not
// mention as not configured.
const std::vector<const char*>& known_port_types();

// One row of the hardware page: every port the file describes, in file order,
// whatever became of it. Built while parsing so the page is a faithful view of
// the file rather than a hand-written list that can miss a port type.
struct PortRow {
  std::string type;
  std::string name;
  std::string pins;
  PortStatus status;
  // Set for ports that provide an interface the settings can pick, so the page
  // can say which components run on them.
  bool has_interface = false;
  comm_interface interface = comm_interface::Modbus;
  bool on_usb_pins = false;  // one of its pins is IO19 or IO20 of the ESP32-S3
};

struct ConfigIssue {
  ConfigIssueLevel level;
  std::string port;  // port name from the file, or "" for file-level findings
  std::string text;
};

// The chip's two spare SPI controllers, by the names Arduino has for them, which
// are also the ones an spi port's spi_bus takes.
struct SpiController {
  uint8_t bus;
  const char* name;
};
#ifdef CONFIG_IDF_TARGET_ESP32
inline constexpr SpiController SPI_CONTROLLERS[2] = {{HSPI, "hspi"}, {VSPI, "vspi"}};
#else
inline constexpr SpiController SPI_CONTROLLERS[2] = {{FSPI, "fspi"}, {HSPI, "hspi"}};
#endif

// An SPI bus from an spi port: the lines every device on it shares.
struct SpiBus {
  bool enabled = false;
  std::string name;
  gpio_num_t sck = GPIO_NUM_NC;
  gpio_num_t mosi = GPIO_NUM_NC;
  gpio_num_t miso = GPIO_NUM_NC;
};

// One SPI CAN controller as described by the file.
struct McpPorts {
  bool enabled = false;
  std::string name;
  uint8_t bus = 0;
  uint32_t freq = 0;  // 0 means unknown/autodetect
  int clkodiv = 0b11;
  gpio_num_t sck = GPIO_NUM_NC;  // sck, sdi and sdo are the bus's lines, from its spi port
  gpio_num_t sdi = GPIO_NUM_NC;  // MOSI
  gpio_num_t sdo = GPIO_NUM_NC;  // MISO
  gpio_num_t cs = GPIO_NUM_NC;
  gpio_num_t intr = GPIO_NUM_NC;
  gpio_num_t rst = GPIO_NUM_NC;  // MCP2515 only
};

// One alarm output of the power supply, read on an input pin as asserted or not.
struct PsuInput {
  gpio_num_t pin = GPIO_NUM_NC;
  uint8_t pull = INPUT_PULLUP;  // pinMode() for the input
  bool active_low = true;       // asserted while the pin reads LOW
};

// The whole board, flattened out of the JSON so that nothing downstream has to
// know the file format. Every pin defaults to GPIO_NUM_NC, which is what the
// HAL base class returns for an absent peripheral, so an empty config behaves
// like a board with no peripherals at all rather than like a misconfigured one.
struct BoardConfig {
  bool valid = false;
  std::string name;
  std::string pin_layout;  // which wiring of the board the file describes, optional
  std::string revision;
  std::string notes;

  // The name as the hardware page and the boot log show it, with the pin layout
  // after it, so two files for the same board can be told apart.
  std::string title() const { return pin_layout.empty() ? name : name + " - " + pin_layout; }

  // Status LED
  gpio_num_t led = GPIO_NUM_NC;
  uint8_t led_count = 1;
  uint8_t led_max_brightness = 40;
  bool led_grb = false;  // red and green swapped, as on the WS2812D-F5

  // GPIO expanders. Their pins are numbered by their place in this list, see io_pins.h.
  std::vector<IoExpanderConfig> expanders;

  // I2C display
  gpio_num_t display_sda = GPIO_NUM_NC;
  gpio_num_t display_scl = GPIO_NUM_NC;
  uint8_t display_address = 0;       // 0 to look at 0x3C, then 0x3D
  uint32_t display_i2c_hz = 400000;  // its bus's SCL clock
  bool display_rotate_180 = false;   // panel mounted upside down

  // SD card, on an SPI bus no CAN controller uses
  uint8_t sd_bus = 0;
  gpio_num_t sd_miso = GPIO_NUM_NC;
  gpio_num_t sd_mosi = GPIO_NUM_NC;
  gpio_num_t sd_sclk = GPIO_NUM_NC;
  gpio_num_t sd_cs = GPIO_NUM_NC;

  // MCP4725 that sets the Chargebyte CCS precharge voltage
  gpio_num_t precharge_dac_sda = GPIO_NUM_NC;
  gpio_num_t precharge_dac_scl = GPIO_NUM_NC;
  uint8_t precharge_dac_address = 0x61;
  uint32_t precharge_dac_i2c_hz = 400000;  // its bus's SCL clock

  // Contactors
  gpio_num_t positive = GPIO_NUM_NC;
  gpio_num_t negative = GPIO_NUM_NC;
  gpio_num_t precharge = GPIO_NUM_NC;
  gpio_num_t second_battery = GPIO_NUM_NC;
  gpio_num_t third_battery = GPIO_NUM_NC;

  // BMS power
  gpio_num_t bms_power = GPIO_NUM_NC;
  bool bms_power_always_on = false;
  bool bms_power_reset_hold = false;

  // Automatic precharge
  gpio_num_t hia4v1 = GPIO_NUM_NC;
  gpio_num_t inverter_disconnect = GPIO_NUM_NC;

  // SMA inverter contactor enable
  gpio_num_t sma_enable = GPIO_NUM_NC;
  gpio_num_t sma_led = GPIO_NUM_NC;
  uint8_t sma_enable_pull = INPUT;  // pinMode() for the input
  bool sma_enable_active_low = false;

  // The inverter's off grid signal, usually its 12 or 24 V backup output through an optocoupler.
  // Off grid while the input reads high, or low with active_low.
  gpio_num_t inverter_off_grid = GPIO_NUM_NC;
  uint8_t inverter_off_grid_pull = INPUT_PULLDOWN;  // pinMode() for the input
  bool inverter_off_grid_active_low = false;
  uint16_t inverter_off_grid_return_delay_s = 0;  // How long on grid has to hold, when longer than a second

  // Native CAN
  gpio_num_t can_tx = GPIO_NUM_NC;
  gpio_num_t can_rx = GPIO_NUM_NC;
  gpio_num_t can_se = GPIO_NUM_NC;

  // SPI CAN controllers: one MCP2515 and two MCP2518FD interfaces
  // SPI buses in the order of SPI_CONTROLLERS, and the CAN controllers on them. A
  // CAN controller's sck, sdi and sdo are its bus's lines.
  SpiBus spi_buses[2];
  McpPorts mcp2515;
  McpPorts mcp2518fd[2];

  // RS485
  gpio_num_t rs485_tx = GPIO_NUM_NC;
  gpio_num_t rs485_rx = GPIO_NUM_NC;
  gpio_num_t rs485_de = GPIO_NUM_NC;
  gpio_num_t rs485_en = GPIO_NUM_NC;
  gpio_num_t rs485_se = GPIO_NUM_NC;
  gpio_num_t pin_5v_en = GPIO_NUM_NC;
  bool rs485_de_active_high = true;

  // Discrete I/O
  gpio_num_t equipment_stop = GPIO_NUM_NC;
  uint8_t equipment_stop_pull = INPUT;    // pinMode(); the other boards fit an external pull-down
  bool equipment_stop_active_low = true;  // LOW means stop, as on the other boards
  gpio_num_t ap_button = GPIO_NUM_NC;
  uint8_t ap_button_pull = INPUT_PULLUP;  // also what the GPIO0 fallback gets
  bool gpio0_claimed = false;             // an enabled port uses GPIO0, so it is not free for the AP button fallback
  bool usb_pins_claimed = false;          // an active port uses the S3's IO19 or IO20, so the board runs without USB
  gpio_num_t wup1 = GPIO_NUM_NC;
  gpio_num_t wup2 = GPIO_NUM_NC;

  // CHAdeMO
  gpio_num_t chademo_2 = GPIO_NUM_NC;
  gpio_num_t chademo_4 = GPIO_NUM_NC;
  gpio_num_t chademo_7 = GPIO_NUM_NC;
  gpio_num_t chademo_10 = GPIO_NUM_NC;
  gpio_num_t chademo_lock = GPIO_NUM_NC;
  gpio_num_t chademo_ct = GPIO_NUM_NC;

  // Analog current sensor (the QNHCK2-16 Hall clamp), on an ADC1 pin
  gpio_num_t current_sensor_adc = GPIO_NUM_NC;

  // Alarm outputs of a power supply with a backup battery, such as the Mean Well DRC-40A's
  // AC OK and Bat. Low. Both default to an output that pulls the input low while it signals.
  PsuInput psu_ac_ok;    // asserted while AC mains is present
  PsuInput psu_bat_low;  // asserted while the backup battery is low

  // Interfaces the file configured, with the name each port gave itself, so the
  // settings dropdowns read the way the file does rather than in generic terms.
  std::vector<comm_interface> interfaces;
  std::vector<std::string> interface_names;
  std::vector<ConfigIssue> issues;
  std::vector<PortRow> rows;

  // The configured name of an interface, or "" when the file did not configure
  // it. The settings page drops an interface whose name is empty, which is how
  // a bus with no pins behind it stays out of the dropdowns.
  const char* name_for_interface(comm_interface iface) const;

  // Outputs whose hardware is active low, one bit per GPIO; those on an expander are marked there instead.
  // OUTPUT_LEVEL() in pin_levels.h flips the level the firmware drives on these.
  uint64_t active_low_pins = 0;

  void set_active_low(gpio_num_t pin) {
    if (io_on_expander(pin)) {
      mark_on_expander(pin, &IoExpanderConfig::active_low);
    } else if (pin != GPIO_NUM_NC) {
      active_low_pins |= 1ULL << pin;
    }
  }

  // Marks a pin in one of its expander's masks. Does nothing for a pin of the ESP32.
  void mark_on_expander(gpio_num_t pin, uint16_t IoExpanderConfig::* mask) {
    if (io_on_expander(pin)) {
      expanders[expander_of(pin)].*mask |= 1 << expander_bit(pin);
    }
  }

  uint8_t output_level(int pin, uint8_t level) const {
    bool inverted = false;
    if (io_on_expander(pin)) {
      const size_t index = expander_of(pin);  // Out of range once a factory reset has cleared the config
      inverted = index < expanders.size() && ((expanders[index].active_low >> expander_bit(pin)) & 1);
    } else {
      inverted = pin >= 0 && pin < 64 && ((active_low_pins >> pin) & 1);
    }
    return inverted ? !level : level;
  }

  // Whether the file enables the port a setting or an integration needs. A port's
  // pins are only filled in once it is enabled and valid. The settings page leaves
  // out what the file does not provide, and a value saved for it is ignored.
  bool has_status_led() const { return led != GPIO_NUM_NC; }
  bool has_contactors() const { return positive != GPIO_NUM_NC; }
  bool has_second_battery_contactors() const { return second_battery != GPIO_NUM_NC; }
  bool has_third_battery_contactors() const { return third_battery != GPIO_NUM_NC; }
  bool has_bms_power() const { return bms_power != GPIO_NUM_NC; }
  bool has_precharge_control() const { return hia4v1 != GPIO_NUM_NC; }
  bool has_sma_enable() const { return sma_enable != GPIO_NUM_NC; }
  bool has_inverter_off_grid() const { return inverter_off_grid != GPIO_NUM_NC; }
  bool has_equipment_stop() const { return equipment_stop != GPIO_NUM_NC; }
  bool has_battery_wakeup() const { return wup1 != GPIO_NUM_NC; }
  bool has_chademo() const { return chademo_2 != GPIO_NUM_NC; }
  bool has_sd_card() const { return sd_cs != GPIO_NUM_NC; }
  bool has_psu_ac_ok() const { return psu_ac_ok.pin != GPIO_NUM_NC; }
  bool has_psu_bat_low() const { return psu_bat_low.pin != GPIO_NUM_NC; }

  bool has_errors() const;
};

// The one instance. Always readable; valid is false until a file has loaded.
extern BoardConfig board_config;

// Mounts the filesystem, reads BOARD_CONFIG_PATH, parses and validates it. Safe
// to call when no file exists: board_config stays invalid and the firmware comes
// up in minimal mode. Call before init_hal().
void init_board_config();

// Validates a document held in RAM without touching the stored one. Used by the
// upload handler so a rejected file never reaches flash. issues is filled in
// either way; the return value is false when the document could not be used.
bool validate_board_config(const char* json, size_t length, std::vector<ConfigIssue>& issues);

// The configured interface a component's interface_name() describes: "CAN" is
// the native CAN port, "RS485 / Modbus" the RS485 port, and so on. False for a
// description with no port of this file behind it, such as a sensor on an ADC
// pin or a battery that brings its own interface.
bool interface_for_description(const char* description, comm_interface& out);

// Erases the stored configuration, including the backup and any rejected copy.
// Part of a factory reset: the configuration lives on the filesystem rather
// than in NVS, so clearing settings alone would leave the board configured.
void erase_board_config();

// Writes a document that validate_board_config() already accepted, keeping the
// previous one as BOARD_CONFIG_BACKUP_PATH. Returns false if flash rejected it,
// in which case the previous configuration is still the active one.
bool store_board_config(const char* json, size_t length);

#endif  // HW_UNIFIED
#endif  // _BOARD_CONFIG_H_
