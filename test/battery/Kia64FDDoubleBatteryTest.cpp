#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <string>

#include "../../Software/src/battery/KIA-64FD-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"
#include "../../Software/src/devboard/mqtt/mqtt.h"
#include "../../Software/src/lib/bblanchon-ArduinoJson/ArduinoJson.h"

namespace {

class TestableKia64FDBattery : public Kia64FDBattery {
 public:
  using Kia64FDBattery::handle_pid;
  using Kia64FDBattery::Kia64FDBattery;
};

class BatteryWithoutContactorTemperature : public TestableKia64FDBattery {
 public:
  bool supports_contactor_temperature() override { return false; }
};

// Independent CRC-16/XMODEM implementation used to build valid test frames.
uint16_t test_crc16_step(uint16_t crc, uint8_t b) {
  crc ^= static_cast<uint16_t>(b) << 8;
  for (int i = 0; i < 8; i++) {
    crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
  }
  return crc;
}

// Writes a valid little-endian CRC into data[0..1] of a 32 byte 0x215 frame.
void apply_valid_crc(CAN_frame& frame) {
  uint16_t crc = 0;
  for (int i = 2; i < 32; i++) {
    crc = test_crc16_step(crc, frame.data.u8[i]);
  }
  crc = test_crc16_step(crc, 0x15);  // CAN ID 0x215, low byte
  crc = test_crc16_step(crc, 0x02);  // CAN ID 0x215, high byte
  crc ^= 0x9F5B;
  frame.data.u8[0] = crc & 0xFF;
  frame.data.u8[1] = crc >> 8;
}

// Builds a CAN_frame from raw bytes (32 bytes expected).
CAN_frame frame_from_bytes(const uint8_t (&bytes)[32]) {
  CAN_frame frame = {};
  frame.ID = 0x215;
  frame.DLC = 32;
  std::memcpy(frame.data.u8, bytes, 32);
  return frame;
}

// One 0x215 cell-voltage frame: mux 0x01, batch starting at cell 1, one little-endian mV value.
// 32 bytes with a valid CRC, as the BMS sends it.
CAN_frame cell_frame(uint16_t mv) {
  CAN_frame frame = {};
  frame.ID = 0x215;
  frame.DLC = 32;
  frame.data.u8[3] = 0x01;
  frame.data.u8[4] = 0x01;
  frame.data.u8[5] = mv & 0xFF;
  frame.data.u8[6] = mv >> 8;
  apply_valid_crc(frame);
  return frame;
}

void reset_cells() {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery2.status = DATALAYER_BATTERY_STATUS_TYPE{};
}

// Captured from a real pack (counter 0x13, mux 0x01, cells 14-26).
const uint8_t kValidFrame[32] = {0x2b, 0x56, 0x13, 0x01, 0x1b, 0xed, 0x0d, 0xf0, 0x0d, 0xf0, 0x0d,
                                 0xf0, 0x0d, 0xf0, 0x0d, 0xf0, 0x0d, 0xef, 0x0d, 0xf0, 0x0d, 0xf0,
                                 0x0d, 0xef, 0x0d, 0xf0, 0x0d, 0xf0, 0x0d, 0xf0, 0x0d, 0x00};

// Same frame with the first voltage byte corrupted (0xed -> 0xe1), CRC bytes untouched.
const uint8_t kCorruptFrame[32] = {0x2b, 0x56, 0x13, 0x01, 0x1b, 0xe1, 0x0d, 0xf0, 0x0d, 0xf0, 0x0d,
                                   0xf0, 0x0d, 0xf0, 0x0d, 0xf0, 0x0d, 0xef, 0x0d, 0xf0, 0x0d, 0xf0,
                                   0x0d, 0xef, 0x0d, 0xf0, 0x0d, 0xf0, 0x0d, 0xf0, 0x0d, 0x00};

}  // namespace

