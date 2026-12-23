#include <gtest/gtest.h>

#include <algorithm>
#include <list>
#include <set>
#include <vector>

#include "../Software/src/devboard/dallas_temp/dallas_temp.h"
#include "../Software/src/devboard/espnow/espnow.h"
#include "../Software/src/devboard/hal/one_wire_bus.h"
#include "../Software/src/devboard/utils/events.h"

/* The temperature sensor driver of the Unified firmware on a simulated 1-Wire bus: the devices on it
   see the single bits the driver sends and answer the way their datasheets say, down to dropping out
   of a search. The timing of the bits is the GPIO's part and needs real hardware. */
namespace {

constexpr uint8_t TEMPERATURE_LSB = 0;
constexpr uint8_t TEMPERATURE_MSB = 1;
constexpr uint8_t ALARM_HIGH = 2;
constexpr uint8_t ALARM_LOW = 3;
constexpr uint8_t CONFIGURATION = 4;  // reserved in a DS18S20, as is the next one
constexpr uint8_t COUNT_REMAIN = 6;

// An address with the checksum that makes it valid
uint64_t address_of(uint64_t serial, uint8_t family = ONE_WIRE_FAMILY_DS18B20) {
  const uint64_t address = serial << 8 | family;
  uint8_t bytes[7];
  for (int i = 0; i < 7; i++) {
    bytes[i] = address >> (8 * i);
  }
  return (uint64_t)one_wire_crc8(bytes, 7) << 56 | address;
}

struct SimulatedSensor {
  explicit SimulatedSensor(uint64_t rom) : address(rom), is_ds18s20(one_wire_family(rom) == ONE_WIRE_FAMILY_DS18S20) {
    power_up();
  }

  // What the sensor comes up with, the alarm limits and the resolution from its EEPROM
  void power_up() {
    set_temperature(85 * 16);
    scratchpad[ALARM_HIGH] = 0x4B;
    scratchpad[ALARM_LOW] = 0x46;
    scratchpad[CONFIGURATION] = is_ds18s20 ? 0xFF : 0x7F;
    state = State::Idle;
  }

  void set_temperature(int16_t sixteenths) {
    int16_t value = sixteenths;
    if (is_ds18s20) {
      value = (sixteenths * 2 + 8) >> 4;  // rounded to 1/2 °C
      scratchpad[COUNT_REMAIN] = 12 - (sixteenths - (value >> 1) * 16);
    }
    scratchpad[TEMPERATURE_LSB] = value & 0xFF;
    scratchpad[TEMPERATURE_MSB] = value >> 8;
  }

  void reset() {
    state = State::RomCommand;
    bits = 0;
    shift = 0;
  }

  // Whether the sensor pulls the line low in a read slot. Moves on to its next bit.
  bool pulls_low() {
    if (state == State::Search && bits % 3 < 2) {
      const bool bit = address >> (bits / 3) & 1;
      return bits++ % 3 == 0 ? !bit : bit;
    }
    if (state == State::SendScratchpad && bits < 72) {
      uint8_t byte = bits / 8 < 8 ? scratchpad[bits / 8] : one_wire_crc8(scratchpad, 8);
      const bool bit = byte >> (bits % 8) & 1;
      bits++;
      return !bit;
    }
    return false;
  }

  void take_bit(bool bit) {
    if (state == State::Search) {
      if (bit != (address >> (bits / 3) & 1)) {
        state = State::Idle;
      }
      bits++;
      return;
    }
    shift |= (uint64_t)bit << bits++;
    if (state == State::RomCommand && bits == 8) {
      state = shift == 0xF0 ? State::Search : shift == 0x55 ? State::MatchRom : State::Idle;
    } else if (state == State::MatchRom && bits == 64) {
      state = shift == address ? State::Command : State::Idle;
    } else if (state == State::Command && bits == 8) {
      state = shift == 0x4E ? State::TakeScratchpad : shift == 0xBE ? State::SendScratchpad : State::Idle;
      if (shift == 0x44) {
        conversions++;
        const int unused_bits = is_ds18s20 ? 0 : 3 - (scratchpad[CONFIGURATION] >> 5 & 3);
        set_temperature(temperature | ((1 << unused_bits) - 1));  // undefined, so as wrong as can be
      }
    } else if (state == State::TakeScratchpad && bits == (is_ds18s20 ? 16 : 24)) {
      scratchpad[ALARM_HIGH] = shift;
      scratchpad[ALARM_LOW] = shift >> 8;
      if (!is_ds18s20) {
        scratchpad[CONFIGURATION] = shift >> 16;
      }
      state = State::Written;
    } else if (state == State::Written) {
      written_too_much = true;
    } else {
      return;
    }
    bits = 0;
    shift = 0;
  }

