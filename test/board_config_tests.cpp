#include <gtest/gtest.h>

#include <SPI.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

/* Host tests for the board config parser of the Unified firmware. It is built right into this file, with its
   internals in reach and the rest of the test build left as the LilyGo one that it is. */
#define HW_UNIFIED_S3
#include "../Software/src/devboard/hal/board_config.cpp"

// The parser only passes on how to make an expander's driver, which io_expander_tests.cpp covers.
ExpanderChip* create_mcp23017(const IoExpanderConfig&) {
  return nullptr;
}

namespace {

const std::string kConfigDir = std::string(TEST_CAN_LOG_DIR) + "/../../../web_data/board-config";

const std::string kI2c =
    R"({"type": "i2c", "name": "I2C", "enabled": true, "id": "i2c_1", "gpio": {"sda": 8, "scl": 9}})";
const std::string kExpander =
    R"({"type": "mcp23017", "name": "Expander", "enabled": true, "id": "expander_1", "bus": "i2c_1",
        "address": "0x20"})";
const std::string kExpander2 =
    R"({"type": "mcp23017", "name": "Expander 2", "enabled": true, "id": "expander_2", "bus": "i2c_1",
        "address": "0x21"})";

std::string read_file(const std::string& path) {
  std::ifstream file(path);
  std::stringstream text;
  text << file.rdbuf();
  return text.str();
}

class BoardConfigTest : public ::testing::Test {
 protected:
  BoardConfig cfg;
  std::vector<ConfigIssue> issues;

  void parse_file(const std::string& json) {
    cfg = BoardConfig();
    issues.clear();
    ASSERT_TRUE(parse_document(json.c_str(), json.size(), cfg, issues)) << findings();
  }