TEST(Kia64FDInsulationTest, DecodesCapturedDIDValueAsKiloohmsAndUsesSharedStatus) {
  reset_cells();
  set_millis64(100000);
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  TestableKia64FDBattery battery;
  uint8_t data[59] = {};
  data[57] = 0x0b;
  data[58] = 0xb8;

  battery.handle_pid(0x0101, 0, data, sizeof(data));

  EXPECT_TRUE(battery.supports_insulation_resistance());
  EXPECT_TRUE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 3000);
  EXPECT_NE(battery.get_main_status_extra_html().str().find("Isolation resistance: 3000 kOhm"), std::string::npos);
}

TEST(Kia64FDInsulationTest, RejectsShortAndUnrelatedDiagnosticValues) {
  reset_cells();
  TestableKia64FDBattery battery;
  datalayer.battery.status.insulation_resistance_kOhm = 4321;
  datalayer.battery.status.insulation_resistance_available = true;
  uint8_t data[59] = {};
  data[57] = 0x0b;
  data[58] = 0xb8;

  battery.handle_pid(0x0102, 0, data, sizeof(data));
  EXPECT_TRUE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 4321);

  battery.handle_pid(0x0101, 0, data, sizeof(data) - 1);
  EXPECT_FALSE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 4321);
}

TEST(Kia64FDInsulationTest, ExpiresValueAfterTheExistingCANAliveWindow) {
  reset_cells();
  set_millis64(100000);
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  TestableKia64FDBattery battery;
  uint8_t data[59] = {};
  data[57] = 0x0b;
  data[58] = 0xb8;
  battery.handle_pid(0x0101, 0, data, sizeof(data));
  ASSERT_TRUE(datalayer.battery.status.insulation_resistance_available);

  set_millis64(100000 + (static_cast<uint64_t>(CAN_STILL_ALIVE) * 1000u) - 1u);
  battery.update_values();
  EXPECT_TRUE(datalayer.battery.status.insulation_resistance_available);

  set_millis64(100000 + (static_cast<uint64_t>(CAN_STILL_ALIVE) * 1000u));
  battery.update_values();
  EXPECT_FALSE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 3000);
}

TEST(Kia64FDInsulationTest, IsolatesValuesAndAvailabilityAcrossBatteriesOneThroughThree) {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery2.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery3.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  datalayer.battery2.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  datalayer.battery3.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  set_millis64(100000);

  TestableKia64FDBattery first;
  TestableKia64FDBattery second(&datalayer.battery2, CAN_Interface::CANFD_NATIVE);
  TestableKia64FDBattery third(&datalayer.battery3, CAN_Interface::CANFD_NATIVE);
  uint8_t first_data[59] = {};
  uint8_t second_data[59] = {};
  uint8_t third_data[59] = {};
  first_data[57] = 0x0b;
  first_data[58] = 0xb8;  // 3000 kOhm
  second_data[57] = 0x0f;
  second_data[58] = 0xa0;  // 4000 kOhm
  third_data[57] = 0x13;
  third_data[58] = 0x88;  // 5000 kOhm

  first.handle_pid(0x0101, 0, first_data, sizeof(first_data));
  first.update_values();
  EXPECT_TRUE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 3000);
  EXPECT_FALSE(datalayer.battery2.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery2.status.insulation_resistance_kOhm, 0);
  EXPECT_FALSE(datalayer.battery3.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery3.status.insulation_resistance_kOhm, 0);

  second.handle_pid(0x0101, 0, second_data, sizeof(second_data));
  second.update_values();
  EXPECT_TRUE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 3000);
  EXPECT_TRUE(datalayer.battery2.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery2.status.insulation_resistance_kOhm, 4000);
  EXPECT_FALSE(datalayer.battery3.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery3.status.insulation_resistance_kOhm, 0);

  third.handle_pid(0x0101, 0, third_data, sizeof(third_data));
  third.update_values();
  EXPECT_TRUE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 3000);
  EXPECT_TRUE(datalayer.battery2.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery2.status.insulation_resistance_kOhm, 4000);
  EXPECT_TRUE(datalayer.battery3.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery3.status.insulation_resistance_kOhm, 5000);

  uint8_t short_data[58] = {};
  second.handle_pid(0x0101, 0, short_data, sizeof(short_data));
  EXPECT_TRUE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 3000);
  EXPECT_FALSE(datalayer.battery2.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery2.status.insulation_resistance_kOhm, 4000);
  EXPECT_TRUE(datalayer.battery3.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery3.status.insulation_resistance_kOhm, 5000);

  const uint32_t max_age_ms = static_cast<uint32_t>(CAN_STILL_ALIVE) * 1000u;
  set_millis64(100000 + max_age_ms - 1u);
  second.handle_pid(0x0101, 0, second_data, sizeof(second_data));
  third.handle_pid(0x0101, 0, third_data, sizeof(third_data));
  first.update_values();
  second.update_values();
  third.update_values();
  EXPECT_TRUE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_TRUE(datalayer.battery2.status.insulation_resistance_available);
  EXPECT_TRUE(datalayer.battery3.status.insulation_resistance_available);

  set_millis64(100000 + max_age_ms);
  first.update_values();
  second.update_values();
  third.update_values();
  EXPECT_FALSE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 3000);
  EXPECT_TRUE(datalayer.battery2.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery2.status.insulation_resistance_kOhm, 4000);
  EXPECT_TRUE(datalayer.battery3.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery3.status.insulation_resistance_kOhm, 5000);
  set_millis64(0);
}