  const uint64_t address;
  const bool is_ds18s20;
  int16_t temperature = 20 * 16;  // what the next conversion measures, in 1/16 °C
  int conversions = 0;
  bool written_too_much = false;  // more bytes than its scratchpad takes
  uint8_t scratchpad[8] = {0, 0, 0, 0, 0, 0xFF, 0x0C, 0x10};

 private:
  enum class State { Idle, RomCommand, Search, MatchRom, Command, TakeScratchpad, Written, SendScratchpad };
  State state = State::Idle;
  int bits = 0;
  uint64_t shift = 0;
};

class SimulatedBus : public OneWireBus {
 public:
  SimulatedBus() : OneWireBus(GPIO_NUM_4) {}

  SimulatedSensor& add(uint64_t address) {
    sensors.emplace_back(address);
    return sensors.back();
  }
  void remove(uint64_t address) {
    sensors.remove_if([address](const SimulatedSensor& sensor) { return sensor.address == address; });
  }

  bool reset() override {
    for (SimulatedSensor& sensor : sensors) {
      sensor.reset();
    }
    resets++;
    return !shorted && !sensors.empty();
  }
  bool held_low() const override { return shorted; }
  void write_bit(bool bit) override {
    for (SimulatedSensor& sensor : sensors) {
      sensor.take_bit(bit);
    }
  }
  bool read_bit() override {
    bool low = stuck_low;
    for (SimulatedSensor& sensor : sensors) {
      low = sensor.pulls_low() || low;
    }
    const bool disturbed = disturb_read_bit > 0 && --disturb_read_bit == 0;
    return low == disturbed;
  }

  std::list<SimulatedSensor> sensors;
  int resets = 0;
  int disturb_read_bit = 0;  // the one that arrives wrong, counted from the next bit read as 1, 0 for none
  bool stuck_low = false;    // the line, once the devices have answered the reset
  bool shorted = false;      // the line, all the time
};

// Runs the sensor for as long as the connectivity task would, a pass every millisecond
void run(DallasTemp& sensor, uint32_t& now_ms, uint32_t duration_ms) {
  for (uint32_t i = 0; i < duration_ms; i++) {
    sensor.update(now_ms++);
  }
}

constexpr uint32_t ONE_READING_MS = 1100;

}  // namespace

TEST(OneWireAddress, TextRoundTrip) {
  uint64_t address = 0;
  ASSERT_TRUE(parse_one_wire_address("0x3a00000b5a41c728", address));
  EXPECT_EQ(address, 0x3a00000b5a41c728);
  EXPECT_EQ(one_wire_address_text(address), "0x3a00000b5a41c728");
  ASSERT_TRUE(parse_one_wire_address("0X0100000B5A41C728", address));
  EXPECT_EQ(one_wire_address_text(address), "0x0100000b5a41c728");
  EXPECT_EQ(one_wire_family(address), 0x28);
}

TEST(OneWireAddress, AnythingElseIsRejectedAndLeavesTheAddress) {
  uint64_t address = 1234;
  for (const char* text : {"", "0", "0x", "0x28", "3a00000b5a41c728", "0x3a00000b5a41c72", "0x3a00000b5a41c7280",
                           "0x3a00000b5a41c72g", "0x3a 0000b5a41c728", "28-00000b5a41c7"}) {
    EXPECT_FALSE(parse_one_wire_address(text, address)) << text;
  }
  EXPECT_EQ(address, 1234u);
}