  void parse(const std::vector<std::string>& ports, bool strict = false) {
    std::string json = std::string(R"({"config_version": 1, "strict": )") + (strict ? "true" : "false") +
                       R"(, "board": {"name": "Test board", "mcu": "esp32s3"}, "ports": [)";
    for (size_t i = 0; i < ports.size(); i++) {
      json += (i ? "," : "") + ports[i];
    }
    parse_file(json + "]}");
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

  PortStatus status(const std::string& type) const {
    for (const auto& row : cfg.rows) {
      if (row.type == type) {
        return row.status;
      }
    }
    ADD_FAILURE() << "no " << type << " port";
    return PortStatus::Inactive;
  }
};

// Pins by the names the file gives them
gpio_num_t on_expander_1(const char* pin) {
  return static_cast<gpio_num_t>(expander_pin(0, expander_pin_bit(*find_expander_model("mcp23017"), pin)));
}
gpio_num_t on_expander_2(const char* pin) {
  return static_cast<gpio_num_t>(on_expander_1(pin) + EXPANDER_PIN_COUNT);
}

// ── The files that ship ──────────────────────────────────────────────────────

TEST_F(BoardConfigTest, EveryShippedFileLoadsWithoutErrors) {
  int files = 0;
  for (const auto& entry : std::filesystem::directory_iterator(kConfigDir)) {
    const std::string name = entry.path().filename().string();
    if (entry.path().extension() != ".json" || name.find("schema") != std::string::npos) {
      continue;
    }
    SCOPED_TRACE(name);
    parse_file(read_file(entry.path().string()));
    EXPECT_FALSE(std::any_of(issues.begin(), issues.end(), [](const auto& issue) {
      return issue.level == ConfigIssueLevel::Error;
    })) << findings();
    files++;
  }
  EXPECT_GT(files, 5) << "in " << kConfigDir;
}

// Editors check files against the schema, and the firmware against the pin_roles of each type of expander, so both
// have to allow the same.
TEST_F(BoardConfigTest, TheSchemaAllowsTheSamePinsOnExpanders) {
  JsonDocument schema;
  ASSERT_FALSE(deserializeJson(schema, read_file(kConfigDir + "/board-config-schema-1.json")));
  for (const ExpanderModel& model : EXPANDER_MODELS) {
    std::map<std::string, std::set<std::string>> in_schema;
    for (JsonPairConst definition : schema["definitions"].as<JsonObjectConst>()) {
      const std::string name = definition.key().c_str();
      JsonVariantConst io = definition.value()["properties"][std::string(model.type) + "_io"];
      if (name.rfind("port_", 0) != 0 || io.isNull()) {
        continue;
      }
      if (!io["$ref"].isNull()) {
        const std::string ref = io["$ref"] | "";
        io = schema["definitions"][ref.substr(ref.rfind('/') + 1)];
      }
      for (JsonVariantConst role : io["propertyNames"]["enum"].as<JsonArrayConst>()) {
        if (std::string(model.type) + "_id" != (role | "")) {
          in_schema[name.substr(5)].insert(role | "");
        }
      }
    }

    std::map<std::string, std::set<std::string>> in_firmware;
    for (const auto& port : model.pin_roles) {
      for (const char* pin : port.pins) {
        if (pin) {
          in_firmware[port.type].insert(pin);
        }
      }
    }
    EXPECT_EQ(in_firmware, in_schema) << model.type;
  }
}

// One chip or bus is faster than another, so a type of expander may take more pins than the MCP23017, or fewer.
TEST_F(BoardConfigTest, EachTypeOfExpanderTakesItsOwnPins) {
  const ExpanderPinRoles fast_roles[] = {{"mcp2515", {"int"}}, {"precharge_control", {"hia4v1"}}};
  const ExpanderPinRoles slow_roles[] = {{"sma_enable", {"led"}}};
  const ExpanderModel fast = {.type = "fast", .pin_roles = fast_roles};
  const ExpanderModel slow = {.type = "slow", .pin_roles = slow_roles};
  const ExpanderModel none = {.type = "none"};
  const ExpanderModel& mcp23017 = *find_expander_model("mcp23017");

  EXPECT_TRUE(may_be_on_expander(fast, "precharge_control", "hia4v1"));
  EXPECT_FALSE(may_be_on_expander(mcp23017, "precharge_control", "hia4v1"));
  EXPECT_FALSE(may_be_on_expander(slow, "precharge_control", "hia4v1"));

  EXPECT_TRUE(may_be_on_expander(fast, "mcp2515", "int"));
  EXPECT_TRUE(may_be_on_expander(mcp23017, "mcp2515", "int"));
  EXPECT_FALSE(may_be_on_expander(slow, "mcp2515", "int"));

  EXPECT_TRUE(may_be_on_expander(slow, "sma_enable", "led"));
  EXPECT_FALSE(may_be_on_expander(slow, "sma_enable", "pin")) << "the other pin of the same port";
  EXPECT_FALSE(may_be_on_expander(fast, "sma_enable", "led"));
  EXPECT_FALSE(may_be_on_expander(none, "sma_enable", "led"));
}

// Not every chip has its pins in banks with letters.
TEST_F(BoardConfigTest, PinsGoByBankAndNumberOrByNumberAlone) {
  const ExpanderModel& mcp23017 = *find_expander_model("mcp23017");
  EXPECT_EQ(expander_pin_name(mcp23017, 0), "A0");
  EXPECT_EQ(expander_pin_name(mcp23017, 15), "B7");
  EXPECT_EQ(expander_pin_bit(mcp23017, "A0"), 0);
  EXPECT_EQ(expander_pin_bit(mcp23017, "B7"), 15);
  EXPECT_EQ(expander_pin_bit(mcp23017, "C0"), -1);
  EXPECT_EQ(expander_pin_bit(mcp23017, "0"), -1);

  const ExpanderModel numbered = {.type = "numbered", .bank_size = 16};
  EXPECT_EQ(expander_pin_name(numbered, 0), "0");
  EXPECT_EQ(expander_pin_name(numbered, 15), "15");
  EXPECT_EQ(expander_pin_bit(numbered, "0"), 0);
  EXPECT_EQ(expander_pin_bit(numbered, "15"), 15);
  EXPECT_EQ(expander_pin_bit(numbered, "16"), -1);
  EXPECT_EQ(expander_pin_bit(numbered, "A0"), -1);
  EXPECT_EQ(expander_pin_bit(numbered, ""), -1);

  const ExpanderModel smaller = {.type = "smaller", .bank_size = 4};
  EXPECT_EQ(expander_pin_bit(smaller, "3"), 3);
  EXPECT_EQ(expander_pin_bit(smaller, "4"), -1);

  const ExpanderModel larger = {.type = "larger", .bank_size = 24};
  EXPECT_EQ(expander_pin_bit(larger, "16"), -1) << "an expander can have 16 pins";
}

// A made-up type that has little in common with the MCP23017: a shift register, with outputs only, which go by their
// number, and without an I2C address.
TEST_F(BoardConfigTest, AShiftRegisterCanBeAnExpander) {
  const ExpanderPinRoles roles[] = {{"bms_power", {"pin"}}, {"e_stop", {"pin"}}};
  const ExpanderModel models[] = {{.type = "shifter", .output_only = 0xFF, .pin_roles = roles}};
  Validator v(issues, false, cfg.expanders);
  JsonDocument port;
  for (const char* id : {"first", "second"}) {
    port["id"] = id;
    ASSERT_TRUE(read_expander(cfg, {}, port.as<JsonObjectConst>(), {}, id, models[0], v, issues)) << findings();
  }

  auto pin_given_as = [&](const std::string& pin) {
    EXPECT_FALSE(deserializeJson(port, R"({"shifter_io": {"shifter_id": "second", "pin": )" + pin + "}}"));
    PortPins pins;
    read_expander_pins(cfg, port.as<JsonObjectConst>(), "bms_power", "BMS", pins, v, models);
    return pin_of(pins, "pin");
  };
  EXPECT_EQ(pin_given_as("0"), expander_pin(1, 0));
  EXPECT_EQ(pin_given_as("7"), expander_pin(1, 7));
  EXPECT_EQ(pin_given_as("\"7\""), expander_pin(1, 7));
  EXPECT_EQ(v.take("BMS", "pin", expander_pin(1, 7), PinRole::Output), expander_pin(1, 7));
  EXPECT_TRUE(issues.empty()) << findings();

  for (const char* none : {"8", "-1", "1.5", "\"A0\"", "\"\"", "true", "null", "{}"}) {
    issues.clear();
    EXPECT_EQ(pin_given_as(none), -1) << none;
    EXPECT_TRUE(error("pin must be a pin of the shifter, such as 0")) << findings();
  }

  EXPECT_EQ(v.take("Stop", "pin", expander_pin(1, 3), PinRole::Input), GPIO_NUM_NC);
  EXPECT_TRUE(error("pin: second 3 can only be an output of the shifter")) << findings();
}

// ── Pins on an expander ──────────────────────────────────────────────────────

TEST_F(BoardConfigTest, APortTakesPinsFromTheEsp32AndFromAnExpander) {
  parse({kI2c,
         R"({"type": "mcp23017", "name": "MCP23017 I/O expander", "enabled": true, "id": "expander_1",
             "bus": "i2c_1", "address": "0x20", "open_drain_interrupt": false, "gpio": {"interrupt_pin": 5}})",
         R"({"type": "contactor_control", "name": "Primary battery contactors", "enabled": true,
             "gpio": {"positive": 3, "negative": 4},
             "mcp23017_io": {"mcp23017_id": "expander_1", "precharge": "B1"}})"});

  EXPECT_TRUE(issues.empty()) << findings();
  EXPECT_EQ(cfg.positive, GPIO_NUM_3);
  EXPECT_EQ(cfg.negative, GPIO_NUM_4);
  EXPECT_EQ(cfg.precharge, on_expander_1("B1"));
  EXPECT_EQ(cfg.rows[2].pins, "positive: IO3, negative: IO4, precharge: expander_1 B1");

  ASSERT_EQ(cfg.expanders.size(), 1u);
  const IoExpanderConfig& expander = cfg.expanders[0];
  EXPECT_STREQ(expander.model->type, "mcp23017");
  EXPECT_EQ(expander.id, "expander_1");
  EXPECT_EQ(expander.address, 0x20);
  EXPECT_EQ(expander.sda, GPIO_NUM_8);
  EXPECT_EQ(expander.scl, GPIO_NUM_9);
  EXPECT_EQ(expander.i2c_hz, 400000u);
  EXPECT_EQ(expander.interrupt_pin, GPIO_NUM_5);
  EXPECT_FALSE(expander.open_drain_interrupt);
  EXPECT_EQ(expander.contactors, 1 << 9) << "B1 is the only contactor on it";
  EXPECT_EQ(cfg.rows[1].pins, "interrupt_pin: IO5, id: expander_1, bus id: i2c_1");
}

