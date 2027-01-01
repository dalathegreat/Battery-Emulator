#include <HardwareSerial.h>
#include <gtest/gtest.h>

#include <map>
#include <set>
#include <string>
#include <vector>

#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/devboard/dallas_temp/temperature_source.h"
#include "../Software/src/inverter/BYD-MODBUS.h"
#include "../Software/src/inverter/FERROAMP-CAN.h"
#include "../Software/src/inverter/GROWATT-HV-CAN.h"
#include "../Software/src/inverter/GROWATT-WIT-CAN.h"
#include "../Software/src/inverter/PYLON-CAN.h"
#include "../Software/src/inverter/PYLON-LV-RS485.h"
#include "../Software/src/inverter/SOLXPOW-CAN.h"
#include "fake_dallas_temp.h"

void clear_transmitted_frames();
const std::vector<CAN_frame>& get_transmitted_frames();

/* A temperature sensor picked in the settings stands in for a temperature that an inverter asks for and no battery
   reports. Everything an inverter is sent is compared with and without one, so that the sensor shows up where it
   should and nowhere else: the temperatures the inverter protects the battery by stay the battery's. */
namespace {

constexpr int16_t BATTERY_MIN_dC = 113;
constexpr int16_t BATTERY_MAX_dC = 234;

class TemperatureSourceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    datalayer.aggregate.temperature_min_dC = BATTERY_MIN_dC;
    datalayer.aggregate.temperature_max_dC = BATTERY_MAX_dC;
    datalayer.battery.info.chemistry = battery_chemistry_enum::NMC;
  }
  void TearDown() override { set_temperature_sources("", ""); }

  FakeDallasTemp sensor{"rack"};
};

// --- The source itself ---

TEST_F(TemperatureSourceTest, IsTheBatteryUnlessASensorIsPicked) {
  sensor.reads(35.5);
  EXPECT_EQ(inverter_temperature_dC(BATTERY_MAX_dC), BATTERY_MAX_dC);

  set_temperature_sources("rack", "");
  EXPECT_EQ(inverter_temperature_dC(BATTERY_MAX_dC), 355);
}

TEST_F(TemperatureSourceTest, IsRoundedToATenthOfADegree) {
  set_temperature_sources("rack", "");
  for (const auto& [celsius, dC] : std::vector<std::pair<float, int16_t>>{
           {23.4375f, 234}, {23.5f, 235}, {-0.0625f, -1}, {-10.125f, -101}, {-55.0f, -550}, {125.0f, 1250}}) {
    sensor.reads(celsius);
    EXPECT_EQ(inverter_temperature_dC(BATTERY_MAX_dC), dC) << celsius;
  }
}

TEST_F(TemperatureSourceTest, FallsBackToTheBatteryWhileTheSensorFails) {
  set_temperature_sources("rack", "");
  EXPECT_EQ(inverter_temperature_dC(BATTERY_MAX_dC), BATTERY_MAX_dC) << "before the first reading";
  sensor.reads(35.5);
  EXPECT_EQ(inverter_temperature_dC(BATTERY_MAX_dC), 355);
  sensor.fails();
  EXPECT_EQ(inverter_temperature_dC(BATTERY_MAX_dC), BATTERY_MAX_dC) << "while it does not answer";
  sensor.reads(36);
  EXPECT_EQ(inverter_temperature_dC(BATTERY_MAX_dC), 360) << "once it works again";
}

TEST_F(TemperatureSourceTest, FallsBackToTheBatteryWithoutThePort) {
  sensor.reads(35.5);
  set_temperature_sources("gone", "gone");
  int16_t temperature_dC;
  EXPECT_EQ(inverter_temperature_dC(BATTERY_MAX_dC), BATTERY_MAX_dC);
  EXPECT_FALSE(qnhck_sensor_temperature_dC(temperature_dC));
}

TEST_F(TemperatureSourceTest, IsPickedForTheInverterAndTheCurrentSensorSeparately) {
  FakeDallasTemp clamp("clamp");
  sensor.reads(35.5);
  clamp.reads(-3);
  int16_t temperature_dC;

  set_temperature_sources("rack", "clamp");
  EXPECT_EQ(inverter_temperature_dC(BATTERY_MAX_dC), 355);
  ASSERT_TRUE(qnhck_sensor_temperature_dC(temperature_dC));
  EXPECT_EQ(temperature_dC, -30);

  set_temperature_sources("", "clamp");
  EXPECT_FALSE(inverter_sensor_temperature_dC(temperature_dC));
  EXPECT_TRUE(qnhck_sensor_temperature_dC(temperature_dC));
}