TEST(OneWireAddress, ChecksumTellsAMistypedAddress) {
  // The example of Maxim's application note 27: 02 1C B8 01 00 00 00 with the checksum A2
  const uint8_t bytes[] = {0x02, 0x1C, 0xB8, 0x01, 0x00, 0x00, 0x00};
  EXPECT_EQ(one_wire_crc8(bytes, sizeof(bytes)), 0xA2);
  EXPECT_TRUE(one_wire_address_valid(0xA200000001B81C02));

  const uint64_t address = address_of(0x00000b5a41c7);
  EXPECT_TRUE(one_wire_address_valid(address));
  for (int bit = 0; bit < 64; bit++) {
    EXPECT_FALSE(one_wire_address_valid(address ^ 1ULL << bit)) << bit;
  }
  EXPECT_FALSE(one_wire_address_valid(0));  // what a line held low reads as
}

TEST(OneWireAddress, FamilyCodeTellsTheSensors) {
  EXPECT_STREQ(one_wire_sensor_model(address_of(1, 0x28)), "DS18B20");
  EXPECT_STREQ(one_wire_sensor_model(address_of(1, 0x10)), "DS18S20");
  EXPECT_STREQ(one_wire_sensor_model(address_of(1, 0x22)), "DS1822");
  EXPECT_EQ(one_wire_sensor_model(address_of(1, 0x01)), nullptr);
}

TEST(OneWireSearch, FindsEveryDevice) {
  SimulatedBus bus;
  EXPECT_TRUE(bus.search().empty());

  // Next to each other, far apart, and one of another family, so that the search forks early and late
  std::vector<uint64_t> expected = {address_of(0x000000000001), address_of(0x000000000002),
                                    address_of(0x000000000003), address_of(0x800000000001),
                                    address_of(0x00000b5a41c7), address_of(0x00000b5a41c7, 0x10)};
  for (uint64_t address : expected) {
    bus.add(address);
  }
  std::vector<uint64_t> found = bus.search();
  std::sort(found.begin(), found.end());
  std::sort(expected.begin(), expected.end());
  EXPECT_EQ(found, expected);

  EXPECT_EQ(bus.search(2).size(), 2u);
}

TEST(OneWireSearch, OneDisturbedBitCostsNoDevice) {
  SimulatedBus bus;
  bus.add(address_of(0x111111111111));
  bus.add(address_of(0x222222222222));
  // Every bit of the first pass in turn. Where the two devices differ, the disturbance can hide
  // one of them, but never makes up an address.
  int complete = 0;
  for (int bit = 1; bit <= 128; bit++) {
    bus.disturb_read_bit = bit;
    const std::vector<uint64_t> found = bus.search();
    ASSERT_FALSE(found.empty()) << bit;
    for (uint64_t address : found) {
      EXPECT_TRUE(address == address_of(0x111111111111) || address == address_of(0x222222222222)) << bit;
    }
    complete += found.size() == 2;
  }
  EXPECT_GE(complete, 120);
}

TEST(OneWireSearch, LineStuckLowIsNoDevice) {
  SimulatedBus bus;
  bus.add(address_of(1));
  bus.stuck_low = true;
  EXPECT_TRUE(bus.search().empty());
}

// The examples of the DS18B20 datasheet, from +125 to -55 °C
TEST(DallasTempTest, ReadsTheDatasheetsTemperatures) {
  const struct {
    uint16_t raw;
    float celsius;
  } examples[] = {{0x07D0, 125}, {0x0550, 85},   {0x0191, 25.0625}, {0x00A2, 10.125},   {0x0008, 0.5},
                  {0x0000, 0},   {0xFFF8, -0.5}, {0xFF5E, -10.125}, {0xFE6F, -25.0625}, {0xFC90, -55}};
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1));
  DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 5);
  uint32_t now_ms = 0;
  float celsius;
  EXPECT_FALSE(sensor.temperature(celsius));
  for (const auto& example : examples) {
    device.temperature = (int16_t)example.raw;
    run(sensor, now_ms, 5000);
    ASSERT_TRUE(sensor.temperature(celsius)) << example.celsius;
    EXPECT_EQ(celsius, example.celsius);
  }
}