TEST(Kia64FDTemperatureTest, DecodesSignedValuesAndKeepsManagementMode) {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  set_millis64(100000);
  TestableKia64FDBattery battery;
  uint8_t data[24] = {0x17, 0xf8, 0x19, 0x00, 0xe1, 0x00, 0xdc, 0x00, 0x00, 0x00, 0x00, 0x00,
                      0x00, 0x00, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0b, 0x00, 0xea, 0x00};

  battery.handle_pid(0x0106, 0, data, sizeof(data));
  battery.update_values();

  const String details = battery.get_uds_info_html();
  EXPECT_NE(details.str().find("Temperature, water cooler inlet: -31 &deg;C"), std::string::npos);
  EXPECT_NE(details.str().find("Contactor temperature: 22 &deg;C"), std::string::npos);
  EXPECT_NE(details.str().find("Batterymanagement mode: 42"), std::string::npos);
  EXPECT_NE(battery.get_main_status_extra_html().str().find("Contactor temperature: 22 &deg;C"), std::string::npos);
  set_millis64(0);
}

TEST(Kia64FDTemperatureTest, HandlesPositiveAndNegativeContactorValues) {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  set_millis64(100000);
  TestableKia64FDBattery battery;
  uint8_t data[21] = {};
  data[4] = 0x15;
  data[20] = 0x0f;  // DID 0106 payload byte 20 in the checked-in Kia64 UDS capture

  battery.handle_pid(0x0106, 0, data, sizeof(data));
  battery.update_values();

  String details = battery.get_uds_info_html();
  EXPECT_NE(details.str().find("Temperature, water cooler inlet: 21 &deg;C"), std::string::npos);
  EXPECT_NE(details.str().find("Contactor temperature: 30 &deg;C"), std::string::npos);
  EXPECT_NE(battery.get_main_status_extra_html().str().find("Contactor temperature: 30 &deg;C"), std::string::npos);

  data[20] = 0xf6;
  battery.handle_pid(0x0106, 0, data, sizeof(data));
  battery.update_values();
  details = battery.get_uds_info_html();
  EXPECT_NE(details.str().find("Contactor temperature: -20 &deg;C"), std::string::npos);
  EXPECT_NE(battery.get_main_status_extra_html().str().find("Contactor temperature: -20 &deg;C"), std::string::npos);
  set_millis64(0);
}