// --- Fronius, over Modbus ---

class BydModbusProbe : public BydModbusInverter {
 public:
  using BydModbusInverter::mbPV;
};

// The registers an inverter would read
std::map<uint16_t, uint16_t> fronius_registers() {
  BydModbusProbe inverter;
  inverter.update_values();
  return inverter.mbPV;
}

TEST_F(TemperatureSourceTest, FroniusGetsItAsTheAmbientTemperature) {
  sensor.reads(35.5);
  const std::map<uint16_t, uint16_t> before = fronius_registers();
  EXPECT_EQ(before.at(322), BATTERY_MAX_dC);

  set_temperature_sources("rack", "");
  std::map<uint16_t, uint16_t> after = fronius_registers();
  EXPECT_EQ(after.at(322), 355);
  after[322] = BATTERY_MAX_dC;
  EXPECT_EQ(after, before);

  sensor.fails();
  EXPECT_EQ(fronius_registers()[322], BATTERY_MAX_dC);
}

TEST_F(TemperatureSourceTest, FroniusNeverGetsLessThanMinus9FromASensor) {
  set_temperature_sources("rack", "");
  for (const auto& [celsius, dC] : std::vector<std::pair<float, int16_t>>{
           {-8.9375f, -89}, {-9, -90}, {-9.125f, -90}, {-15, -90}, {-20, -90}, {-25, -90}, {-55, -90}}) {
    sensor.reads(celsius);
    EXPECT_EQ((int16_t)fronius_registers()[322], dC) << celsius;
  }
}

TEST_F(TemperatureSourceTest, FroniusKeepsTheCapOfTheBatterysTemperature) {
  for (const char* id : {"", "rack"}) {  // which has no reading
    set_temperature_sources(id, "");
    datalayer.aggregate.temperature_max_dC = -150;
    EXPECT_EQ((int16_t)fronius_registers()[322], -90);
    datalayer.aggregate.temperature_max_dC = -250;  // as before, a faulty reading rather than the weather
    EXPECT_EQ((int16_t)fronius_registers()[322], -250);
  }
}

TEST_F(TemperatureSourceTest, FroniusGetsItUncappedWithAnLfpBattery) {
  datalayer.battery.info.chemistry = battery_chemistry_enum::LFP;
  set_temperature_sources("rack", "");
  sensor.reads(-15);
  EXPECT_EQ((int16_t)fronius_registers()[322], -150);
}

// --- Inverters on CAN ---

struct FrameByte {
  uint32_t id;
  int byte;
  bool operator<(const FrameByte& other) const { return std::tie(id, byte) < std::tie(other.id, other.byte); }
  bool operator==(const FrameByte& other) const { return id == other.id && byte == other.byte; }
};

void PrintTo(const FrameByte& at, std::ostream* os) {
  *os << "0x" << std::hex << at.id << std::dec << "[" << at.byte << "]";
}

// The bytes of every frame that an inverter gets in its first seconds, by the last one with each ID
template <typename Inverter>
std::map<FrameByte, uint8_t> sent_to() {
  Inverter inverter;
  inverter.setup();
  inverter.update_values();
  clear_transmitted_frames();
  // What makes them talk: a Pylontech request for the system data, and the heartbeat of the two Growatts
  for (uint32_t id : {0x4200, 0x3010, 0x1AB5D0C1}) {
    CAN_frame request = {.FD = false, .ext_ID = true, .DLC = 8, .ID = id, .data = {0}};
    inverter.map_can_frame_to_variable(request);
  }
  for (unsigned long now = 0; now <= 5000; now += 10) {
    inverter.transmit_can(now);
  }
  std::map<FrameByte, uint8_t> sent;
  for (const CAN_frame& frame : get_transmitted_frames()) {
    for (int i = 0; i < 8; i++) {
      sent[{frame.ID, i}] = frame.data.u8[i];
    }
  }
  return sent;
}