// The examples of the DS18S20 datasheet, which counts in 1/2 °C
TEST(DallasTempTest, DecodesTheDs18s20sTemperatures) {
  const struct {
    uint16_t raw;
    float celsius;
  } examples[] = {{0x00AA, 85}, {0x0032, 25}, {0x0001, 0.5}, {0x0000, 0}, {0xFFFF, -0.5}, {0xFFCE, -25}, {0xFF92, -55}};
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1, ONE_WIRE_FAMILY_DS18S20));
  DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 5);
  uint32_t now_ms = 0;
  float celsius;
  for (const auto& example : examples) {
    device.temperature = example.celsius * 16;
    run(sensor, now_ms, 5000);
    EXPECT_EQ(device.scratchpad[TEMPERATURE_LSB] | device.scratchpad[TEMPERATURE_MSB] << 8, example.raw);
    ASSERT_TRUE(sensor.temperature(celsius)) << example.celsius;
    EXPECT_EQ(celsius, example.celsius);
  }
  EXPECT_FALSE(device.written_too_much);
}

// The counters of a DS18S20 bring it to the same 1/16 °C as the other two
TEST(DallasTempTest, EveryModelReadsTheWholeRange) {
  for (uint8_t family : {ONE_WIRE_FAMILY_DS18B20, ONE_WIRE_FAMILY_DS18S20, ONE_WIRE_FAMILY_DS1822}) {
    SimulatedBus bus;
    SimulatedSensor& device = bus.add(address_of(1, family));
    DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 5);
    uint32_t now_ms = 0;
    for (int sixteenths = -55 * 16; sixteenths <= 125 * 16; sixteenths += 7) {
      device.temperature = sixteenths;
      run(sensor, now_ms, 5000);
      float celsius;
      ASSERT_TRUE(sensor.temperature(celsius)) << sixteenths;
      EXPECT_EQ(celsius, sixteenths / 16.0f);
    }
    EXPECT_FALSE(device.written_too_much);
  }
}

TEST(DallasTempTest, ResolutionSetsTheStepsOfADs18s20Too) {
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1, ONE_WIRE_FAMILY_DS18S20));
  device.temperature = 25 * 16 + 15;  // 25.9375 °C
  const float expected[] = {25.5, 25.75, 25.875, 25.9375};
  for (uint8_t resolution = 9; resolution <= 12; resolution++) {
    DallasTemp sensor(bus, "s1", "Sensor 1", device.address, resolution, 60);
    uint32_t now_ms = 0;
    run(sensor, now_ms, ONE_READING_MS);
    float celsius;
    ASSERT_TRUE(sensor.temperature(celsius));
    EXPECT_EQ(celsius, expected[resolution - 9]);
  }
}

TEST(DallasTempTest, SurvivesADs18s20WithoutItsCounters) {
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1, ONE_WIRE_FAMILY_DS18S20));
  device.scratchpad[7] = 0;  // count per degree
  device.temperature = 21 * 16 + 8;
  DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 60);
  uint32_t now_ms = 0;
  run(sensor, now_ms, ONE_READING_MS);
  float celsius;
  ASSERT_TRUE(sensor.temperature(celsius));
  EXPECT_EQ(celsius, 21.5);
}

TEST(DallasTempTest, ReadsAtTheConfiguredResolution) {
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1));
  device.temperature = 0x0191;  // 25.0625 °C
  const struct {
    uint8_t resolution;
    uint8_t configuration;
  } settings[] = {{9, 0x1F}, {10, 0x3F}, {11, 0x5F}, {12, 0x7F}};
  for (const auto& setting : settings) {
    DallasTemp sensor(bus, "s1", "Sensor 1", device.address, setting.resolution, 60);
    uint32_t now_ms = 0;
    run(sensor, now_ms, ONE_READING_MS);
    EXPECT_EQ(device.scratchpad[CONFIGURATION], setting.configuration);
    float celsius;
    ASSERT_TRUE(sensor.temperature(celsius));
    EXPECT_EQ(celsius, setting.resolution == 12 ? 25.0625f : 25.0f);
  }
}

TEST(DallasTempTest, ReadsOnceEveryUpdateInterval) {
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1));
  DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 60);
  uint32_t now_ms = UINT32_MAX - 90000;  // so that millis() wraps on the way
  run(sensor, now_ms, 59999);
  EXPECT_EQ(device.conversions, 1);
  run(sensor, now_ms, 2);
  EXPECT_EQ(device.conversions, 2);
  run(sensor, now_ms, 240000);
  EXPECT_EQ(device.conversions, 6);
}