TEST_F(BoardConfigTest, ThePageShowsAPinOfAnExpanderAsTheFileGivesIt) {
  parse({kI2c, kExpander, R"({"type": "bms_power", "enabled": true,
             "mcp23017_io": {"mcp23017_id": "expander_1", "pin": 1}})"});
  EXPECT_EQ(cfg.rows[2].pins, "expander_1 1") << "also a number, which is no pin of this one";
}

TEST_F(BoardConfigTest, APortGathersPinsFromSeveralExpanders) {
  parse({kI2c, kExpander, kExpander2,
         R"({"type": "contactor_control", "name": "Contactors", "enabled": true, "mcp23017_io": [
             {"mcp23017_id": "expander_1", "positive": "A0", "negative": "A7"},
             {"mcp23017_id": "expander_2", "precharge": "A0"}]})"});

  EXPECT_TRUE(issues.empty()) << findings();
  EXPECT_EQ(cfg.positive, on_expander_1("A0"));
  EXPECT_EQ(cfg.negative, on_expander_1("A7"));
  EXPECT_EQ(cfg.precharge, on_expander_2("A0"));
  EXPECT_EQ(cfg.rows[3].pins, "positive: expander_1 A0, negative: expander_1 A7, precharge: expander_2 A0");
}

// The order of the ports in the file is up to its author, so a port may come before what it relies on.
TEST_F(BoardConfigTest, AnExpanderAndItsBusMayFollowThePortsThatUseThem) {
  parse({R"({"type": "e_stop", "name": "Stop", "enabled": true, "pull": "up",
             "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "B6"}})",
         kExpander, kI2c});

  EXPECT_TRUE(issues.empty()) << findings();
  EXPECT_EQ(cfg.equipment_stop, on_expander_1("B6"));
  EXPECT_EQ(cfg.rows[0].type, "e_stop") << "the hardware page still lists them in file order";
  EXPECT_EQ(cfg.rows[0].pins, "expander_1 B6");
  EXPECT_EQ(cfg.rows[1].type, "mcp23017");
  EXPECT_EQ(cfg.rows[2].type, "i2c");
}

// Of two ports that name the same pin the first one in the file gets it, which expanders must not change for others.
TEST_F(BoardConfigTest, PortsStayInFileOrderWithoutAnExpander) {
  parse({R"({"type": "bms_power", "name": "BMS", "enabled": true, "gpio": {"pin": 8}})", kI2c});
  EXPECT_EQ(status("bms_power"), PortStatus::Active);
  EXPECT_EQ(status("i2c"), PortStatus::Invalid);
}