TEST(Kia64FDTemperatureTest, ShortPayloadDoesNotOverwritePriorValues) {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  set_millis64(100000);
  TestableKia64FDBattery battery;
  uint8_t complete_data[21] = {};
  complete_data[4] = 0x05;
  complete_data[14] = 0x12;
  complete_data[20] = 0x0a;
  uint8_t general_data[59] = {};
  general_data[22] = 0x04;
  general_data[57] = 0x0b;
  general_data[58] = 0xb8;
  uint8_t heater_data[24] = {};
  heater_data[23] = 0x09;
  battery.handle_pid(0x0101, 0, general_data, sizeof(general_data));
  battery.handle_pid(0x0105, 0, heater_data, sizeof(heater_data));
  battery.handle_pid(0x0106, 0, complete_data, sizeof(complete_data));
  battery.update_values();

  uint8_t short_data[15] = {};
  short_data[14] = 0x34;
  battery.handle_pid(0x0106, 0, short_data, sizeof(short_data));
  battery.update_values();

  const String details = battery.get_uds_info_html();
  EXPECT_NE(details.str().find("Temperature, water inlet: 4 &deg;C"), std::string::npos);
  EXPECT_NE(details.str().find("Temperature, heater: 9 &deg;C"), std::string::npos);
  EXPECT_NE(details.str().find("Temperature, water cooler inlet: 5 &deg;C"), std::string::npos);
  EXPECT_NE(details.str().find("Contactor temperature: unavailable"), std::string::npos);
  EXPECT_EQ(details.str().find("Contactor temperature: 20 &deg;C"), std::string::npos);
  EXPECT_NE(details.str().find("Batterymanagement mode: 52"), std::string::npos);
  const String card = battery.get_main_status_extra_html();
  EXPECT_NE(card.str().find("Contactor temperature: unavailable"), std::string::npos);
  EXPECT_EQ(card.str().find("Contactor temperature: 20 &deg;C"), std::string::npos);
  set_millis64(0);
}

TEST(Kia64FDTemperatureTest, CopiesContactorTemperatureToCommonDataLayerInDeciCelsius) {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery.status.temperature_contactor = 987;
  datalayer.battery.status.temperature_contactor_valid = false;
  TestableKia64FDBattery battery;
  uint8_t data[21] = {};
  data[20] = 0x0b;

  battery.handle_pid(0x0106, 0, data, sizeof(data));
  battery.update_values();

  EXPECT_TRUE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_EQ(datalayer.battery.status.temperature_contactor, 220);
}

TEST(Kia64FDTemperatureTest, AcceptsZeroDegreesAsAValidMeasurement) {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  TestableKia64FDBattery battery;
  uint8_t data[21] = {};
  data[20] = 0x00;

  battery.handle_pid(0x0106, 0, data, sizeof(data));
  battery.update_values();

  EXPECT_TRUE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_EQ(datalayer.battery.status.temperature_contactor, 0);
}

TEST(Kia64FDTemperatureTest, MissingOrShortReadingIsInvalidAndCanLossClearsAvailability) {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  TestableKia64FDBattery battery;

  battery.update_values();
  EXPECT_FALSE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_NE(battery.get_main_status_extra_html().str().find("Contactor temperature: unavailable"), std::string::npos);
  EXPECT_EQ(battery.get_main_status_extra_html().str().find("Contactor temperature: 0 &deg;C"), std::string::npos);
  EXPECT_NE(battery.get_uds_info_html().str().find("Contactor temperature: unavailable"), std::string::npos);

  uint8_t data[21] = {};
  data[20] = 0x0b;
  battery.handle_pid(0x0106, 0, data, sizeof(data));
  battery.update_values();
  ASSERT_TRUE(datalayer.battery.status.temperature_contactor_valid);

  uint8_t short_data[20] = {};
  battery.handle_pid(0x0106, 0, short_data, sizeof(short_data));
  battery.update_values();
  EXPECT_FALSE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_EQ(datalayer.battery.status.temperature_contactor, 0);

  battery.handle_pid(0x0106, 0, data, sizeof(data));
  battery.update_values();
  ASSERT_TRUE(datalayer.battery.status.temperature_contactor_valid);
  battery.handle_pid(0x0106, 0, nullptr, 0);
  battery.update_values();
  EXPECT_FALSE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_EQ(datalayer.battery.status.temperature_contactor, 0);

  datalayer.battery.status.CAN_battery_still_alive = 0;
  datalayer.battery.status.temperature_contactor = 220;
  battery.update_values();
  EXPECT_FALSE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_EQ(datalayer.battery.status.temperature_contactor, 0);

  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  battery.update_values();
  EXPECT_FALSE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_EQ(datalayer.battery.status.temperature_contactor, 0);
}