TEST(DallasTempTest, LeavesTheBusAloneWhileTheSensorConverts) {
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1));
  DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 60);
  EXPECT_TRUE(sensor.update(0));
  const int resets = bus.resets;
  for (uint32_t now_ms = 1; now_ms < 750; now_ms++) {
    EXPECT_FALSE(sensor.update(now_ms));
  }
  EXPECT_EQ(bus.resets, resets);
}

TEST(DallasTempTest, SeveralSensorsShareABus) {
  SimulatedBus bus;
  bus.add(address_of(1)).temperature = 10 * 16;
  bus.add(address_of(2)).temperature = 20 * 16;
  DallasTemp first(bus, "s1", "Sensor 1", address_of(1), 12, 5);
  DallasTemp second(bus, "s2", "Sensor 2", address_of(2), 9, 7);
  for (uint32_t now_ms = 0; now_ms < 30000; now_ms++) {
    if (!first.update(now_ms)) {
      second.update(now_ms);
    }
  }
  float celsius;
  ASSERT_TRUE(first.temperature(celsius));
  EXPECT_EQ(celsius, 10);
  ASSERT_TRUE(second.temperature(celsius));
  EXPECT_EQ(celsius, 20);
}

TEST(DallasTempTest, OneDisturbedReadingIsRepeated) {
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1));
  DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 60);
  uint32_t now_ms = 0;
  bus.disturb_read_bit = 5;
  run(sensor, now_ms, 2 * ONE_READING_MS);
  float celsius;
  ASSERT_TRUE(sensor.temperature(celsius));
  EXPECT_EQ(celsius, 20);
  EXPECT_EQ(device.conversions, 2);
}

TEST(DallasTempTest, HasNoReadingWhileTheSensorIsGone) {
  SimulatedBus bus;
  bus.add(address_of(1));
  bus.add(address_of(2));  // stays, so the bus as such still answers
  DallasTemp sensor(bus, "s1", "Sensor 1", address_of(1), 12, 10);
  uint32_t now_ms = 0;
  float celsius;
  run(sensor, now_ms, 10000);
  EXPECT_TRUE(sensor.temperature(celsius));
  bus.remove(address_of(1));
  run(sensor, now_ms, 10000);
  EXPECT_FALSE(sensor.temperature(celsius));
  bus.remove(address_of(2));
  run(sensor, now_ms, 10000);
  EXPECT_FALSE(sensor.temperature(celsius));
  bus.add(address_of(1));
  run(sensor, now_ms, 10000);
  EXPECT_TRUE(sensor.temperature(celsius));
}

TEST(DallasTempTest, LeavesTheBusAloneBetweenReadingsOfAMissingSensor) {
  SimulatedBus bus;
  bus.add(address_of(2));
  DallasTemp sensor(bus, "s1", "Sensor 1", address_of(1), 12, 60);
  uint32_t now_ms = 0;
  run(sensor, now_ms, 5000);
  const int resets = bus.resets;
  EXPECT_GT(resets, 0);
  run(sensor, now_ms, 54000);
  EXPECT_EQ(bus.resets, resets);
  run(sensor, now_ms, 60000);  // the next reading in it
  EXPECT_EQ(bus.resets, 2 * resets);
}

// Nothing but zeros would be 0 °C, with a checksum that matches
TEST(DallasTempTest, HasNoReadingFromALineStuckLow) {
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1));
  DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 5);
  uint32_t now_ms = 0;
  float celsius;
  run(sensor, now_ms, 5000);
  EXPECT_TRUE(sensor.temperature(celsius));
  bus.stuck_low = true;
  run(sensor, now_ms, 5000);
  EXPECT_FALSE(sensor.temperature(celsius));
}