TEST_F(BoardConfigTest, AnActiveLowOutputOnAnExpanderIsFlipped) {
  parse({kI2c, kExpander,
         R"({"type": "contactor_control", "name": "Contactors", "enabled": true, "active_low": ["negative"],
             "mcp23017_io": {"mcp23017_id": "expander_1", "positive": "A0", "negative": "A1", "precharge": "A2"}})"});

  EXPECT_TRUE(issues.empty()) << findings();
  EXPECT_EQ(cfg.output_level(cfg.positive, HIGH), HIGH);
  EXPECT_EQ(cfg.output_level(cfg.negative, HIGH), LOW);
  EXPECT_EQ(cfg.output_level(cfg.negative, LOW), HIGH);
  EXPECT_EQ(cfg.active_low_pins, 0u) << "no pin of the ESP32 is";

  const gpio_num_t negative = cfg.negative;
  cfg = BoardConfig();
  EXPECT_EQ(cfg.output_level(negative, HIGH), HIGH) << "harmless once a factory reset has cleared the config";
}

TEST_F(BoardConfigTest, AnExpanderHoldsTheBmsPowerWithoutAnRtcPin) {
  parse({kI2c, kExpander,
         R"({"type": "bms_power", "name": "BMS", "enabled": true, "reset_hold": true,
             "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "A3"}})"});

  EXPECT_TRUE(issues.empty()) << findings();
  EXPECT_TRUE(cfg.bms_power_reset_hold);
  EXPECT_EQ(cfg.expanders[0].held, 1 << 3);
  EXPECT_EQ(cfg.expanders[0].contactors, 0);
}

TEST_F(BoardConfigTest, EveryPortWithAnEnableOrInterruptPinTakesItFromAnExpander) {
  parse(
      {kI2c, kExpander, kExpander2,
       R"({"type": "spi", "name": "SPI", "enabled": true, "id": "spi_1", "gpio": {"sck": 12, "mosi": 11, "miso": 13}})",
       R"({"type": "nativecan", "name": "CAN", "enabled": true, "gpio": {"tx": 15, "rx": 16},
             "mcp23017_io": {"mcp23017_id": "expander_1", "se": "A0"}})",
       R"({"type": "rs485", "name": "RS485", "enabled": true, "gpio": {"tx": 17, "rx": 18},
             "mcp23017_io": {"mcp23017_id": "expander_1", "en": "A1", "se": "A2", "pin_5v_en": "A3"}})",
       R"({"type": "mcp2518fd", "name": "CAN FD", "enabled": true, "bus": "spi_1", "gpio": {"cs": 14},
             "mcp23017_io": {"mcp23017_id": "expander_1", "int": "A4"}})",
       R"({"type": "sma_enable", "name": "SMA", "enabled": true,
             "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "A5", "led": "A6"}})",
       R"({"type": "battery_wakeup", "name": "Wake-up", "enabled": true,
             "mcp23017_io": {"mcp23017_id": "expander_1", "wup1": "A7", "wup2": "B0"}})",
       R"({"type": "powersupply_ac_ok", "name": "AC OK", "enabled": true,
             "mcp23017_io": {"mcp23017_id": "expander_2", "pin": "B1"}})",
       R"({"type": "powersupply_bat_low", "name": "Bat. Low", "enabled": true,
             "mcp23017_io": {"mcp23017_id": "expander_2", "pin": "B2"}})",
       R"({"type": "contactor_second_battery", "name": "Battery 2", "enabled": true,
             "mcp23017_io": {"mcp23017_id": "expander_2", "pin": "B3"}})",
       R"({"type": "contactor_third_battery", "name": "Battery 3", "enabled": true,
             "mcp23017_io": {"mcp23017_id": "expander_2", "pin": "B4"}})",
       R"({"type": "inverter_off_grid", "name": "Off grid", "enabled": true, "pull": "up", "active_low": true,
             "mcp23017_io": {"mcp23017_id": "expander_2", "pin": "B5"}})"});

  EXPECT_TRUE(issues.empty()) << findings();
  EXPECT_EQ(cfg.can_se, on_expander_1("A0"));
  EXPECT_EQ(cfg.rs485_en, on_expander_1("A1"));
  EXPECT_EQ(cfg.rs485_se, on_expander_1("A2"));
  EXPECT_EQ(cfg.pin_5v_en, on_expander_1("A3"));
  EXPECT_EQ(cfg.mcp2518fd[0].intr, on_expander_1("A4"));
  EXPECT_EQ(cfg.sma_enable, on_expander_1("A5"));
  EXPECT_EQ(cfg.sma_led, on_expander_1("A6"));
  EXPECT_EQ(cfg.wup1, on_expander_1("A7"));
  EXPECT_EQ(cfg.wup2, on_expander_1("B0"));
  EXPECT_EQ(cfg.psu_ac_ok.pin, on_expander_2("B1"));
  EXPECT_EQ(cfg.psu_bat_low.pin, on_expander_2("B2"));
  EXPECT_EQ(cfg.second_battery, on_expander_2("B3"));
  EXPECT_EQ(cfg.third_battery, on_expander_2("B4"));
  EXPECT_EQ(cfg.inverter_off_grid, on_expander_2("B5"));
  EXPECT_EQ(cfg.expanders[0].contactors, 0);
  EXPECT_EQ(cfg.expanders[1].contactors, 1 << 11 | 1 << 12);
  EXPECT_TRUE(cfg.has_second_battery_contactors());
}

