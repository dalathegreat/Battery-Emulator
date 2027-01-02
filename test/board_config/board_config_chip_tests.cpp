#include <gtest/gtest.h>

#include <SPI.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

/* Host tests for what the board config parser of the Unified firmware knows about the chip it runs on. CMakeLists.txt
   builds this file once per chip, as an executable of its own, because the pin rules are picked at compile time. The
   parser is built right into it, to have its internals in reach. */
#include "../../Software/src/devboard/hal/board_config.cpp"

// Defined by the settings page and the logger, which are not part of this build
const char* getCANInterfaceName(CAN_Interface) {
  return "";
}
Logging logging;
ESPClass ESP;

// The parser only passes on how to make an expander's driver
ExpanderChip* create_mcp23017(const IoExpanderConfig&) {
  return nullptr;
}

namespace {

std::string read_file(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::stringstream text;
  text << file.rdbuf();
  return text.str();
}

// The board files in web_data/board-config that are for this chip, or for another one, by file name
std::map<std::string, std::string> shipped_files(bool for_this_chip) {
  std::map<std::string, std::string> files;
  for (const auto& entry : std::filesystem::directory_iterator(BOARD_CONFIG_DIR)) {
    const std::string name = entry.path().filename().string();
    if (entry.path().extension() != ".json" || name.find("schema") != std::string::npos) {
      continue;
    }
    const std::string text = read_file(entry.path());
    JsonDocument doc;
    deserializeJson(doc, text);
    if ((doc["board"]["mcu"] == CHIP_MCU) == for_this_chip) {
      files[name] = text;
    }
  }
  return files;
}

class BoardConfigChipTest : public ::testing::Test {
 protected:
  BoardConfig cfg;
  std::vector<ConfigIssue> issues;

  void SetUp() override { set_flash_mb(16); }  // as much as any of the shipped files is for
  static void set_flash_mb(size_t mb) { ESP.flash_chip_size = mb * 1024 * 1024; }

  bool parse_file(const std::string& json) {
    cfg = BoardConfig();
    issues.clear();
    return parse_document(json.c_str(), json.size(), cfg, issues);
  }

  void parse(const std::vector<std::string>& ports) {
    std::string json = R"({"config_version": 1, "board": {"name": "Test board", "mcu": ")" CHIP_MCU R"("}, "ports": [)";
    for (size_t i = 0; i < ports.size(); i++) {
      json += (i ? "," : "") + ports[i];
    }
    ASSERT_TRUE(parse_file(json + "]}")) << findings();
  }

  // An enabled port of the type, with these members besides
  static std::string port(const std::string& type, const std::string& members) {
    return R"({"type": ")" + type + R"(", "name": ")" + type + R"(", "enabled": true, )" + members + "}";
  }
  static std::string pin_port(const std::string& type, int pin, const std::string& members = "") {
    return port(type, members + R"("gpio": {"pin": )" + std::to_string(pin) + "}");
  }

  std::string findings() const {
    std::string text;
    for (const auto& issue : issues) {
      text += std::string(issue.level == ConfigIssueLevel::Error ? "Error: " : "Warning: ") + issue.port + ": " +
              issue.text + "\n";
    }
    return text;
  }

  bool reports(ConfigIssueLevel level, const std::string& text) const {
    return std::any_of(issues.begin(), issues.end(), [&](const ConfigIssue& issue) {
      return issue.level == level && issue.text.find(text) != std::string::npos;
    });
  }
  bool error(const std::string& text) const { return reports(ConfigIssueLevel::Error, text); }
  bool warning(const std::string& text) const { return reports(ConfigIssueLevel::Warning, text); }

  // What became of a file's only port
  PortStatus status() const { return cfg.rows.at(0).status; }