// 85 °C is what the sensor reads until it has converted once since it got its supply
TEST(DallasTempTest, TellsTheStartUpValueFromA85DegreeReading) {
  for (uint8_t family : {ONE_WIRE_FAMILY_DS18B20, ONE_WIRE_FAMILY_DS18S20}) {
    SimulatedBus bus;
    SimulatedSensor& device = bus.add(address_of(1, family));
    DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 60);
    device.temperature = 85 * 16;
    uint32_t now_ms = 0;
    float celsius;
    run(sensor, now_ms, ONE_READING_MS);
    ASSERT_TRUE(sensor.temperature(celsius));
    EXPECT_EQ(celsius, 85);

    // The supply drops while it converts, every time
    now_ms += 60000;
    for (uint32_t i = 0; i < 5000; i++) {
      if (sensor.update(now_ms++)) {
        device.power_up();
      }
    }
    EXPECT_FALSE(sensor.temperature(celsius));
  }
}

TEST(DallasTempTest, WithoutAnAddressTakesTheOnlySensor) {
  SimulatedBus bus;
  DallasTemp sensor(bus, "s1", "Sensor 1", 0, 12, 5);
  uint32_t now_ms = 0;
  float celsius;
  run(sensor, now_ms, 5000);
  EXPECT_EQ(sensor.address(), 0u);

  // Connected later on, next to something else at first
  bus.add(address_of(1));
  bus.add(address_of(2, 0x01));
  run(sensor, now_ms, 5000);
  EXPECT_EQ(sensor.address(), 0u);
  EXPECT_FALSE(sensor.temperature(celsius));

  bus.remove(address_of(2, 0x01));
  run(sensor, now_ms, 5000);
  EXPECT_EQ(sensor.address(), address_of(1));
  EXPECT_TRUE(sensor.temperature(celsius));

  // Replaced by another one, of another model
  bus.remove(address_of(1));
  run(sensor, now_ms, 5000);
  EXPECT_FALSE(sensor.temperature(celsius));
  bus.add(address_of(3, ONE_WIRE_FAMILY_DS18S20));
  run(sensor, now_ms, 5000);
  EXPECT_EQ(sensor.address(), address_of(3, ONE_WIRE_FAMILY_DS18S20));
  ASSERT_TRUE(sensor.temperature(celsius));
  EXPECT_EQ(celsius, 20);
}

TEST(DallasTempTest, WithAnAddressTakesNoOtherSensor) {
  SimulatedBus bus;
  bus.add(address_of(2));
  DallasTemp sensor(bus, "s1", "Sensor 1", address_of(1), 12, 5);
  uint32_t now_ms = 0;
  float celsius;
  run(sensor, now_ms, 10000);
  EXPECT_EQ(sensor.address(), address_of(1));
  EXPECT_FALSE(sensor.temperature(celsius));
}

TEST(DallasTempTest, WithoutAnAddressDoesNotTakeAnotherDevice) {
  SimulatedBus bus;
  bus.add(address_of(2, 0x01));
  DallasTemp sensor(bus, "s1", "Sensor 1", 0, 12, 5);
  uint32_t now_ms = 0;
  run(sensor, now_ms, 5000);
  EXPECT_EQ(sensor.address(), 0u);
}

class DallasTempEventTest : public ::testing::Test {
 protected:
  void SetUp() override { init_events(); }  // Event levels are only assigned here

  static bool raised(EVENTS_ENUM_TYPE event) { return get_event_pointer(event)->state == EVENT_STATE_ACTIVE_LATCHED; }
};

TEST_F(DallasTempEventTest, DisturbedReadingsRaiseAWarningThatStays) {
  SimulatedBus bus;
  bus.add(address_of(1));
  DallasTemp sensor(bus, "s3", "Sensor 3", address_of(1), 12, 5, 3);
  uint32_t now_ms = 0;
  float celsius;
  run(sensor, now_ms, 5000);
  EXPECT_FALSE(raised(EVENT_DALLAS_TEMP_ERROR));

  bus.stuck_low = true;
  run(sensor, now_ms, 5000);
  EXPECT_FALSE(sensor.temperature(celsius));
  EXPECT_TRUE(raised(EVENT_DALLAS_TEMP_ERROR));
  EXPECT_FALSE(raised(EVENT_ONEWIRE_BUS_ERROR));
  EXPECT_EQ(get_event_pointer(EVENT_DALLAS_TEMP_ERROR)->data, 3);
  EXPECT_EQ(get_event_level(EVENT_DALLAS_TEMP_ERROR), EVENT_LEVEL_WARNING);
  EXPECT_EQ(get_emulator_status(), EMULATOR_STATUS::STATUS_WARNING);

  bus.stuck_low = false;
  run(sensor, now_ms, 20000);
  EXPECT_TRUE(sensor.temperature(celsius));
  clear_event(EVENT_DALLAS_TEMP_ERROR);  // which leaves a latched event as it is
  EXPECT_TRUE(raised(EVENT_DALLAS_TEMP_ERROR));
  EXPECT_EQ(get_event_pointer(EVENT_DALLAS_TEMP_ERROR)->occurences, 1);
}