TEST(Kia64FDTemperatureTest, ReadingExpiresAfterTheExistingCANAliveWindow) {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  TestableKia64FDBattery battery;
  uint8_t data[21] = {};
  data[20] = 0x0b;

  set_millis64(100000);
  battery.handle_pid(0x0106, 0, data, sizeof(data));
  battery.update_values();
  ASSERT_TRUE(datalayer.battery.status.temperature_contactor_valid);

  set_millis64(100000 + (static_cast<uint64_t>(CAN_STILL_ALIVE) * 1000u) - 1u);
  battery.update_values();
  EXPECT_TRUE(datalayer.battery.status.temperature_contactor_valid);

  set_millis64(100000 + (static_cast<uint64_t>(CAN_STILL_ALIVE) * 1000u));
  battery.update_values();
  EXPECT_FALSE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_EQ(datalayer.battery.status.temperature_contactor, 0);
  EXPECT_NE(battery.get_main_status_extra_html().str().find("Contactor temperature: unavailable"), std::string::npos);
  EXPECT_EQ(battery.get_main_status_extra_html().str().find("Contactor temperature: 22 &deg;C"), std::string::npos);
  EXPECT_NE(battery.get_uds_info_html().str().find("Contactor temperature: unavailable"), std::string::npos);
  EXPECT_EQ(battery.get_uds_info_html().str().find("Contactor temperature: 22 &deg;C"), std::string::npos);

  // Ordinary CAN traffic can recover the pack-alive counter, but only a new complete
  // DID response may make this individual measurement valid again.
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  battery.update_values();
  EXPECT_FALSE(datalayer.battery.status.temperature_contactor_valid);

  data[20] = 0x0c;
  battery.handle_pid(0x0106, 0, data, sizeof(data));
  battery.update_values();
  EXPECT_TRUE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_EQ(datalayer.battery.status.temperature_contactor, 240);
  EXPECT_NE(battery.get_main_status_extra_html().str().find("Contactor temperature: 24 &deg;C"), std::string::npos);
  set_millis64(0);
}

TEST(Kia64FDTemperatureTest, ContactorTemperatureRemainsIsolatedForBatteriesOneThroughThree) {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery2.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery3.status = DATALAYER_BATTERY_STATUS_TYPE{};
  TestableKia64FDBattery first;
  TestableKia64FDBattery second(&datalayer.battery2, CAN_Interface::CANFD_NATIVE);
  TestableKia64FDBattery third(&datalayer.battery3, CAN_Interface::CANFD_NATIVE);
  uint8_t first_data[21] = {};
  uint8_t second_data[21] = {};
  uint8_t third_data[21] = {};
  first_data[20] = 0x0b;
  second_data[20] = 0x0c;
  third_data[20] = 0x0d;

  first.handle_pid(0x0106, 0, first_data, sizeof(first_data));
  second.handle_pid(0x0106, 0, second_data, sizeof(second_data));
  third.handle_pid(0x0106, 0, third_data, sizeof(third_data));
  first.update_values();
  second.update_values();
  third.update_values();

  EXPECT_EQ(datalayer.battery.status.temperature_contactor, 220);
  EXPECT_EQ(datalayer.battery2.status.temperature_contactor, 240);
  EXPECT_EQ(datalayer.battery3.status.temperature_contactor, 260);
  EXPECT_TRUE(datalayer.battery.status.temperature_contactor_valid);
  EXPECT_TRUE(datalayer.battery2.status.temperature_contactor_valid);
  EXPECT_TRUE(datalayer.battery3.status.temperature_contactor_valid);
}