class CanTemperatureSourceTest : public TemperatureSourceTest {
 protected:
  // Checks that the 16 bits with their high byte at the first place and their low byte at the second follow the sensor,
  // and are what `raw` makes of its temperature, or of the battery's without one. Nothing else may change.
  template <typename Inverter>
  void expect_sensor_only_at(std::vector<std::pair<FrameByte, FrameByte>> places, int16_t battery_dC,
                             uint16_t (*raw)(int16_t dC)) {
    const auto value = [&](std::map<FrameByte, uint8_t> sent, const std::pair<FrameByte, FrameByte>& place) {
      return (uint16_t)(sent.at(place.first) << 8 | sent.at(place.second));
    };
    const std::map<FrameByte, uint8_t> before = sent_to<Inverter>();
    std::set<FrameByte> expected;
    for (const auto& place : places) {
      EXPECT_EQ(value(before, place), raw(battery_dC));
      expected.insert({place.first, place.second});
    }

    // Both bytes differ from the battery's with all of these, whatever the offset
    set_temperature_sources("rack", "");
    for (float celsius : {-40.0f, 71.5f}) {
      sensor.reads(celsius);
      const std::map<FrameByte, uint8_t> after = sent_to<Inverter>();
      std::set<FrameByte> changed;
      ASSERT_EQ(after.size(), before.size());
      for (const auto& [at, byte] : after) {
        if (byte != before.at(at)) {
          changed.insert(at);
        }
      }
      EXPECT_EQ(changed, expected) << celsius;
      for (const auto& place : places) {
        EXPECT_EQ(value(after, place), raw(celsius * 10)) << celsius;
      }
    }

    sensor.fails();
    EXPECT_EQ(sent_to<Inverter>(), before);
  }
};

uint16_t offset_100C(int16_t dC) {
  return dC + 1000;
}

TEST_F(CanTemperatureSourceTest, GrowattHvGetsItAsTheMainControlUnitTemperature) {
  expect_sensor_only_at<GrowattHvInverter>({{{0x3150, 2}, {0x3150, 3}}}, BATTERY_MAX_dC,
                                           [](int16_t dC) { return (uint16_t)dC; });
}

// Which has always been given the lowest temperature of the battery here
TEST_F(CanTemperatureSourceTest, GrowattWitGetsItAsTheEnvironmentTemperature) {
  expect_sensor_only_at<GrowattWitInverter>({{{0x1ACDFFF3, 7}, {0x1ACDFFF3, 6}}}, BATTERY_MIN_dC,
                                            [](int16_t dC) { return (uint16_t)(dC + 400); });
}

TEST_F(CanTemperatureSourceTest, GrowattWitGetsNoneBelowMinus40) {
  set_temperature_sources("rack", "");
  sensor.reads(-55);
  std::map<FrameByte, uint8_t> sent = sent_to<GrowattWitInverter>();
  EXPECT_EQ(sent.at({0x1ACDFFF3, 6}), 0);
  EXPECT_EQ(sent.at({0x1ACDFFF3, 7}), 0);
}

TEST_F(CanTemperatureSourceTest, PylontechHvGetsItAsTheBmsTemperature) {
  expect_sensor_only_at<PylonInverter>({{{0x4210, 4}, {0x4210, 5}}}, BATTERY_MAX_dC, offset_100C);
}

TEST_F(CanTemperatureSourceTest, FerroampGetsItAsTheBmsTemperatureInBothFrames) {
  expect_sensor_only_at<FerroampCanInverter>({{{0x4211, 5}, {0x4211, 4}}, {{0x42C1, 1}, {0x42C1, 0}}}, BATTERY_MAX_dC,
                                             offset_100C);
}

TEST_F(CanTemperatureSourceTest, SolxpowGetsItAsTheBmsTemperature) {
  expect_sensor_only_at<SolxpowInverter>({{{0x4210, 5}, {0x4210, 4}}}, BATTERY_MAX_dC, offset_100C);
}

// --- Pylontech LV, over RS485 ---

// The answer to a request for the analog data
std::string pylontech_lv_answer() {
  Serial2.tx_buffer.clear();
  PylonLV485InverterProtocol inverter;
  inverter.update_values();
  Serial2.rx_buffer = "~200246610000FDAB\r";
  inverter.receive();
  std::string answer = Serial2.tx_buffer;
  Serial2.rx_buffer.clear();
  Serial2.tx_buffer.clear();
  return answer.size() == 116 ? answer.substr(13, 98) : "";  // without the header and the checksum
}

TEST_F(TemperatureSourceTest, PylontechLvGetsItAsTheBmsTemperature) {
  sensor.reads(-40);
  const std::string before = pylontech_lv_answer();
  ASSERT_NE(before, "");

  set_temperature_sources("rack", "");
  std::string expected = before;
  for (size_t bms_temperature : {78u, 82u, 90u}) {                            // average, highest and lowest, in 0.1 K
    EXPECT_EQ(before.substr(bms_temperature, 4), "0B95") << bms_temperature;  // 2731 + 234
    expected.replace(bms_temperature, 4, "091B");                             // 2731 - 400
  }
  EXPECT_EQ(pylontech_lv_answer(), expected);

  sensor.fails();
  EXPECT_EQ(pylontech_lv_answer(), before);
}

}  // namespace