TEST_F(DallasTempEventTest, ARestartWhileMeasuringRaisesTheSameWarning) {
  SimulatedBus bus;
  SimulatedSensor& device = bus.add(address_of(1));
  DallasTemp sensor(bus, "s1", "Sensor 1", device.address, 12, 60);
  for (uint32_t now_ms = 0; now_ms < 5000; now_ms++) {
    if (sensor.update(now_ms)) {
      device.power_up();
    }
  }
  EXPECT_TRUE(raised(EVENT_DALLAS_TEMP_ERROR));
  EXPECT_FALSE(raised(EVENT_ONEWIRE_BUS_ERROR));
}

TEST_F(DallasTempEventTest, ABusHeldLowRaisesAWarningThatStays) {
  for (uint64_t address : {address_of(1), (uint64_t)0}) {
    reset_all_events();
    SimulatedBus bus;
    bus.add(address_of(1));
    DallasTemp sensor(bus, "s1", "Sensor 1", address, 12, 5);
    uint32_t now_ms = 0;
    float celsius;
    run(sensor, now_ms, 5000);
    ASSERT_TRUE(sensor.temperature(celsius));
    EXPECT_FALSE(raised(EVENT_ONEWIRE_BUS_ERROR));

    now_ms += 500;  // so that the short comes while the sensor converts
    run(sensor, now_ms, 100);
    bus.shorted = true;
    run(sensor, now_ms, 5000);
    EXPECT_FALSE(sensor.temperature(celsius));
    EXPECT_TRUE(raised(EVENT_ONEWIRE_BUS_ERROR));
    EXPECT_FALSE(raised(EVENT_DALLAS_TEMP_ERROR));
    EXPECT_EQ(get_event_pointer(EVENT_ONEWIRE_BUS_ERROR)->data, bus.pin);
    EXPECT_EQ(get_event_level(EVENT_ONEWIRE_BUS_ERROR), EVENT_LEVEL_WARNING);

    bus.shorted = false;
    run(sensor, now_ms, 20000);
    EXPECT_TRUE(sensor.temperature(celsius));
    clear_event(EVENT_ONEWIRE_BUS_ERROR);
    EXPECT_TRUE(raised(EVENT_ONEWIRE_BUS_ERROR));
  }
}

TEST_F(DallasTempEventTest, ASensorThatStopsAnsweringRaisesAWarningThatStays) {
  const struct {
    uint64_t address;
    bool has_company;  // of a device that still answers the reset pulse
  } cases[] = {{address_of(1), false}, {address_of(1), true}, {0, false}};
  for (const auto& test_case : cases) {
    reset_all_events();
    SimulatedBus bus;
    bus.add(address_of(1));
    if (test_case.has_company) {
      bus.add(address_of(2));
    }
    DallasTemp sensor(bus, "s2", "Sensor 2", test_case.address, 12, 5, 2);
    uint32_t now_ms = 0;
    float celsius;
    run(sensor, now_ms, 5000);
    ASSERT_TRUE(sensor.temperature(celsius));
    EXPECT_FALSE(raised(EVENT_DALLAS_TEMP_ERROR));

    bus.remove(address_of(1));
    run(sensor, now_ms, 5000);
    EXPECT_FALSE(sensor.temperature(celsius));
    EXPECT_TRUE(raised(EVENT_DALLAS_TEMP_ERROR));
    EXPECT_FALSE(raised(EVENT_ONEWIRE_BUS_ERROR));
    EXPECT_EQ(get_event_pointer(EVENT_DALLAS_TEMP_ERROR)->data, 2);

    reset_all_events();  // too early
    run(sensor, now_ms, 5000);
    EXPECT_TRUE(raised(EVENT_DALLAS_TEMP_ERROR));

    bus.add(address_of(1));
    run(sensor, now_ms, 20000);
    EXPECT_TRUE(sensor.temperature(celsius));
    EXPECT_TRUE(raised(EVENT_DALLAS_TEMP_ERROR));
  }
}