TEST(MqttContactorTemperatureTest, PublishesNumericCelsiusWhenValid) {
  JsonDocument doc;
  mqtt_detail::set_contactor_temperature_attribute(doc, 220, true);
  char payload[64] = {};

  ASSERT_TRUE(doc["temperature_contactor"].is<float>());
  EXPECT_FLOAT_EQ(doc["temperature_contactor"].as<float>(), 22.0f);
  serializeJson(doc, payload, sizeof(payload));
  EXPECT_NE(std::string(payload).find("\"temperature_contactor\":"), std::string::npos);
  EXPECT_EQ(std::string(payload).find("null"), std::string::npos);
}

TEST(MqttContactorTemperatureTest, DiscoveryIsLimitedToBatteriesWithTheCapability) {
  TestableKia64FDBattery kia;
  BatteryWithoutContactorTemperature unsupported_battery;
  bool (*discovery_condition)(Battery*) = mqtt_detail::supports_contactor_temperature<Battery>;

  EXPECT_TRUE(discovery_condition(&kia));
  EXPECT_FALSE(discovery_condition(&unsupported_battery));
  EXPECT_FALSE(discovery_condition(nullptr));
}

TEST(MqttContactorTemperatureTest, PublishesZeroAsNumericWhenItIsValid) {
  JsonDocument doc;
  mqtt_detail::set_contactor_temperature_attribute(doc, 0, true);

  ASSERT_TRUE(doc["temperature_contactor"].is<float>());
  EXPECT_FLOAT_EQ(doc["temperature_contactor"].as<float>(), 0.0f);
}

TEST(MqttContactorTemperatureTest, PublishesJsonNullWhenInvalid) {
  JsonDocument doc;
  mqtt_detail::set_contactor_temperature_attribute(doc, 220, false);
  char payload[64] = {};

  ASSERT_TRUE(doc["temperature_contactor"].isNull());
  serializeJson(doc, payload, sizeof(payload));
  EXPECT_STREQ(payload, "{\"temperature_contactor\":null}");
}

TEST(MqttContactorTemperatureTest, SerializesEachBatteryTemperatureIndependently) {
  DATALAYER_BATTERY_STATUS_TYPE statuses[3] = {};
  statuses[0].temperature_contactor = 220;
  statuses[1].temperature_contactor = 240;
  statuses[2].temperature_contactor = 260;
  for (auto& status : statuses) {
    status.temperature_contactor_valid = true;
  }
  JsonDocument docs[3];

  for (size_t i = 0; i < 3; ++i) {
    int16_t temperature_dC;
    bool valid;
    get_contactor_temperature_data(statuses[i], temperature_dC, valid);
    mqtt_detail::set_contactor_temperature_attribute(docs[i], temperature_dC, valid);
  }

  EXPECT_FLOAT_EQ(docs[0]["temperature_contactor"].as<float>(), 22.0f);
  EXPECT_FLOAT_EQ(docs[1]["temperature_contactor"].as<float>(), 24.0f);
  EXPECT_FLOAT_EQ(docs[2]["temperature_contactor"].as<float>(), 26.0f);
}