TEST_F(BoardConfigTest, WarnsOfTheMcp2515sInterruptOnAnExpander) {
  const std::string mcp2515 =
      R"({"type": "mcp2515", "name": "CAN 2", "enabled": true, "bus": "spi_1", "gpio": {"cs": 14},
          "mcp23017_io": {"mcp23017_id": "expander_1", "int": "A4"}})";
  const std::string spi =
      R"({"type": "spi", "name": "SPI", "enabled": true, "id": "spi_1", "gpio": {"sck": 12, "mosi": 11, "miso": 13}})";
  parse({kI2c, kExpander, spi, mcp2515});
  EXPECT_EQ(status("mcp2515"), PortStatus::Active) << findings();
  EXPECT_TRUE(warning("int is on a GPIO expander")) << findings();

  parse({kI2c, kExpander, spi, mcp2515}, true);
  EXPECT_EQ(status("mcp2515"), PortStatus::Invalid) << "a strict file stops at warnings";
}

// ── What is rejected on a port with pins on an expander ──────────────────────

struct RejectedPort {
  const char* name;
  const char* port;  // read together with the bus and expander_1
  const char* finding;
};

class RejectedPortTest : public BoardConfigTest, public ::testing::WithParamInterface<RejectedPort> {};

TEST_P(RejectedPortTest, WithTheReason) {
  parse({kI2c, kExpander, GetParam().port});
  EXPECT_EQ(cfg.rows[2].status, PortStatus::Invalid);
  EXPECT_TRUE(error(GetParam().finding)) << findings();
  EXPECT_EQ(issues.size(), 1u) << "one mistake, one finding:\n" << findings();
  EXPECT_FALSE(cfg.has_contactors());
  EXPECT_FALSE(cfg.has_equipment_stop());
}

const RejectedPort kRejectedPorts[] = {
    {"IoWithoutId",
     R"({"type": "contactor_control", "enabled": true, "gpio": {"positive": 3, "negative": 4},
         "mcp23017_io": {"precharge": "B1"}})",
     "mcp23017_io needs mcp23017_id"},
    {"IdOutsideOfIo",
     R"({"type": "contactor_control", "enabled": true, "gpio": {"positive": 3, "negative": 4, "precharge": 5},
         "mcp23017_id": "expander_1"})",
     "mcp23017_id belongs in mcp23017_io"},
    {"IdWithoutPins",
     R"({"type": "contactor_control", "enabled": true, "gpio": {"positive": 3, "negative": 4, "precharge": 5},
         "mcp23017_io": {"mcp23017_id": "expander_1"}})",
     "mcp23017_io names no pins to use on expander_1"},
    {"PinsNotInAnObject", R"({"type": "e_stop", "enabled": true, "gpio": {"pin": 6}, "mcp23017_io": "B1"})",
     "mcp23017_io needs mcp23017_id"},
    {"UnknownExpander",
     R"({"type": "e_stop", "enabled": true, "mcp23017_io": {"mcp23017_id": "expander_2", "pin": "B1"}})",
     "mcp23017_id \"expander_2\" is not the id of an enabled mcp23017 port"},
    {"AnotherPortsId", R"({"type": "e_stop", "enabled": true, "mcp23017_io": {"mcp23017_id": "i2c_1", "pin": "B1"}})",
     "mcp23017_id \"i2c_1\" is not the id of an enabled mcp23017 port"},
    {"PinOfABank8", R"({"type": "e_stop", "enabled": true, "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "B8"}})",
     "pin must be a pin of the mcp23017, such as \"A0\""},
    {"PinOfBankC", R"({"type": "e_stop", "enabled": true, "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "C0"}})",
     "pin must be a pin of the mcp23017, such as \"A0\""},
    {"PinAsNumber", R"({"type": "e_stop", "enabled": true, "mcp23017_io": {"mcp23017_id": "expander_1", "pin": 1}})",
     "pin must be a pin of the mcp23017, such as \"A0\""},
    {"PinGivenTwice",
     R"({"type": "e_stop", "enabled": true, "gpio": {"pin": 6},
         "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "B1"}})",
     "pin is given twice"},
    {"PinGivenTwiceInAList",
     R"({"type": "e_stop", "enabled": true, "mcp23017_io": [{"mcp23017_id": "expander_1", "pin": "B1"},
         {"mcp23017_id": "expander_1", "pin": "B2"}]})",
     "pin is given twice"},
    {"SamePinForTwo",
     R"({"type": "contactor_control", "name": "Contactors", "enabled": true, "mcp23017_io":
         {"mcp23017_id": "expander_1", "positive": "A1", "negative": "A2", "precharge": "A1"}})",
     "precharge: expander_1 A1 is already used by Contactors positive"},
    {"InputOnA7", R"({"type": "e_stop", "enabled": true, "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "A7"}})",
     "pin: expander_1 A7 can only be an output of the mcp23017"},
    {"InputOnB7", R"({"type": "e_stop", "enabled": true, "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "B7"}})",
     "pin: expander_1 B7 can only be an output of the mcp23017"},
    {"PullDown",
     R"({"type": "e_stop", "enabled": true, "pull": "down",
         "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "B1"}})",
     "pull cannot be down on the mcp23017"},
    {"PullDownByDefault",
     R"({"type": "inverter_off_grid", "enabled": true, "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "B1"}})",
     "pull cannot be down on the mcp23017"},
    {"StillMissesAPin",
     R"({"type": "contactor_control", "enabled": true, "gpio": {"positive": 3},
         "mcp23017_io": {"mcp23017_id": "expander_1", "precharge": "B1"}})",
     "negative is required"},
    {"MisspelledPin",
     R"({"type": "contactor_control", "enabled": true, "gpio": {"positive": 3, "negative": 4, "precharge": 5},
         "mcp23017_io": {"mcp23017_id": "expander_1", "precharg": "B1"}})",
     "precharg of contactor_control cannot be on a GPIO expander of type mcp23017"},
    {"CanData",
     R"({"type": "nativecan", "enabled": true, "gpio": {"rx": 5},
         "mcp23017_io": {"mcp23017_id": "expander_1", "tx": "B1"}})",
     "tx of nativecan cannot be on a GPIO expander of type mcp23017"},
    {"BusLines",
     R"({"type": "i2c", "id": "i2c_2", "enabled": true, "gpio": {"sda": 5},
         "mcp23017_io": {"mcp23017_id": "expander_1", "scl": "B1"}})",
     "scl of i2c cannot be on a GPIO expander of type mcp23017"},
    {"PwmOutput",
     R"({"type": "precharge_control", "enabled": true, "gpio": {"inverter_disconnect": 5},
         "mcp23017_io": {"mcp23017_id": "expander_1", "hia4v1": "B1"}})",
     "hia4v1 of precharge_control cannot be on a GPIO expander of type mcp23017"},
};
INSTANTIATE_TEST_SUITE_P(BoardConfig, RejectedPortTest, ::testing::ValuesIn(kRejectedPorts),
                         [](const auto& info) { return info.param.name; });