// Neither a sensor that has not answered since boot or cannot be told apart, nor a reading that works
// when repeated
TEST_F(DallasTempEventTest, OtherFailuresRaiseNothing) {
  SimulatedBus bus;
  DallasTemp with_address(bus, "s1", "Sensor 1", address_of(1), 12, 5);
  DallasTemp without_address(bus, "s2", "Sensor 2", 0, 12, 5);
  uint32_t now_ms = 0;
  float celsius;
  run(with_address, now_ms, 10000);  // nothing on the bus
  run(without_address, now_ms, 10000);
  bus.add(address_of(2, 0x01));  // not a temperature sensor
  run(with_address, now_ms, 10000);
  run(without_address, now_ms, 10000);
  bus.add(address_of(3));  // several devices
  run(without_address, now_ms, 10000);
  EXPECT_FALSE(with_address.temperature(celsius));
  EXPECT_FALSE(without_address.temperature(celsius));

  bus.add(address_of(1));
  bus.disturb_read_bit = 5;
  run(with_address, now_ms, 10000);
  EXPECT_TRUE(with_address.temperature(celsius));
  EXPECT_FALSE(raised(EVENT_DALLAS_TEMP_ERROR));
  EXPECT_FALSE(raised(EVENT_ONEWIRE_BUS_ERROR));
}

// "Clear all events" does not hide a fault that is still there
TEST_F(DallasTempEventTest, ComesBackWhenItIsClearedTooEarly) {
  SimulatedBus bus;
  bus.add(address_of(1));
  bus.shorted = true;
  DallasTemp sensor(bus, "s1", "Sensor 1", address_of(1), 12, 5);
  uint32_t now_ms = 0;
  run(sensor, now_ms, 5000);
  EXPECT_TRUE(raised(EVENT_ONEWIRE_BUS_ERROR));
  reset_all_events();
  EXPECT_FALSE(raised(EVENT_ONEWIRE_BUS_ERROR));
  run(sensor, now_ms, 5000);
  EXPECT_TRUE(raised(EVENT_ONEWIRE_BUS_ERROR));

  bus.shorted = false;
  run(sensor, now_ms, 5000);
  reset_all_events();
  run(sensor, now_ms, 20000);
  EXPECT_FALSE(raised(EVENT_ONEWIRE_BUS_ERROR));
}

TEST_F(DallasTempEventTest, TheMessagesSendTheUserToTheCablingAndTheLogs) {
  for (EVENTS_ENUM_TYPE event : {EVENT_ONEWIRE_BUS_ERROR, EVENT_DALLAS_TEMP_ERROR}) {
    const std::string message = get_event_message_string(event).c_str();
    EXPECT_NE(message.find("Check cabling and logs for more information"), std::string::npos) << message;
  }
}

// Receivers are built against these numbers, so none may be one that already means something else
TEST(DallasTempEspNow, FrameTypeAndKeysAreItsOwn) {
  EXPECT_EQ(ESPNOW_FRAME_TEMPERATURE, 0x06);
  const uint8_t keys[] = {ESPNOW_KEY_TEMP_SENSOR_INDEX, ESPNOW_KEY_TEMP_SENSOR_TOTAL,   ESPNOW_KEY_TEMP_SENSOR_ID,
                          ESPNOW_KEY_TEMP_SENSOR_NAME,  ESPNOW_KEY_TEMP_SENSOR_ADDRESS, ESPNOW_KEY_TEMP_SENSOR_C};
  std::set<uint8_t> seen;
  for (uint8_t key : keys) {
    EXPECT_TRUE(seen.insert(key).second) << (int)key;
    // Clear of the installation's keys below, and of the ones reserved for private forks above
    EXPECT_GT(key, ESPNOW_KEY_AGG_LIMITING_FACTOR);
    EXPECT_LT(key, 0xF0);
  }
}