TEST(Kia64FDDoubleBatteryTest, SecondBatteryCellVoltagesLandInItsOwnDatalayer) {
  reset_cells();
  Kia64FDBattery second(&datalayer.battery2, CAN_Interface::CANFD_NATIVE);

  second.handle_incoming_can_frame(cell_frame(3692));
  second.update_values();

  EXPECT_EQ(datalayer.battery2.status.cell_voltages_mV[0], 3692);
  EXPECT_EQ(datalayer.battery2.status.cell_max_voltage_mV, 3692);
  EXPECT_EQ(datalayer.battery2.status.cell_min_voltage_mV, 3692);

  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[0], 0);
}

TEST(Kia64FDDoubleBatteryTest, FirstBatteryStillWritesThePrimaryDatalayer) {
  reset_cells();
  Kia64FDBattery first(&datalayer.battery, CAN_Interface::CAN_NATIVE);

  first.handle_incoming_can_frame(cell_frame(3701));
  first.update_values();

  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[0], 3701);
  EXPECT_EQ(datalayer.battery.status.cell_max_voltage_mV, 3701);
  EXPECT_EQ(datalayer.battery2.status.cell_voltages_mV[0], 0);
}

TEST(Kia64FDCrcTest, ValidFrameIsAcceptedAndParsed) {
  reset_cells();
  Kia64FDBattery battery(&datalayer.battery, CAN_Interface::CAN_NATIVE);

  battery.handle_incoming_can_frame(frame_from_bytes(kValidFrame));

  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 0u);
  // Start cell is 0x1b = 27 (1-based) -> index 26; first value is 0x0ded = 3565 mV
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[26], 0x0ded);
  // Second value 0x0df0 = 3568 mV
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[27], 0x0df0);
}

TEST(Kia64FDCrcTest, CorruptFrameIsRejectedAndIncrementsErrorCounter) {
  reset_cells();
  Kia64FDBattery battery(&datalayer.battery, CAN_Interface::CAN_NATIVE);

  battery.handle_incoming_can_frame(frame_from_bytes(kCorruptFrame));

  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 1u);
  // Nothing from the corrupt frame may reach the datalayer
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[26], 0);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[27], 0);
}

TEST(Kia64FDCrcTest, EachCorruptFrameIncrementsErrorCounterOnce) {
  reset_cells();
  Kia64FDBattery battery(&datalayer.battery, CAN_Interface::CAN_NATIVE);

  battery.handle_incoming_can_frame(frame_from_bytes(kCorruptFrame));
  battery.handle_incoming_can_frame(frame_from_bytes(kCorruptFrame));
  battery.handle_incoming_can_frame(frame_from_bytes(kValidFrame));

  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 2u);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[26], 0x0ded);
}

TEST(Kia64FDCrcTest, CorruptCrcBytesAreRejected) {
  reset_cells();
  Kia64FDBattery battery(&datalayer.battery, CAN_Interface::CAN_NATIVE);

  CAN_frame frame = frame_from_bytes(kValidFrame);
  frame.data.u8[0] ^= 0x01;  // flip one bit in the CRC itself
  battery.handle_incoming_can_frame(frame);

  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 1u);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[26], 0);
}

TEST(Kia64FDCrcTest, SingleBitFlipInEveryByteIsDetected) {
  Kia64FDBattery battery(&datalayer.battery, CAN_Interface::CAN_NATIVE);

  for (int byte = 0; byte < 32; byte++) {
    for (int bit = 0; bit < 8; bit++) {
      reset_cells();
      CAN_frame frame = frame_from_bytes(kValidFrame);
      frame.data.u8[byte] ^= (1 << bit);
      battery.handle_incoming_can_frame(frame);
      EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 1u) << "byte " << byte << " bit " << bit;
    }
  }
}

TEST(Kia64FDCrcTest, WrongLengthFrameIsRejected) {
  reset_cells();
  Kia64FDBattery battery(&datalayer.battery, CAN_Interface::CAN_NATIVE);

  CAN_frame frame = frame_from_bytes(kValidFrame);
  frame.DLC = 8;
  battery.handle_incoming_can_frame(frame);

  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 1u);
}