TEST_F(BoardConfigTest, TwoPortsCannotShareAPinOfAnExpander) {
  parse({kI2c, kExpander,
         R"({"type": "contactor_second_battery", "name": "Battery 2", "enabled": true,
             "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "A1"}})",
         R"({"type": "contactor_third_battery", "name": "Battery 3", "enabled": true,
             "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "A1"}})"});
  EXPECT_EQ(status("contactor_second_battery"), PortStatus::Active);
  EXPECT_EQ(status("contactor_third_battery"), PortStatus::Invalid);
  EXPECT_TRUE(error("pin: expander_1 A1 is already used by Battery 2 pin")) << findings();
}

// Inside the firmware these numbers are pins on expanders. In a file they are just wrong, with an expander or without.
TEST_F(BoardConfigTest, TheNumbersOfExpanderPinsAreNoPinsOfTheEsp32) {
  const std::string stop = R"({"type": "e_stop", "enabled": true, "gpio": {"pin": 112}})";
  parse({stop});
  EXPECT_TRUE(error("pin: IO112 does not exist on the ESP32-S3")) << findings();
  EXPECT_EQ(issues.size(), 1u) << findings();
  EXPECT_FALSE(cfg.has_equipment_stop());
  parse({kI2c, kExpander, stop});
  EXPECT_TRUE(error("pin: IO112 does not exist on the ESP32-S3")) << findings();
  EXPECT_FALSE(cfg.has_equipment_stop());
  parse({R"({"type": "i2c", "enabled": true, "id": "i2c_1", "gpio": {"sda": 113, "scl": 9}})"});
  EXPECT_TRUE(error("sda: IO113 does not exist on the ESP32-S3")) << findings();
}

// ── The expander's own port ──────────────────────────────────────────────────

TEST_F(BoardConfigTest, AnExpanderNeedsItsIdBusAndAddress) {
  parse({kI2c, R"({"type": "mcp23017", "enabled": true, "bus": "i2c_1", "address": "0x20"})"});
  EXPECT_TRUE(error("id is required")) << findings();
  parse({kI2c, R"({"type": "mcp23017", "enabled": true, "id": "expander_1", "address": "0x20"})"});
  EXPECT_TRUE(error("bus is required: the id of the i2c port it sits on")) << findings();
  parse({kI2c, R"({"type": "mcp23017", "enabled": true, "id": "expander_1", "bus": "i2c_2", "address": "0x20"})"});
  EXPECT_TRUE(error("bus \"i2c_2\" is not the id of an enabled i2c port")) << findings();

  for (const char* address : {"null", "\"0x1F\"", "\"0x28\"", "40"}) {
    parse({kI2c, std::string(R"({"type": "mcp23017", "enabled": true, "id": "expander_1", "bus": "i2c_1",
                                "address": )") +
                     address + "}"});
    EXPECT_TRUE(error("address must be 0x20-0x27")) << address << "\n" << findings();
    EXPECT_TRUE(cfg.expanders.empty());
  }
  for (const char* address : {"\"0x20\"", "\"0x27\"", "32", "39"}) {
    parse({kI2c, std::string(R"({"type": "mcp23017", "enabled": true, "id": "expander_1", "bus": "i2c_1",
                                "address": )") +
                     address + "}"});
    EXPECT_TRUE(issues.empty()) << address << "\n" << findings();
  }
}