  // An expander with its reset pin on IO<reset_pin>, and a bms_power port to hold one of its pins across a reset
  void parse_expander_with_held_output(int sda, int scl, int interrupt_pin, int reset_pin) {
    parse({port("i2c", R"("id": "i2c_1", "gpio": {"sda": )" + std::to_string(sda) + R"(, "scl": )" +
                           std::to_string(scl) + "}"),
           port("mcp23017", R"("id": "x", "bus": "i2c_1", "address": "0x20", "gpio": {"interrupt_pin": )" +
                                std::to_string(interrupt_pin) + R"(, "reset_pin": )" + std::to_string(reset_pin) + "}"),
           port("bms_power", R"("reset_hold": true, "mcp23017_io": {"mcp23017_id": "x", "pin": "B5"})")});
  }
};

TEST_F(BoardConfigChipTest, ShippedFilesLoadWithoutErrors) {
  const auto files = shipped_files(true);
  ASSERT_FALSE(files.empty());
  for (const auto& [name, text] : files) {
    ASSERT_TRUE(parse_file(text)) << name << "\n" << findings();
    EXPECT_FALSE(std::any_of(issues.begin(), issues.end(),
                             [](const ConfigIssue& issue) { return issue.level == ConfigIssueLevel::Error; }))
        << name << "\n"
        << findings();
    for (const auto& row : cfg.rows) {
      EXPECT_NE(row.status, PortStatus::Invalid) << name << ": " << row.name;
    }
  }
}

TEST_F(BoardConfigChipTest, RefusesTheFilesOfAnotherChip) {
  const auto files = shipped_files(false);
  ASSERT_FALSE(files.empty());
  for (const auto& [name, text] : files) {
    EXPECT_FALSE(parse_file(text)) << name;
    EXPECT_TRUE(error("this firmware runs on " CHIP_MCU)) << name << "\n" << findings();
  }
}

TEST_F(BoardConfigChipTest, RefusesAFileForMoreFlashThanTheBoardHas) {
  auto file = [](const std::string& flash) {
    return R"({"config_version": 1, "board": {"name": "Test board", "mcu": ")" CHIP_MCU R"(")" + flash +
           R"(}, "ports": [)" + pin_port("statusled", 4) + "]}";
  };
  set_flash_mb(8);
  for (const char* flash : {"", R"(, "flash_mb": 4)", R"(, "flash_mb": 8)"}) {
    EXPECT_TRUE(parse_file(file(flash))) << flash << "\n" << findings();
    EXPECT_EQ(findings(), "") << flash;
  }
  EXPECT_FALSE(parse_file(file(R"(, "flash_mb": 16)")));
  EXPECT_TRUE(error("board.flash_mb is 16, this board has 8 MB of flash")) << findings();
  EXPECT_FALSE(cfg.valid);

  set_flash_mb(0);  // the size could not be told
  EXPECT_TRUE(parse_file(file(R"(, "flash_mb": 16)"))) << findings();
}

#ifdef CONFIG_IDF_TARGET_ESP32

TEST_F(BoardConfigChipTest, PinsThatDoNotExist) {
  for (int pin : {20, 24, 28, 29, 30, 31, 40, 48}) {
    parse({pin_port("statusled", pin)});
    EXPECT_TRUE(error("does not exist on the ESP32")) << pin << "\n" << findings();
    EXPECT_EQ(status(), PortStatus::Invalid) << pin;
  }
}

TEST_F(BoardConfigChipTest, FlashPins) {
  for (int pin = 6; pin <= 11; pin++) {
    parse({pin_port("statusled", pin)});
    EXPECT_TRUE(error("is wired to the SPI flash")) << pin << "\n" << findings();
  }
}

TEST_F(BoardConfigChipTest, TheOtherPinsDriveAnLedWithoutAFinding) {
  for (int pin : {0, 2, 4, 5, 13, 14, 15, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33}) {
    parse({pin_port("statusled", pin)});
    EXPECT_EQ(findings(), "") << pin;
    EXPECT_EQ(status(), PortStatus::Active) << pin;
  }
}

TEST_F(BoardConfigChipTest, PsramPinsOfTheWroverModulesOnlyWarn) {
  const std::string text =
      " is wired to the PSRAM on ESP32-WROVER series modules and cannot be used for anything else there\n";
  parse({port("rs485", R"("gpio": {"tx": 17, "rx": 36, "de_re": 16})")});
  EXPECT_EQ(findings(), "Warning: rs485: tx: IO17" + text + "Warning: rs485: de_re: IO16" + text);
  EXPECT_EQ(status(), PortStatus::Active);
  EXPECT_EQ(cfg.rs485_tx, GPIO_NUM_17);
  EXPECT_EQ(cfg.rs485_de, GPIO_NUM_16);
}

TEST_F(BoardConfigChipTest, InputOnlyPinsCannotBeDriven) {
  for (int pin = 34; pin <= 39; pin++) {
    parse({pin_port("statusled", pin)});
    EXPECT_TRUE(error("can only be an input on the ESP32")) << pin << "\n" << findings();
  }

  const std::string bad[] = {
      port("nativecan", R"("gpio": {"tx": 34, "rx": 26})"),
      port("rs485", R"("gpio": {"tx": 34, "rx": 21})"),
      port("rs485", R"("gpio": {"tx": 22, "rx": 21, "de_re": 34})"),
      port("spi", R"("id": "spi_1", "gpio": {"sck": 34, "mosi": 5, "miso": 35})"),
      port("spi", R"("id": "spi_1", "gpio": {"sck": 17, "mosi": 34, "miso": 35})"),
      port("i2c", R"("id": "i2c_1", "gpio": {"sda": 34, "scl": 22})"),
      port("sma_enable", R"("gpio": {"pin": 36, "led": 34})"),
  };
  for (const auto& json : bad) {
    parse({json});
    EXPECT_TRUE(error("IO34 can only be an input on the ESP32")) << json << "\n" << findings();
    EXPECT_EQ(status(), PortStatus::Invalid) << json;
  }
}

TEST_F(BoardConfigChipTest, InputOnlyPinsReceive) {
  parse({port("nativecan", R"("gpio": {"tx": 32, "rx": 35})"),
         port("rs485", R"("gpio": {"tx": 22, "rx": 36, "de_re": 21})"),
         port("spi", R"("id": "spi_1", "gpio": {"sck": 18, "mosi": 23, "miso": 39})"),
         port("mcp2518fd", R"("bus": "spi_1", "gpio": {"cs": 5, "int": 34})")});
  EXPECT_EQ(findings(), "");
  EXPECT_EQ(cfg.mcp2518fd[0].sdo, GPIO_NUM_39);
  EXPECT_EQ(cfg.mcp2518fd[0].intr, GPIO_NUM_34);
}

TEST_F(BoardConfigChipTest, InputOnlyPinsHaveNoPullResistors) {
  // The default of these is a pull resistor
  for (const char* type : {"longpress_reset", "powersupply_ac_ok", "powersupply_bat_low", "inverter_off_grid"}) {
    parse({pin_port(type, 38)});
    EXPECT_TRUE(error("IO38 has no pull resistors")) << type << "\n" << findings();
    parse({pin_port(type, 38, R"("pull": "none", )")});
    EXPECT_EQ(findings(), "") << type;
    EXPECT_EQ(status(), PortStatus::Active) << type;
    parse({pin_port(type, 33)});
    EXPECT_EQ(findings(), "") << type;
  }
  // And the default of these is none
  for (const char* type : {"e_stop", "sma_enable"}) {
    parse({pin_port(type, 38)});
    EXPECT_EQ(findings(), "") << type;
    parse({pin_port(type, 38, R"("pull": "up", )")});
    EXPECT_TRUE(error("IO38 has no pull resistors")) << type << "\n" << findings();
  }
}

TEST_F(BoardConfigChipTest, StrappingPins) {
  // IO12 picks the voltage of the flash, whichever way the port uses it
  parse({pin_port("statusled", 12)});
  EXPECT_TRUE(warning("IO12 straps the flash voltage; anything pulling it high")) << findings();
  parse({pin_port("e_stop", 12)});
  EXPECT_TRUE(warning("IO12 straps the flash voltage; equipment driving it high")) << findings();

  // IO2 only matters for download mode, and an output is not driven yet when it is sampled
  parse({pin_port("e_stop", 2)});
  EXPECT_TRUE(warning("IO2 straps the boot mode")) << findings();
  EXPECT_EQ(status(), PortStatus::Active);
  parse({pin_port("bms_power", 2)});
  EXPECT_EQ(findings(), "");

  // IO5 and IO15 do no harm
  for (int pin : {5, 15}) {
    parse({pin_port("e_stop", pin)});
    EXPECT_EQ(findings(), "") << pin;
  }

  // IO0 low at reset keeps the board from booting, so only the boot button may be on it
  parse({pin_port("e_stop", 0)});
  EXPECT_TRUE(error("IO0 selects download mode")) << findings();
  parse({pin_port("longpress_reset", 0)});
  EXPECT_EQ(findings(), "");
}

TEST_F(BoardConfigChipTest, OutputsPulledUpAtReset) {
  const std::string text = "is pulled up from reset until the firmware starts";
  for (const char* type : {"contactor_second_battery", "contactor_third_battery", "bms_power"}) {
    for (int pin : {0, 1, 3, 5, 14, 15}) {
      parse({pin_port(type, pin)});
      EXPECT_TRUE(warning(text)) << type << " " << pin << "\n" << findings();
      EXPECT_EQ(status(), PortStatus::Active);
      parse({pin_port(type, pin, R"("active_low": true, )")});
      EXPECT_FALSE(warning(text)) << type << " " << pin << "\n" << findings();
    }
    for (int pin : {2, 4, 12, 13, 18, 25, 32}) {
      parse({pin_port(type, pin)});
      EXPECT_FALSE(warning(text)) << type << " " << pin << "\n" << findings();
    }
  }

  // A list in active_low only covers the outputs it names
  const std::string pins = R"("gpio": {"positive": 14, "negative": 33, "precharge": 25})";
  parse({port("contactor_control", R"("active_low": ["positive"], )" + pins)});
  EXPECT_EQ(findings(), "");
  parse({port("contactor_control", R"("active_low": ["negative"], )" + pins)});
  EXPECT_TRUE(warning("positive: IO14 " + text)) << findings();
}

TEST_F(BoardConfigChipTest, Uart0IsTheSerialPort) {
  for (int pin : {1, 3}) {
    parse({pin_port("statusled", pin)});
    EXPECT_TRUE(warning("is UART0")) << pin << "\n" << findings();
  }
  parse({port("rs485", R"("gpio": {"tx": 43, "rx": 44})")});
  EXPECT_TRUE(error("does not exist on the ESP32")) << findings();
}

TEST_F(BoardConfigChipTest, AnalogInputsAreOnAdc1) {
  for (int pin = 32; pin <= 39; pin++) {
    parse({pin_port("current_sensor_adc", pin)});
    EXPECT_EQ(findings(), "") << pin;
  }
  for (int pin : {4, 25, 27}) {
    parse({pin_port("current_sensor_adc", pin)});
    EXPECT_TRUE(error("must be on ADC1 (IO32-39)")) << pin << "\n" << findings();
  }
}

TEST_F(BoardConfigChipTest, ResetHoldNeedsAnRtcPin) {
  for (int pin : {2, 4, 13, 25, 26, 27, 32, 33}) {
    parse({pin_port("bms_power", pin, R"("reset_hold": true, )")});
    EXPECT_EQ(findings(), "") << pin;
    EXPECT_TRUE(cfg.bms_power_reset_hold) << pin;
  }
  for (int pin : {16, 18, 19, 21, 22, 23}) {
    parse({pin_port("bms_power", pin, R"("reset_hold": true, )")});
    EXPECT_TRUE(warning("reset_hold needs an RTC-capable pin (IO0, 2, 4, 12-15, 25-27, 32, 33)")) << pin << findings();
    EXPECT_FALSE(cfg.bms_power_reset_hold) << pin;
    EXPECT_EQ(cfg.bms_power, pin);
  }
}

TEST_F(BoardConfigChipTest, PinsOfAGpioExpander) {
  // The interrupt line can be on an input-only pin, and every pin that can be an output can be latched
  for (int reset_pin : {2, 4, 13, 16, 17, 18, 19, 23, 25, 32, 33}) {
    parse_expander_with_held_output(21, 22, 39, reset_pin);
    EXPECT_EQ(findings(), "") << reset_pin;
    EXPECT_TRUE(cfg.bms_power_reset_hold) << reset_pin;
    EXPECT_EQ(cfg.expanders.at(0).held, 1 << 13) << reset_pin;
  }
  parse_expander_with_held_output(21, 22, 39, 34);
  EXPECT_TRUE(error("reset_pin: IO34 can only be an input on the ESP32")) << findings();
  EXPECT_TRUE(cfg.expanders.empty());

  // The numbers of its pins are no pins of the chip
  parse({pin_port("bms_power", expander_pin(0, 0))});
  EXPECT_EQ(findings(), "Error: bms_power: pin: IO112 does not exist on the ESP32\n");
}

TEST_F(BoardConfigChipTest, I2cControllers) {
  const std::string first = port("i2c", R"("id": "a", "gpio": {"sda": 21, "scl": 22})");
  const std::string second = port("i2c", R"("id": "b", "gpio": {"sda": 32, "scl": 33})");
  parse({first, second});
  EXPECT_EQ(findings(), "");
  parse({first, second, port("i2c", R"("id": "c", "gpio": {"sda": 25, "scl": 26})")});
  EXPECT_EQ(findings(), "Error: i2c: the ESP32 has two I2C controllers, both taken by other i2c ports\n");
}

TEST_F(BoardConfigChipTest, SpiControllers) {
  const std::string can = R"("id": "spi_can", "gpio": {"sck": 18, "mosi": 23, "miso": 34})";
  const std::string sd = R"("id": "spi_sd", "gpio": {"sck": 25, "mosi": 26, "miso": 35})";
  const std::string devices[] = {port("mcp2518fd", R"("bus": "spi_can", "gpio": {"cs": 21, "int": 36})"),
                                 port("sdcard", R"("bus": "spi_sd", "gpio": {"cs": 22})")};

  // Given out in order. FSPI is the flash's on this chip
  parse({port("spi", can), port("spi", sd), devices[0], devices[1]});
  EXPECT_EQ(findings(), "");
  EXPECT_EQ(cfg.mcp2518fd[0].bus, HSPI);
  EXPECT_EQ(cfg.sd_bus, VSPI);

  parse({port("spi", can), port("spi", R"("spi_bus": "hspi", )" + sd), devices[0], devices[1]});
  EXPECT_EQ(findings(), "");
  EXPECT_EQ(cfg.mcp2518fd[0].bus, VSPI);
  EXPECT_EQ(cfg.sd_bus, HSPI);

  parse({port("spi", R"("spi_bus": "fspi", )" + can)});
  EXPECT_TRUE(error(R"(spi_bus must be "hspi" or "vspi")")) << findings();
}

TEST_F(BoardConfigChipTest, ChademoSignalsOnInputOnlyPins) {
  // Pins 4 and 7 of the connector are the ones the firmware reads
  parse({port("chademo", R"("gpio": {"pin2": 12, "pin4": 35, "pin7": 34, "pin10": 18, "lock": 19})")});
  EXPECT_EQ(status(), PortStatus::Active) << findings();
  parse({port("chademo", R"("gpio": {"pin2": 34, "pin4": 35, "pin7": 13, "pin10": 18, "lock": 19})")});
  EXPECT_TRUE(error("pin2: IO34 can only be an input")) << findings();
}

#else  // ESP32-S3

TEST_F(BoardConfigChipTest, PinsOfTheChip) {
  for (int pin : {22, 23, 24, 25, 49}) {
    parse({pin_port("statusled", pin)});
    EXPECT_TRUE(error("does not exist on the ESP32-S3")) << pin << "\n" << findings();
  }
  for (int pin = 26; pin <= 32; pin++) {
    parse({pin_port("statusled", pin)});
    EXPECT_TRUE(error("is wired to the SPI flash")) << pin << "\n" << findings();
  }
  for (int pin : {0, 1, 5, 12, 14, 15, 18, 21, 33, 34, 36, 39, 42, 47, 48}) {
    parse({pin_port("contactor_second_battery", pin)});
    EXPECT_EQ(findings(), "") << pin;
  }
}

TEST_F(BoardConfigChipTest, StrappingPins) {
  parse({pin_port("e_stop", 0)});
  EXPECT_TRUE(error("IO0 selects download mode")) << findings();
  parse({pin_port("e_stop", 3)});
  EXPECT_TRUE(warning("IO3 straps the JTAG source; equipment driving it at reset can change it")) << findings();
  parse({pin_port("statusled", 3)});
  EXPECT_EQ(findings(), "");
  parse({pin_port("e_stop", 45)});
  EXPECT_TRUE(warning("IO45 straps the VDD_SPI voltage; equipment driving it high at reset changes how the chip boots"))
      << findings();
  parse({pin_port("statusled", 46)});
  EXPECT_TRUE(warning("IO46 straps the boot mode; its level at reset decides how the chip boots")) << findings();
}

TEST_F(BoardConfigChipTest, UsbUart0AndAnalogPins) {
  parse({pin_port("statusled", 20)});
  EXPECT_TRUE(cfg.usb_pins_claimed);
  EXPECT_NE(findings(), "");
  parse({port("rs485", R"("gpio": {"tx": 43, "rx": 44})")});
  EXPECT_TRUE(warning("IO43 is UART0")) << findings();
  parse({pin_port("current_sensor_adc", 10)});
  EXPECT_EQ(findings(), "");
  parse({pin_port("current_sensor_adc", 11)});
  EXPECT_TRUE(error("must be on ADC1 (IO1-10)")) << findings();
  parse({pin_port("bms_power", 38, R"("reset_hold": true, )")});
  EXPECT_TRUE(warning("reset_hold needs an RTC-capable pin (IO0-21)")) << findings();
}

TEST_F(BoardConfigChipTest, PinsOfAGpioExpander) {
  parse_expander_with_held_output(8, 9, 5, 21);
  EXPECT_EQ(findings(), "");
  EXPECT_TRUE(cfg.bms_power_reset_hold);
  parse_expander_with_held_output(8, 9, 5, 38);
  EXPECT_TRUE(warning("reset_hold needs the reset_pin of the expander on an RTC-capable pin (IO0-21)")) << findings();
  EXPECT_FALSE(cfg.bms_power_reset_hold);
}

TEST_F(BoardConfigChipTest, SpiControllers) {
  parse({port("spi", R"("id": "spi_can", "gpio": {"sck": 12, "mosi": 11, "miso": 13})"),
         port("spi", R"("id": "spi_sd", "gpio": {"sck": 14, "mosi": 15, "miso": 16})"),
         port("mcp2518fd", R"("bus": "spi_can", "gpio": {"cs": 10, "int": 8})"),
         port("sdcard", R"("bus": "spi_sd", "gpio": {"cs": 17})")});
  EXPECT_EQ(findings(), "");
  EXPECT_EQ(cfg.mcp2518fd[0].bus, FSPI);
  EXPECT_EQ(cfg.sd_bus, HSPI);

  parse({port("spi", R"("id": "spi_can", "spi_bus": "vspi", "gpio": {"sck": 12, "mosi": 11, "miso": 13})")});
  EXPECT_TRUE(error(R"(spi_bus must be "fspi" or "hspi")")) << findings();
}

#endif  // CONFIG_IDF_TARGET_ESP32

}  // namespace

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