TEST_F(BoardConfigTest, ExpandersOnOneBusNeedTheirOwnIdAndAddress) {
  parse({kI2c, kExpander, kExpander});
  EXPECT_EQ(cfg.expanders.size(), 1u);
  EXPECT_TRUE(error("A second \"mcp23017\" port is already enabled with id \"expander_1\"")) << findings();

  const std::string same_address =
      R"({"type": "mcp23017", "enabled": true, "id": "expander_2", "bus": "i2c_1", "address": 32})";
  parse({kI2c, kExpander, same_address});
  EXPECT_EQ(cfg.expanders.size(), 1u);
  EXPECT_TRUE(error("address is the same as that of expander_1, on the same bus")) << findings();

  parse({kI2c, R"({"type": "i2c", "enabled": true, "id": "i2c_2", "gpio": {"sda": 6, "scl": 7}})", kExpander,
         R"({"type": "mcp23017", "enabled": true, "id": "expander_2", "bus": "i2c_2", "address": "0x20"})"});
  EXPECT_TRUE(issues.empty()) << "but an address can be used again on the other bus\n" << findings();
  EXPECT_EQ(cfg.expanders.size(), 2u);
}

TEST_F(BoardConfigTest, ThePortsThatUseARejectedOrDisabledExpanderGoWithIt) {
  const std::string stop =
      R"({"type": "e_stop", "enabled": true, "mcp23017_io": {"mcp23017_id": "expander_1", "pin": "B1"}})";
  parse({kExpander, stop});  // without the bus
  EXPECT_EQ(status("mcp23017"), PortStatus::Invalid);
  EXPECT_EQ(status("e_stop"), PortStatus::Invalid);
  EXPECT_FALSE(cfg.has_equipment_stop());

  std::string disabled = kExpander;
  disabled.replace(disabled.find("true"), 4, "false");
  parse({kI2c, disabled, stop});
  EXPECT_EQ(status("mcp23017"), PortStatus::Inactive);
  EXPECT_EQ(status("e_stop"), PortStatus::Invalid);
  EXPECT_TRUE(error("is not the id of an enabled mcp23017 port")) << findings();
}

// With an i2c port too many, the one an expander is on is not the one to go.
TEST_F(BoardConfigTest, AThirdI2cPortIsRejected) {
  parse({R"({"type": "i2c", "name": "First", "enabled": true, "id": "a", "gpio": {"sda": 4, "scl": 5}})",
         R"({"type": "i2c", "name": "Second", "enabled": true, "id": "b", "gpio": {"sda": 6, "scl": 7}})", kI2c,
         kExpander});
  EXPECT_EQ(cfg.rows[0].status, PortStatus::Active);
  EXPECT_EQ(cfg.rows[1].status, PortStatus::Invalid);
  EXPECT_EQ(cfg.rows[2].status, PortStatus::Active);
  EXPECT_EQ(cfg.rows[3].status, PortStatus::Active);
  EXPECT_TRUE(error("the ESP32-S3 has two I2C controllers")) << findings();
}

TEST_F(BoardConfigTest, ExpandersThatShareAnInterruptPinUseItOpenDrain) {
  auto expander = [](const char* id, const char* address, const char* open_drain) {
    return std::string(
               R"({"type": "mcp23017", "enabled": true, "bus": "i2c_1", "gpio": {"interrupt_pin": 5}, "id": ")") +
           id + R"(", "address": ")" + address + R"(", "open_drain_interrupt": )" + open_drain + "}";
  };
  parse({kI2c, expander("a", "0x20", "false"), expander("b", "0x21", "true")});
  ASSERT_EQ(cfg.expanders.size(), 2u) << findings();
  EXPECT_EQ(cfg.expanders[0].interrupt_pin, GPIO_NUM_5);
  EXPECT_EQ(cfg.expanders[1].interrupt_pin, GPIO_NUM_5);
  EXPECT_TRUE(cfg.expanders[0].open_drain_interrupt);
  EXPECT_TRUE(cfg.expanders[1].open_drain_interrupt);
  EXPECT_TRUE(warning("interrupt_pin is shared with a")) << findings();

  parse({kI2c, expander("a", "0x20", "true"), expander("b", "0x21", "true")});
  EXPECT_TRUE(issues.empty()) << "as wired, there is nothing to warn of\n" << findings();
}

TEST_F(BoardConfigTest, AnInterruptPinIsCheckedLikeAnyInput) {
  auto with_interrupt_pin = [](int pin) {
    return std::string(
               R"({"type": "mcp23017", "enabled": true, "id": "x", "bus": "i2c_1", "address": 32, "gpio": {"interrupt_pin": )") +
           std::to_string(pin) + "}}";
  };
  parse({kI2c, with_interrupt_pin(8)});
  EXPECT_TRUE(error("interrupt_pin: IO8 is already used by I2C sda")) << findings();
  parse({kI2c, with_interrupt_pin(0)});
  EXPECT_TRUE(error("interrupt_pin: IO0 selects download mode")) << findings();
  parse({kI2c, kExpander,
         R"({"type": "mcp23017", "enabled": true, "id": "x", "bus": "i2c_1", "address": 33,
             "mcp23017_io": {"mcp23017_id": "expander_1", "interrupt_pin": "A0"}})"});
  EXPECT_TRUE(error("interrupt_pin of mcp23017 cannot be on a GPIO expander of type mcp23017")) << findings();
}

TEST_F(BoardConfigTest, ExpandersCanShareAResetPin) {
  auto expander = [](const char* id, const char* address) {
    return std::string(R"({"type": "mcp23017", "enabled": true, "bus": "i2c_1", "gpio": {"reset_pin": 6}, "id": ")") +
           id + R"(", "address": ")" + address + R"("})";
  };
  parse({kI2c, expander("a", "0x20"), expander("b", "0x22"), kExpander2});
  EXPECT_TRUE(issues.empty()) << findings();
  ASSERT_EQ(cfg.expanders.size(), 3u);
  EXPECT_EQ(cfg.expanders[0].reset_pin, GPIO_NUM_6);
  EXPECT_EQ(cfg.expanders[1].reset_pin, GPIO_NUM_6);
  EXPECT_EQ(cfg.expanders[2].reset_pin, GPIO_NUM_NC) << "optional";
  EXPECT_EQ(cfg.rows[1].pins, "reset_pin: IO6, id: a, bus id: i2c_1");
}

TEST_F(BoardConfigTest, AResetPinIsCheckedLikeAnyOutput) {
  parse({kI2c, R"({"type": "mcp23017", "enabled": true, "id": "x", "bus": "i2c_1", "address": 32,
                   "gpio": {"reset_pin": 8}})"});
  EXPECT_TRUE(error("reset_pin: IO8 is already used by I2C sda")) << findings();
  parse({kI2c, R"({"type": "mcp23017", "enabled": true, "id": "x", "bus": "i2c_1", "address": 32,
                   "gpio": {"reset_pin": 5, "interrupt_pin": 5}})"});
  EXPECT_TRUE(error("interrupt_pin: IO5 is already used by mcp23017 reset_pin")) << findings();
  parse({kI2c, kExpander, R"({"type": "mcp23017", "enabled": true, "id": "x", "bus": "i2c_1", "address": 33,
                              "mcp23017_io": {"mcp23017_id": "expander_1", "reset_pin": "A0"}})"});
  EXPECT_TRUE(error("reset_pin of mcp23017 cannot be on a GPIO expander of type mcp23017")) << findings();
}

TEST_F(BoardConfigTest, TheBmsPowerIsOnlyHeldIfTheResetPinCanBe) {
  auto with_reset_pin = [](int pin) {
    return std::vector<std::string>{
        kI2c,
        R"({"type": "mcp23017", "enabled": true, "id": "x", "bus": "i2c_1", "address": 32, "gpio": {"reset_pin": )" +
            std::to_string(pin) + "}}",
        R"({"type": "bms_power", "enabled": true, "reset_hold": true, "mcp23017_io": {"mcp23017_id": "x", "pin": "A3"}})"};
  };
  parse(with_reset_pin(21));
  EXPECT_TRUE(issues.empty()) << findings();
  EXPECT_EQ(cfg.expanders[0].held, 1 << 3);

  parse(with_reset_pin(38));
  EXPECT_TRUE(warning("reset_hold needs the reset_pin of the expander on an RTC-capable pin")) << findings();
  EXPECT_FALSE(cfg.bms_power_reset_hold);
  EXPECT_EQ(cfg.expanders[0].held, 0);
  EXPECT_EQ(status("bms_power"), PortStatus::Active) << "it still switches the BMS power";
}

TEST_F(BoardConfigTest, TakesAsManyExpandersAsThereArePinNumbersFor) {
  std::vector<std::string> ports = {kI2c,
                                    R"({"type": "i2c", "enabled": true, "id": "i2c_2", "gpio": {"sda": 6, "scl": 7}})"};
  for (int i = 0; i <= MAX_IO_EXPANDERS; i++) {
    ports.push_back(R"({"type": "mcp23017", "enabled": true, "id": "e)" + std::to_string(i) + R"(", "bus": "i2c_)" +
                    (i < 8 ? "1" : "2") + R"(", "address": )" + std::to_string(32 + i % 8) + "}");
  }
  parse(ports);
  EXPECT_EQ(cfg.expanders.size(), (size_t)MAX_IO_EXPANDERS);
  EXPECT_TRUE(error("the firmware supports 8 GPIO expanders at most")) << findings();
}

}  // namespace
