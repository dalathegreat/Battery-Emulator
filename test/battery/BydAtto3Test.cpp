#include <gtest/gtest.h>
#include <limits>

#include "../../Software/src/battery/BATTERIES.h"
#include "../../Software/src/battery/BYD-ATTO-3-BATTERY.h"
#include "../../Software/src/datalayer/battery_aggregate.h"
#include "../../Software/src/datalayer/datalayer.h"
#include "../../Software/src/datalayer/datalayer_extended.h"
#include "../../Software/src/devboard/utils/events.h"

#include "Arduino.h"

// File-scope in the .cpp, no header. Lets tests build frames the driver will accept.
extern uint8_t computeBydChecksum(const uint8_t* u8);

namespace {

CAN_frame byd_frame(uint32_t id, std::initializer_list<uint8_t> bytes) {
  CAN_frame frame = {};
  frame.DLC = 8;
  frame.ID = id;
  uint8_t i = 0;
  for (uint8_t b : bytes) {
    if (i >= 8) {
      break;
    }
    frame.data.u8[i++] = b;
  }
  return frame;
}

CAN_frame uds_reply(std::initializer_list<uint8_t> bytes) {
  return byd_frame(0x7EF, bytes);
}

// Builds a frame from the first 7 bytes, computing byte 7 the way the BMS does.
CAN_frame byd_checksummed_frame(uint32_t id, std::initializer_list<uint8_t> first7bytes) {
  CAN_frame frame = byd_frame(id, first7bytes);
  frame.data.u8[7] = computeBydChecksum(frame.data.u8);
  return frame;
}

// Same with a bad checksum. Payload must differ from the previous decode, or acceptance and
// rejection look identical.
CAN_frame byd_corrupt_frame(uint32_t id, std::initializer_list<uint8_t> first7bytes) {
  CAN_frame frame = byd_frame(id, first7bytes);
  frame.data.u8[7] = (uint8_t)(computeBydChecksum(frame.data.u8) ^ 0xFF);
  return frame;
}

// Clears the shared global datalayer between tests, so none sees values left by another.
void reset_byd_state() {
  datalayer.battery.status = DATALAYER_BATTERY_STATUS_TYPE{};
  datalayer.battery_settings.max_user_set_charge_dA = 300;
  datalayer_extended.bydAtto3.chargePower = 0;
  datalayer_extended.bydAtto3.dischargePower = 0;
  datalayer_extended.bydAtto3.SOC_dashboard = 0;
  datalayer_extended.bydAtto3.SOC_highprec = 0;
  datalayer_extended.bydAtto3.BMS_min_temp_module_number = 0;
  datalayer_extended.bydAtto3.BMS_max_temp_module_number = 0;
  datalayer_extended.bydAtto3.pack_voltage_dV = 0;
  datalayer_extended.bydAtto3.keep_iso_disabled = false;
  datalayer_extended.bydAtto3.iso_command_status = 0;
  datalayer_extended.bydAtto3.iso_measurement_active = false;
  datalayer_extended.bydAtto3.balance_timer_auto_read = false;
}

// Coldest sensor 9 at 8C, hottest sensor 1 at 24C, SOC 99.2%, average 16C.
CAN_frame temperature_frame() {
  return byd_checksummed_frame(0x447, {0x09, 0x30, 0x01, 0x40, 0xE0, 0x03, 0x38});
}

// Discharge 285.5kW (b0:b1 = 0x0B27), charge 131.1kW (b2:b3 = 0x051F).
CAN_frame power_limit_frame() {
  return byd_checksummed_frame(0x345, {0x27, 0x0B, 0x1F, 0x05, 0x00, 0x00, 0x00});
}

// 0x35E b0 bit7 = isolation measurement running: 0x01 disabled, 0x81 re-armed.
CAN_frame iso_measurement_frame(bool active) {
  return byd_checksummed_frame(0x35E, {(uint8_t)(active ? 0x81 : 0x01), 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
}

// 0x344 carries contactor feedback; receiving it is what marks the BMS alive.
CAN_frame contactor_feedback_frame(uint8_t mode) {
  return byd_checksummed_frame(0x344, {mode, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
}

}  // namespace

// Captured open/precharge/closed samples decode in tenths of a volt, including the low byte.
TEST(BydAtto3Tests, DecodesCapturedHvBusVoltagesAndZero) {
  reset_byd_state();
  set_millis64(1000);
  BydAttoBattery battery;
  battery.setup();
  const struct {
    CAN_frame frame;
    uint16_t expected_dV;
  } samples[] = {
      {byd_frame(0x35E, {0x01, 0x00, 0xB8, 0x40, 0x00, 0x00, 0x00, 0x06}), 64},
      {byd_frame(0x35E, {0x01, 0x00, 0x5C, 0x97, 0x00, 0x00, 0x00, 0x0B}), 151},
      {byd_frame(0x35E, {0x01, 0x00, 0x60, 0x3C, 0x06, 0x00, 0x00, 0x5C}), 1596},
      {byd_frame(0x35E, {0x01, 0x00, 0x60, 0x35, 0x10, 0x00, 0x00, 0x59}), 4149},
      {byd_frame(0x35E, {0x01, 0x00, 0x60, 0xAD, 0x10, 0x00, 0x00, 0xE1}), 4269},
      {byd_checksummed_frame(0x35E, {0x01, 0, 0, 0, 0, 0, 0}), 0},
  };
  for (const auto& sample : samples) {
    SCOPED_TRACE(sample.expected_dV);
    battery.handle_incoming_can_frame(sample.frame);
    battery.update_values();
    EXPECT_TRUE(datalayer_extended.bydAtto3.hv_bus_voltage_valid);
    EXPECT_EQ(datalayer_extended.bydAtto3.hv_bus_voltage_dV, sample.expected_dV);
  }
}

// HV bus voltage is published and displayed for each valid sample,
// including zero volts.
TEST(BydAtto3Tests, PublishesAndDisplaysHvBusVoltage) {
  reset_byd_state();
  set_millis64(0);
  BydAttoBattery battery;
  battery.setup();
  battery.handle_incoming_can_frame(byd_checksummed_frame(0x444, {0xA2, 0x01, 0x88, 0x13, 0x64, 0x50, 0x00}));
  battery.update_values();
  EXPECT_FALSE(datalayer_extended.bydAtto3.hv_bus_voltage_valid);
  EXPECT_NE(
      std::string(battery.get_status_renderer().get_status_html().c_str()).find("HV bus voltage: Not received</h4>"),
      std::string::npos);

  const struct {
    uint8_t low;
    uint8_t high;
    uint16_t expected_dV;
    const char* expected_display;
  } samples[] = {
      {0x00, 0x00, 0, "0.0 V"},      {0x60, 0x00, 96, "9.6 V"},     {0x2B, 0x07, 1835, "183.5 V"},
      {0x01, 0x10, 4097, "409.7 V"}, {0x60, 0x10, 4192, "419.2 V"},
  };
  uint32_t now = 1;
  for (const auto& sample : samples) {
    SCOPED_TRACE(sample.expected_dV);
    set_millis64(now);
    battery.handle_incoming_can_frame(byd_checksummed_frame(0x35E, {0x01, 0, 0x60, sample.low, sample.high, 0, 0}));
    battery.update_values();
    EXPECT_TRUE(datalayer_extended.bydAtto3.hv_bus_voltage_valid);
    EXPECT_EQ(datalayer_extended.bydAtto3.hv_bus_voltage_dV, sample.expected_dV);
    EXPECT_EQ(datalayer_extended.bydAtto3.pack_voltage_dV, 4180);
    const std::string expected = std::string("HV bus voltage: ") + sample.expected_display + "</h4>";
    EXPECT_NE(std::string(battery.get_status_renderer().get_status_html().c_str()).find(expected), std::string::npos);
    now += 100;
  }
  set_millis64(0);
}

// Invalid frames neither overwrite a reading nor keep stale voltage visible on the advanced page.
TEST(BydAtto3Tests, ExpiresHvBusVoltageWithoutValidFramesAndRecovers) {
  reset_byd_state();
  set_millis64(1000);
  BydAttoBattery battery;
  battery.setup();
  battery.handle_incoming_can_frame(byd_checksummed_frame(0x35E, {0x01, 0, 0x60, 0x60, 0x10, 0, 0}));

  set_millis64(3999);
  battery.handle_incoming_can_frame(byd_corrupt_frame(0x35E, {0x01, 0, 0x60, 0x60, 0, 0, 0}));
  battery.update_values();
  EXPECT_TRUE(datalayer_extended.bydAtto3.hv_bus_voltage_valid);
  EXPECT_EQ(datalayer_extended.bydAtto3.hv_bus_voltage_dV, 4192);

  set_millis64(4000);
  battery.handle_incoming_can_frame(byd_corrupt_frame(0x35E, {0x01, 0, 0x60, 0x60, 0, 0, 0}));
  battery.update_values();
  EXPECT_FALSE(datalayer_extended.bydAtto3.hv_bus_voltage_valid);
  EXPECT_EQ(datalayer_extended.bydAtto3.hv_bus_voltage_dV, 4192);
  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 2);
  EXPECT_NE(
      std::string(battery.get_status_renderer().get_status_html().c_str()).find("HV bus voltage: Not received</h4>"),
      std::string::npos);

  set_millis64(4100);
  battery.handle_incoming_can_frame(byd_checksummed_frame(0x35E, {0x01, 0, 0x60, 0x2B, 0x07, 0, 0}));
  battery.update_values();
  EXPECT_TRUE(datalayer_extended.bydAtto3.hv_bus_voltage_valid);
  EXPECT_EQ(datalayer_extended.bydAtto3.hv_bus_voltage_dV, 1835);
  set_millis64(0);
}

// Separate battery instances retain their own readings and freshness when the 32-bit clock wraps.
TEST(BydAtto3Tests, KeepsHvBusVoltageIndependentAcrossBatteriesAndMillisWrap) {
  reset_byd_state();
  datalayer_extended.bydAtto3_2 = DATALAYER_INFO_BYDATTO3{};
  BydAttoBattery first;
  BydAttoBattery second(&datalayer.battery2, &datalayer_extended.bydAtto3_2, CAN_ADDON_MCP2515);
  first.setup();
  second.setup();
  const uint64_t start = std::numeric_limits<uint32_t>::max() - 1000;
  set_millis64(start);
  first.handle_incoming_can_frame(byd_checksummed_frame(0x35E, {0x01, 0, 0x60, 0x60, 0, 0, 0}));
  first.update_values();
  second.update_values();
  EXPECT_TRUE(datalayer_extended.bydAtto3.hv_bus_voltage_valid);
  EXPECT_FALSE(datalayer_extended.bydAtto3_2.hv_bus_voltage_valid);

  set_millis64(start + 200);
  second.handle_incoming_can_frame(byd_checksummed_frame(0x35E, {0x01, 0, 0x60, 0x60, 0x10, 0, 0}));
  set_millis64(start + 3000);
  first.update_values();
  second.update_values();
  EXPECT_FALSE(datalayer_extended.bydAtto3.hv_bus_voltage_valid);
  EXPECT_TRUE(datalayer_extended.bydAtto3_2.hv_bus_voltage_valid);
  EXPECT_EQ(datalayer_extended.bydAtto3.hv_bus_voltage_dV, 96);
  EXPECT_EQ(datalayer_extended.bydAtto3_2.hv_bus_voltage_dV, 4192);
  EXPECT_NE(std::string(second.get_status_renderer().get_status_html().c_str()).find("HV bus voltage: 419.2 V</h4>"),
            std::string::npos);
  set_millis64(0);
}

TEST(BydAtto3BalanceApiTests, RejectsUnconfiguredBatteryIndices) {
  user_selected_battery_type = BatteryType::BydAtto3;
  battery = new BydAttoBattery();
  battery2 = new BydAttoBattery();

  EXPECT_TRUE(byd_cell_balance_times_available(0));
  EXPECT_FALSE(byd_cell_balance_times_available(1));
  EXPECT_FALSE(byd_cell_balance_times_available(2));

  user_selected_second_battery = true;
  EXPECT_TRUE(byd_cell_balance_times_available(1));

  delete battery;
  battery = nullptr;
  delete battery2;
  battery2 = nullptr;
  // These are process-wide globals; leaving them set would leak into every later test.
  user_selected_second_battery = false;
  user_selected_battery_type = BatteryType::None;
}

TEST(BydAtto3Tests, ShouldDecode0x345PowerLimitsAndRejectBadChecksum) {
  reset_byd_state();
  auto battery = new BydAttoBattery();
  battery->setup();

  battery->handle_incoming_can_frame(power_limit_frame());
  battery->update_values();

  EXPECT_EQ(datalayer_extended.bydAtto3.dischargePower, 2855);
  EXPECT_EQ(datalayer_extended.bydAtto3.chargePower, 1311);
  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 0);

  // 100 / 200 with a bad checksum: a gate failing open would show those instead of 2855 / 1311.
  battery->handle_incoming_can_frame(byd_corrupt_frame(0x345, {0x64, 0x00, 0xC8, 0x00, 0x00, 0x00, 0x00}));
  battery->update_values();

  EXPECT_EQ(datalayer_extended.bydAtto3.dischargePower, 2855);
  EXPECT_EQ(datalayer_extended.bydAtto3.chargePower, 1311);
  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 1);

  // Same payload, valid checksum: accepted, so the checksum caused the rejection above.
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x345, {0x64, 0x00, 0xC8, 0x00, 0x00, 0x00, 0x00}));
  battery->update_values();

  EXPECT_EQ(datalayer_extended.bydAtto3.dischargePower, 100);
  EXPECT_EQ(datalayer_extended.bydAtto3.chargePower, 200);
}

TEST(BydAtto3Tests, ShouldDecode0x447TemperaturesSensorNumbersAndHighPrecisionSoc) {
  reset_byd_state();
  auto battery = new BydAttoBattery();
  battery->setup();

  battery->handle_incoming_can_frame(temperature_frame());
  battery->update_values();

  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_min_temp_module_number, 9);
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_max_temp_module_number, 1);
  EXPECT_EQ(datalayer.battery.status.temperature_min_dC, 80);   // 8C
  EXPECT_EQ(datalayer.battery.status.temperature_max_dC, 240);  // 24C
  EXPECT_EQ(datalayer.battery.status.real_soc, 9920);           // 99.2%, scaled by 100
  EXPECT_EQ(datalayer_extended.bydAtto3.SOC_highprec, 992);
  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 0);

  // Sensor 1 at 40C / sensor 2 at 56C / SOC 25.6%, all materially different, with a bad checksum.
  battery->handle_incoming_can_frame(byd_corrupt_frame(0x447, {0x01, 0x50, 0x02, 0x68, 0x00, 0x01, 0x50}));
  battery->update_values();

  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_min_temp_module_number, 9);
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_max_temp_module_number, 1);
  EXPECT_EQ(datalayer.battery.status.temperature_min_dC, 80);
  EXPECT_EQ(datalayer.battery.status.temperature_max_dC, 240);
  EXPECT_EQ(datalayer.battery.status.real_soc, 9920);
  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 1);
}

// 0C is a real reading, not a missing one: it must replace the previous temperatures.
TEST(BydAtto3Tests, PublishesZeroDegreeTemperatures) {
  reset_byd_state();
  auto battery = new BydAttoBattery();
  battery->setup();

  // Nothing is published before the first temperature frame
  datalayer.battery.status.temperature_min_dC = 123;
  datalayer.battery.status.temperature_max_dC = 123;
  battery->update_values();
  EXPECT_EQ(datalayer.battery.status.temperature_min_dC, 123);
  EXPECT_EQ(datalayer.battery.status.temperature_max_dC, 123);

  battery->handle_incoming_can_frame(temperature_frame());
  battery->update_values();

  // Coldest 0C, hottest 5C
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x447, {0x09, 0x28, 0x01, 0x2D, 0xE0, 0x03, 0x2A}));
  battery->update_values();
  EXPECT_EQ(datalayer.battery.status.temperature_min_dC, 0);
  EXPECT_EQ(datalayer.battery.status.temperature_max_dC, 50);

  // Coldest -4C, hottest 0C
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x447, {0x09, 0x24, 0x01, 0x28, 0xE0, 0x03, 0x26}));
  battery->update_values();
  EXPECT_EQ(datalayer.battery.status.temperature_min_dC, -40);
  EXPECT_EQ(datalayer.battery.status.temperature_max_dC, 0);
}

TEST(BydAtto3Tests, ShouldDecode0x444WholePercentSocAndRejectBadChecksum) {
  reset_byd_state();
  auto battery = new BydAttoBattery();
  battery->setup();

  // b0/b1 = whole-volt voltage (420V), b2:b3 = current (offset 5000, here 0A), b4 = SOH (93%),
  // b5 = whole-percent SOC (31%)
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x444, {0xA4, 0x01, 0x88, 0x13, 0x5D, 0x1F, 0x00}));
  battery->update_values();

  EXPECT_EQ(datalayer_extended.bydAtto3.SOC_dashboard, 31);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9300);
  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 0);

  // SOH 50% / SOC 80%, both materially different, with a bad checksum.
  battery->handle_incoming_can_frame(byd_corrupt_frame(0x444, {0xA4, 0x01, 0x88, 0x13, 0x32, 0x50, 0x00}));
  battery->update_values();

  EXPECT_EQ(datalayer_extended.bydAtto3.SOC_dashboard, 31);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9300);
  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 1);
}

TEST(BydAtto3Tests, ShouldPrefer0x438VoltageWhenItAgreesWith0x444) {
  reset_byd_state();
  auto battery = new BydAttoBattery();
  battery->setup();

  // Atto payload: 0x444 says 420V whole-volt, 0x438 says 4203 dV. Real captures peak at 8 dV apart.
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x444, {0xA4, 0x01, 0x88, 0x13, 0x5D, 0x1F, 0x00}));
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x438, {0x55, 0x55, 0x01, 0xD6, 0x47, 0x6B, 0x10}));
  battery->update_values();

  EXPECT_EQ(datalayer.battery.status.voltage_dV, 4203);
  EXPECT_EQ(datalayer_extended.bydAtto3.pack_voltage_dV, 4203);
  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 0);
}

TEST(BydAtto3Tests, ShouldFallBackTo0x444WhenPackDoesNotCarryVoltageIn0x438) {
  reset_byd_state();
  auto battery = new BydAttoBattery();
  battery->setup();

  // Real 142S VM7 payloads. b5:b6 there is not voltage and decodes to 36352 dV (3635.2V), which
  // used to win over 0x444 and trip EVENT_BATTERY_OVERVOLTAGE.
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x444, {0xD2, 0x01, 0x88, 0x13, 0x64, 0x1C, 0x4E}));
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x438, {0x55, 0x55, 0x05, 0xFF, 0x00, 0x00, 0x8E}));
  battery->update_values();

  EXPECT_EQ(datalayer.battery.status.voltage_dV, 4660);
  // The detail page must show the resolved voltage too, not the rejected 0x438 value.
  EXPECT_EQ(datalayer_extended.bydAtto3.pack_voltage_dV, 4660);
  // A rejected pack family is not a bus error.
  EXPECT_EQ(datalayer.battery.status.CAN_error_counter, 0);
}

TEST(BydAtto3Tests, ShouldIgnore0x438UntilAReference0x444HasArrived) {
  reset_byd_state();
  auto battery = new BydAttoBattery();
  battery->setup();

  // No 0x444 yet, so there is nothing to cross-check against and 0x438 must not be adopted.
  const uint16_t initial_voltage_dV = datalayer.battery.status.voltage_dV;
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x438, {0x55, 0x55, 0x05, 0xFF, 0x00, 0x00, 0x8E}));
  battery->update_values();

  EXPECT_EQ(datalayer.battery.status.voltage_dV, initial_voltage_dV);

  // Once the reference arrives, the same 0x438 is judged and rejected.
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x444, {0xD2, 0x01, 0x88, 0x13, 0x64, 0x1C, 0x4E}));
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x438, {0x55, 0x55, 0x05, 0xFF, 0x00, 0x00, 0x8E}));
  battery->update_values();

  EXPECT_EQ(datalayer.battery.status.voltage_dV, 4660);
}

TEST(BydAtto3Tests, ShouldStopTrusting0x438OnceItDivergesFrom0x444) {
  reset_byd_state();
  auto battery = new BydAttoBattery();
  battery->setup();

  battery->handle_incoming_can_frame(byd_checksummed_frame(0x444, {0xA4, 0x01, 0x88, 0x13, 0x5D, 0x1F, 0x00}));
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x438, {0x55, 0x55, 0x01, 0xD6, 0x47, 0x6B, 0x10}));
  battery->update_values();

  EXPECT_EQ(datalayer.battery.status.voltage_dV, 4203);

  // 0x438 now reads 4260 dV against 420V, 60 dV apart and past the tolerance. No stale value latches.
  battery->handle_incoming_can_frame(byd_checksummed_frame(0x438, {0x55, 0x55, 0x01, 0xD6, 0x47, 0xA4, 0x10}));
  battery->update_values();

  EXPECT_EQ(datalayer.battery.status.voltage_dV, 4200);
  EXPECT_EQ(datalayer_extended.bydAtto3.pack_voltage_dV, 4200);
}

// The monitor re-arms ~30s after a contactor open, with the BMS never restarting.
TEST(BydAtto3Tests, ShouldReDisableIsolationMonitorWhenItRearmsWithoutABmsRestart) {
  reset_byd_state();
  set_millis64(10000);
  auto battery = new BydAttoBattery();
  battery->setup();

  // Come alive with the setting off, so the BMS-start edge arms nothing and cannot fire again.
  battery->handle_incoming_can_frame(contactor_feedback_frame(0x84));
  battery->handle_incoming_can_frame(iso_measurement_frame(false));
  battery->update_values();
  EXPECT_EQ(datalayer_extended.bydAtto3.iso_command_status, 0);

  datalayer_extended.bydAtto3.keep_iso_disabled = true;

  // A contactor cycle keeps the BMS alive, so the 0x35E edge is the only report of the re-arm.
  set_millis64(60000);
  battery->handle_incoming_can_frame(contactor_feedback_frame(0x84));
  battery->handle_incoming_can_frame(iso_measurement_frame(true));
  battery->update_values();
  EXPECT_EQ(datalayer_extended.bydAtto3.iso_command_status, 1);
}

// Without a running monitor 0x43A still reports a healthy looking figure, which must not be published.
TEST(BydAtto3Tests, PublishesInsulationOnlyWhileTheMonitorMeasures) {
  reset_byd_state();
  datalayer.battery.status.insulation_resistance_available = false;
  BydAttoBattery battery;
  battery.setup();
  const auto& available = datalayer.battery.status.insulation_resistance_available;
  const auto receive = [&](uint32_t ms, uint16_t ohm_per_volt) {
    set_millis64(ms);
    battery.handle_incoming_can_frame(byd_checksummed_frame(
        0x43A, {0x7E, 0x0A, (uint8_t)(ohm_per_volt & 0xFF), (uint8_t)(ohm_per_volt >> 8), 0x33, 0x77, 0x8D}));
    battery.update_values();
  };

  // DM packs never send 0x35E, so nothing says their reading is not real
  receive(1000, 540);
  EXPECT_TRUE(available);

  battery.handle_incoming_can_frame(iso_measurement_frame(false));
  receive(2000, 7414);
  EXPECT_FALSE(available);
  EXPECT_FALSE(datalayer_extended.bydAtto3.insulation_valid);

  // The reading lags the monitor coming back on
  battery.handle_incoming_can_frame(iso_measurement_frame(true));
  receive(20000, 7414);
  EXPECT_FALSE(available);
  battery.handle_incoming_can_frame(iso_measurement_frame(true));
  receive(33000, 540);
  EXPECT_TRUE(available);
  EXPECT_TRUE(datalayer_extended.bydAtto3.insulation_valid);
  EXPECT_EQ(datalayer_extended.bydAtto3.insulation_ohm_per_volt, 540);
}

// 0 or 1 DTC fits in one ISO-TP single frame, with no first frame to start reassembly.
TEST(BydAtto3Tests, ShouldParseSingleFrameDtcRepliesForZeroAndOneCode) {
  reset_byd_state();
  set_millis64(5000);
  auto battery = new BydAttoBattery();
  battery->setup();
  datalayer.battery.dtc = DATALAYER_BATTERY_DTC_TYPE{};
  datalayer.battery.dtc.dtc_count = 5;
  datalayer.battery.dtc.dtc_read_failed = true;
  datalayer_extended.bydAtto3.dtc_read_in_progress = true;

  // The BMS sends responsePending before every DTC reply; it is neither the answer nor a
  // SecurityAccess rejection.
  battery->handle_incoming_can_frame(uds_reply({0x03, 0x7F, 0x19, 0x78, 0xAA, 0xAA, 0xAA, 0xAA}));
  EXPECT_EQ(datalayer.battery.dtc.dtc_count, 5);
  EXPECT_TRUE(datalayer_extended.bydAtto3.dtc_read_in_progress);

  battery->handle_incoming_can_frame(uds_reply({0x07, 0x59, 0x02, 0x09, 0xC1, 0x41, 0x00, 0x09}));
  EXPECT_EQ(datalayer.battery.dtc.dtc_count, 1);
  EXPECT_EQ(datalayer.battery.dtc.dtc_codes[0], 0xC14100u);
  EXPECT_EQ(datalayer.battery.dtc.dtc_status[0], 0x09);
  EXPECT_FALSE(datalayer.battery.dtc.dtc_read_failed);
  EXPECT_FALSE(datalayer_extended.bydAtto3.dtc_read_in_progress);
  EXPECT_EQ(datalayer.battery.dtc.dtc_last_read_millis, 5000u);

  battery->handle_incoming_can_frame(uds_reply({0x03, 0x59, 0x02, 0x09, 0xAA, 0xAA, 0xAA, 0xAA}));
  EXPECT_EQ(datalayer.battery.dtc.dtc_count, 0);
  EXPECT_FALSE(datalayer.battery.dtc.dtc_read_failed);

  battery->update_values();
  EXPECT_EQ(datalayer_extended.bydAtto3.servicemode, 0);

  delete battery;
}

class BydAtto3BalanceTimeTest : public testing::Test {
 protected:
  void SetUp() override {
    reset_byd_state();
    datalayer.battery.info.number_of_cells = 0;
    battery = new BydAttoBattery();
    battery->setup();
  }

  void TearDown() override { delete battery; }

  BydAttoBattery* battery = nullptr;
};

TEST_F(BydAtto3BalanceTimeTest, RejectsScanUntilCellCountIsKnown) {
  EXPECT_FALSE(battery->request_cell_balance_times());
  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::NOT_READ);
}

TEST_F(BydAtto3BalanceTimeTest, ReadsMatchingDidsAndKeepsZeroDistinctFromUnread) {
  datalayer.battery.info.number_of_cells = 2;

  // DID 0x0004 (completed charges), not 0x000B (sessions entered).
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x04, 0x7B, 0x00, 0xAA, 0xAA}));
  ASSERT_TRUE(battery->request_cell_balance_times());
  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::NOT_READ);
  EXPECT_NE(battery->cell_balance_times_json().str().find("\"s\":1"), std::string::npos);

  battery->transmit_can(200);  // Cell 1, DID 0x0040.
  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::READING);

  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x41, 0xFF, 0x7F, 0xAA, 0xAA}));
  EXPECT_EQ(battery->cell_balance_times().received_cells, 0);

  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x40, 0xA4, 0x01, 0xAA, 0xAA}));
  EXPECT_EQ(battery->cell_balance_times().hours[0], 420);
  EXPECT_TRUE(battery->cell_balance_times().cell_valid(0));

  battery->transmit_can(400);  // Cell 2, DID 0x0041.
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x41, 0x00, 0x00, 0xAA, 0xAA}));

  const BydCellBalanceTimeData& result = battery->cell_balance_times();
  EXPECT_EQ(result.state, BydCellBalanceTimeState::COMPLETE);
  EXPECT_EQ(result.received_cells, 2);
  EXPECT_EQ(result.hours[1], 0);
  EXPECT_TRUE(result.cell_valid(1));
  EXPECT_EQ(result.charge_cycles, 123);
  EXPECT_TRUE(result.charge_cycles_valid);
  EXPECT_EQ(result.scan_id, 1u);
}

TEST_F(BydAtto3BalanceTimeTest, CountsCompletedChargesNotSessionsEntered) {
  datalayer.battery.info.number_of_cells = 1;

  // 0x000B counts every session entered, so it must not reach the scan result.
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x0B, 0xC7, 0x00, 0xAA, 0xAA}));
  ASSERT_TRUE(battery->request_cell_balance_times());
  battery->transmit_can(200);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x40, 0xA4, 0x01, 0xAA, 0xAA}));

  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::COMPLETE);
  EXPECT_FALSE(battery->cell_balance_times().charge_cycles_valid);
  EXPECT_EQ(battery->cell_balance_times().charge_cycles, 0);
}

TEST_F(BydAtto3BalanceTimeTest, NegativeReplyProducesUsefulPartialResult) {
  datalayer.battery.info.number_of_cells = 2;
  ASSERT_TRUE(battery->request_cell_balance_times());
  battery->transmit_can(200);

  battery->handle_incoming_can_frame(uds_reply({0x03, 0x7F, 0x22, 0x31, 0x00, 0x00, 0x00, 0x00}));
  battery->transmit_can(400);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x41, 0xDD, 0x01, 0xAA, 0xAA}));

  const BydCellBalanceTimeData& result = battery->cell_balance_times();
  EXPECT_EQ(result.state, BydCellBalanceTimeState::PARTIAL);
  EXPECT_EQ(result.received_cells, 1);
  EXPECT_FALSE(result.cell_valid(0));
  EXPECT_TRUE(result.cell_valid(1));
  EXPECT_EQ(result.hours[1], 477);
}

TEST_F(BydAtto3BalanceTimeTest, ResponsePendingDoesNotAdvanceTheCellCursor) {
  datalayer.battery.info.number_of_cells = 1;
  ASSERT_TRUE(battery->request_cell_balance_times());
  battery->transmit_can(200);

  battery->handle_incoming_can_frame(uds_reply({0x03, 0x7F, 0x22, 0x78, 0x00, 0x00, 0x00, 0x00}));
  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::READING);
  EXPECT_EQ(battery->cell_balance_times().received_cells, 0);

  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x40, 0xA4, 0x01, 0xAA, 0xAA}));
  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::COMPLETE);
  EXPECT_EQ(battery->cell_balance_times().hours[0], 420);
}

TEST_F(BydAtto3BalanceTimeTest, ResponsePendingCannotHoldTheScanOpen) {
  datalayer.battery.info.number_of_cells = 1;
  ASSERT_TRUE(battery->request_cell_balance_times());
  battery->transmit_can(200);

  battery->handle_incoming_can_frame(uds_reply({0x03, 0x7F, 0x22, 0x78, 0x00, 0x00, 0x00, 0x00}));
  // Must be past CELL_BALANCE_TIME_SCAN_TIMEOUT_MS, otherwise the scan is still legitimately open.
  battery->transmit_can(90200);

  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::FAILED);
  EXPECT_EQ(battery->cell_balance_times().scan_id, 1u);
}

TEST_F(BydAtto3BalanceTimeTest, DefersResetAndOtherDiagnosticsUntilTheBatteryTaskStartsTheScan) {
  datalayer.battery.info.number_of_cells = 1;
  ASSERT_TRUE(battery->request_cell_balance_times());
  battery->transmit_can(200);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x40, 0xA4, 0x01, 0xAA, 0xAA}));
  ASSERT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::COMPLETE);

  ASSERT_TRUE(battery->request_cell_balance_times());
  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::COMPLETE);
  EXPECT_EQ(battery->cell_balance_times().hours[0], 420);
  EXPECT_NE(battery->cell_balance_times_json().str().find("\"s\":1"), std::string::npos);

  datalayer_extended.bydAtto3.UserRequestIsoRoutineDisable = true;
  battery->update_values();
  EXPECT_TRUE(datalayer_extended.bydAtto3.UserRequestIsoRoutineDisable);

  battery->transmit_can(400);
  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::READING);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x40, 0xA5, 0x01, 0xAA, 0xAA}));
  battery->update_values();
  EXPECT_FALSE(datalayer_extended.bydAtto3.UserRequestIsoRoutineDisable);
}

TEST_F(BydAtto3BalanceTimeTest, TimesOutAfterOneRetry) {
  datalayer.battery.info.number_of_cells = 1;
  ASSERT_TRUE(battery->request_cell_balance_times());
  battery->transmit_can(200);
  battery->transmit_can(800);
  battery->transmit_can(1400);

  const BydCellBalanceTimeData& result = battery->cell_balance_times();
  EXPECT_EQ(result.state, BydCellBalanceTimeState::FAILED);
  EXPECT_EQ(result.expected_cells, 1);
  EXPECT_EQ(result.received_cells, 0);
  EXPECT_EQ(result.scan_id, 1u);
}

TEST_F(BydAtto3BalanceTimeTest, NextChargeBaselineClosesRecordAndManualReadDoesNot) {
  datalayer.battery.info.number_of_cells = 2;
  set_millis64(1000);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x04, 0x29, 0x00, 0x00, 0x00}));
  battery->set_cell_balance_automation(true);
  EXPECT_TRUE(datalayer_extended.bydAtto3.balance_timer_auto_read);

  set_millis64(2000);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x04, 0x2A, 0x00, 0x00, 0x00}));
  battery->transmit_can(2200);
  set_millis64(2200);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x40, 0x64, 0x00, 0x00, 0x00}));
  battery->transmit_can(2400);
  set_millis64(2400);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x41, 0xC8, 0x00, 0x00, 0x00}));

  String after_baseline = battery->cell_balance_times_json();
  EXPECT_NE(after_baseline.str().find("\"ac\":42"), std::string::npos);
  EXPECT_NE(after_baseline.str().find("\"h\":[]"), std::string::npos);
  EXPECT_NE(after_baseline.str().find("\"ra\":null"), std::string::npos);
  EXPECT_NE(after_baseline.str().find("\"sp\":null"), std::string::npos);  // no termination, no spread

  const uint32_t manual_time = 5UL * 3600000UL;
  ASSERT_TRUE(battery->request_cell_balance_times());
  battery->transmit_can(manual_time);
  set_millis64(manual_time);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x40, 0x69, 0x00, 0x00, 0x00}));
  battery->transmit_can(manual_time + 200);
  set_millis64(manual_time + 200);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x41, 0xC8, 0x00, 0x00, 0x00}));

  String after_manual = battery->cell_balance_times_json();
  EXPECT_NE(after_manual.str().find("\"ac\":42"), std::string::npos);
  EXPECT_NE(after_manual.str().find("\"h\":[]"), std::string::npos);
  EXPECT_NE(after_manual.str().find("\"d\":[5,0]"), std::string::npos);
  EXPECT_NE(after_manual.str().find("\"ra\":0,"), std::string::npos);

  // No timed read: the record stays open until the next completed charge.
  const uint32_t next_charge = 30UL * 3600000UL;
  battery->transmit_can(next_charge - 1000);
  EXPECT_NE(battery->cell_balance_times_json().str().find("\"ph\":3"), std::string::npos);

  set_millis64(next_charge);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x04, 0x2B, 0x00, 0x00, 0x00}));
  battery->transmit_can(next_charge + 200);
  set_millis64(next_charge + 200);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x40, 0x76, 0x00, 0x00, 0x00}));
  battery->transmit_can(next_charge + 400);
  set_millis64(next_charge + 400);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x41, 0xC8, 0x00, 0x00, 0x00}));

  String completed = battery->cell_balance_times_json();
  EXPECT_NE(completed.str().find("\"ac\":43"), std::string::npos);
  EXPECT_NE(completed.str().find("\"cy\":42"), std::string::npos);
  EXPECT_NE(completed.str().find("\"n\":1,\"d\":[18,0]"), std::string::npos);
}

TEST_F(BydAtto3BalanceTimeTest, CounterGoingBackwardsDropsRecords) {
  datalayer.battery.info.number_of_cells = 1;
  set_millis64(1000);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x04, 0x29, 0x00, 0x00, 0x00}));
  battery->set_cell_balance_automation(true);

  set_millis64(2000);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x04, 0x2A, 0x00, 0x00, 0x00}));
  battery->transmit_can(2200);
  set_millis64(2200);
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x40, 0x64, 0x00, 0x00, 0x00}));
  ASSERT_NE(battery->cell_balance_times_json().str().find("\"ac\":42"), std::string::npos);

  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x04, 0x05, 0x00, 0x00, 0x00}));
  battery->transmit_can(3000);
  String json = battery->cell_balance_times_json();
  EXPECT_NE(json.str().find("\"ac\":null"), std::string::npos);
  EXPECT_NE(json.str().find("\"ph\":1"), std::string::npos);
  EXPECT_NE(json.str().find("\"h\":[]"), std::string::npos);
}

TEST_F(BydAtto3BalanceTimeTest, DisabledAutomationTakesNoBaseline) {
  datalayer.battery.info.number_of_cells = 1;
  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x04, 0x29, 0x00, 0x00, 0x00}));
  battery->set_cell_balance_automation(true);
  battery->set_cell_balance_automation(false);

  battery->handle_incoming_can_frame(uds_reply({0x05, 0x62, 0x00, 0x04, 0x2A, 0x00, 0x00, 0x00}));
  battery->transmit_can(200);
  EXPECT_EQ(battery->cell_balance_times().state, BydCellBalanceTimeState::NOT_READ);
  EXPECT_NE(battery->cell_balance_times_json().str().find("\"ph\":0"), std::string::npos);
}

// TX frame capture injected by the emulated CAN layer (see emul/can.cpp).
void clear_transmitted_frames();
const std::vector<CAN_frame>& get_transmitted_frames();

namespace {

const uint16_t kPackVolts = 426;  // 0x441 reports pack - 1
const uint16_t kLowLink = 12;     // bytes 4-5 = 0x0C 0x00, the floating link
const uint16_t kNo441 = 0xFFFF;

const CAN_frame* last_transmitted_frame(uint32_t id) {
  const std::vector<CAN_frame>& frames = get_transmitted_frames();
  for (size_t i = frames.size(); i > 0; i--) {
    if (frames[i - 1].ID == id) {
      return &frames[i - 1];
    }
  }
  return nullptr;
}

// 0x344 b0 = contactor feedback, b1 = BMS precharge state: 0x00 open, 0x40 moving, 0x41 running.
CAN_frame contactor_state_frame(uint8_t b0, uint8_t b1) {
  return byd_checksummed_frame(0x344, {b0, b1, 0x00, 0x00, 0x00, 0x00, 0x00});
}

// 0x444 sets battery_voltage and BMS_voltage_available; without it 0x441 only ever reports the low link.
CAN_frame pack_voltage_frame() {
  return byd_checksummed_frame(
      0x444, {(uint8_t)(kPackVolts & 0xFF), (uint8_t)((kPackVolts >> 8) & 0x0F), 0x88, 0x13, 0x64, 0x50, 0x00});
}

void byd_precharge_setup() {
  init_events();
  reset_all_events();
  reset_byd_state();
  clear_transmitted_frames();
  datalayer.system.status.system_status = ACTIVE;
  datalayer.system.status.inverter_allows_contactor_closing = true;
  datalayer.system.info.equipment_stop_active = false;
}

// The RX edge stamps millis(), the ramp reads currentMillis; the test clock has to drive both.
void rx_at(BydAttoBattery* battery, const CAN_frame& frame, uint32_t ms) {
  set_millis64(ms);
  battery->handle_incoming_can_frame(frame);
}

uint16_t link_on_tick(BydAttoBattery* battery, uint32_t ms) {
  clear_transmitted_frames();
  set_millis64(ms);
  battery->transmit_can(ms);
  const CAN_frame* frame = last_transmitted_frame(0x441);
  return frame ? (uint16_t)((frame->data.u8[5] << 8) | frame->data.u8[4]) : kNo441;
}

// 0x441 is only computed once counter_100ms > 3, so run six 100ms ticks before asserting anything.
uint16_t warmup(BydAttoBattery* battery, uint8_t b0, uint8_t b1, uint32_t start_ms) {
  uint16_t link = kNo441;
  for (uint32_t i = 0; i < 6; i++) {
    const uint32_t ms = start_ms + i * 100;
    rx_at(battery, contactor_state_frame(b0, b1), ms);
    rx_at(battery, pack_voltage_frame(), ms);
    link = link_on_tick(battery, ms);
  }
  return link;
}

// Runs the contactor logic every 50ms with no current. The pack reports the given 0x344 b0, or stays silent.
void run_contactors(BydAttoBattery* battery, uint8_t b0, uint32_t from_ms, uint32_t to_ms, bool silent = false) {
  for (uint32_t ms = from_ms; ms < to_ms; ms += 50) {
    if (!silent) {
      rx_at(battery, contactor_state_frame(b0, (b0 & 0x80) ? 0x41 : 0x00), ms);
    }
    rx_at(battery, pack_voltage_frame(), ms);
    battery->transmit_can(ms);
  }
}

}  // namespace

// Rebooting into a live pack must not fake a precharge. The first 0x344 also carries b1 = 0x41, which
// looks like a precharge edge, so b0's main-closed bit has to outrank it.
TEST(BydAtto3PrechargeTests, BootIntoAClosedPackReportsPackVoltageWithoutRamping) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  EXPECT_EQ(warmup(battery, 0x84, 0x41, 0), kPackVolts - 1);

  delete battery;
}

// Boot with the pack open is also CONTACTORS_CLOSING. Uptime alone must never make the reported link live.
TEST(BydAtto3PrechargeTests, BootWithThePackOpenHoldsTheLowLinkThroughASlowBoot) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  EXPECT_EQ(warmup(battery, 0x00, 0x00, 4000), kLowLink);
  EXPECT_EQ(link_on_tick(battery, 6000), kLowLink);

  delete battery;
}

TEST(BydAtto3PrechargeTests, BootCloseTimeoutStartsAfterFirstContactorFeedback) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  clear_transmitted_frames();
  set_millis64(20000);
  battery->transmit_can(20000);
  ASSERT_NE(last_transmitted_frame(0x12D), nullptr);
  EXPECT_EQ(last_transmitted_frame(0x12D)->data.u8[0], 0xA0);
  EXPECT_EQ(get_event_pointer(EVENT_BYD_CONTACTOR_MISMATCH)->state, EVENT_STATE_INACTIVE);

  rx_at(battery, contactor_state_frame(0x00, 0x00), 20000);
  battery->transmit_can(20050);
  battery->transmit_can(35000);
  EXPECT_EQ(last_transmitted_frame(0x12D)->data.u8[0], 0xA0);

  clear_transmitted_frames();
  set_millis64(35050);
  battery->transmit_can(35050);
  const CAN_frame* standby = last_transmitted_frame(0x12D);
  ASSERT_NE(standby, nullptr);
  EXPECT_EQ(standby->data.u8[0], 0x50);
  EXPECT_EQ(standby->data.u8[1], 0x14);
  EXPECT_EQ(standby->data.u8[2], 0x02);
  EXPECT_EQ(standby->data.u8[3], 0x10);
  EXPECT_EQ(standby->data.u8[4], 0x04);
  EXPECT_EQ(standby->data.u8[5], 0x31);

  delete battery;
}

TEST(BydAtto3ContactorTests, ReportsBlockedCloseReason) {
  byd_precharge_setup();
  datalayer.system.status.inverter_allows_contactor_closing = false;
  auto battery = new BydAttoBattery();
  battery->setup();

  battery->request_close_contactors();
  battery->transmit_can(50);
  EXPECT_EQ(get_event_pointer(EVENT_BYD_CONTACTOR_CLOSE_BLOCKED)->data, 2);

  datalayer.system.status.inverter_allows_contactor_closing = true;
  battery->transmit_can(100);
  EXPECT_EQ(get_event_pointer(EVENT_BYD_CONTACTOR_CLOSE_BLOCKED)->state, EVENT_STATE_INACTIVE);

  datalayer.system.info.equipment_stop_active = true;
  battery->request_close_contactors();
  battery->transmit_can(150);
  EXPECT_EQ(get_event_pointer(EVENT_BYD_CONTACTOR_CLOSE_BLOCKED)->data, 1);

  datalayer.system.info.equipment_stop_active = false;
  battery->transmit_can(200);
  set_event(EVENT_DUMMY_ERROR, 0);
  battery->request_close_contactors();
  battery->transmit_can(250);
  EXPECT_EQ(get_event_pointer(EVENT_BYD_CONTACTOR_CLOSE_BLOCKED)->data, 4);
  clear_event(EVENT_DUMMY_ERROR);

  delete battery;
}

TEST(BydAtto3ContactorTests, WarnsWhenThePackOpensByItself) {
  byd_precharge_setup();
  BydAttoBattery battery;
  battery.setup();
  const auto* event = get_event_pointer(EVENT_CONTACTOR_OPEN);

  run_contactors(&battery, 0x86, 1000, 4000);
  run_contactors(&battery, 0x00, 4000, 4900);
  EXPECT_NE(event->state, EVENT_STATE_ACTIVE);
  run_contactors(&battery, 0x00, 4900, 5200);
  EXPECT_EQ(event->state, EVENT_STATE_ACTIVE);

  // Open then close recovers it, and the warning stays until the pack confirms closed
  battery.request_open_contactors();
  run_contactors(&battery, 0x00, 5200, 6000);
  battery.request_close_contactors();
  run_contactors(&battery, 0x00, 6000, 7000);
  EXPECT_EQ(event->state, EVENT_STATE_ACTIVE);
  run_contactors(&battery, 0x86, 7000, 7200);
  EXPECT_EQ(event->state, EVENT_STATE_INACTIVE);
}

TEST(BydAtto3ContactorTests, DoesNotWarnOnOneOddFrameOrACommandedOpen) {
  byd_precharge_setup();
  BydAttoBattery battery;
  battery.setup();
  const auto* event = get_event_pointer(EVENT_CONTACTOR_OPEN);

  run_contactors(&battery, 0x86, 1000, 4000);
  run_contactors(&battery, 0x00, 4000, 4100);
  run_contactors(&battery, 0x86, 4100, 6000);
  EXPECT_EQ(event->occurences, 0);

  battery.request_open_contactors();
  run_contactors(&battery, 0x86, 6000, 13000);
  run_contactors(&battery, 0x00, 13000, 18000);
  ASSERT_NE(last_transmitted_frame(0x12D), nullptr);
  EXPECT_EQ(last_transmitted_frame(0x12D)->data.u8[0], 0x50);  // the open did run
  EXPECT_EQ(event->occurences, 0);
}

TEST(BydAtto3ContactorTests, SilenceNeitherRaisesNorClearsTheUnexpectedOpenWarning) {
  byd_precharge_setup();
  BydAttoBattery battery;
  battery.setup();
  const auto* event = get_event_pointer(EVENT_CONTACTOR_OPEN);

  run_contactors(&battery, 0x86, 1000, 4000);
  run_contactors(&battery, 0x00, 4000, 4050);
  run_contactors(&battery, 0x00, 4050, 8000, true);
  EXPECT_EQ(event->occurences, 0);

  run_contactors(&battery, 0x00, 8000, 9500);
  EXPECT_EQ(event->state, EVENT_STATE_ACTIVE);
  run_contactors(&battery, 0x00, 9500, 20000, true);
  EXPECT_EQ(event->state, EVENT_STATE_ACTIVE);
  EXPECT_EQ(event->occurences, 1);
}

// Each frame lands just before a control pass, so the pass itself never sees stale feedback.
TEST(BydAtto3ContactorTests, OpenFramesWithGapsDoNotAddUpToAWarning) {
  byd_precharge_setup();
  BydAttoBattery battery;
  battery.setup();

  run_contactors(&battery, 0x86, 1000, 4000);
  for (uint32_t ms = 4000; ms < 8000; ms += 500) {
    rx_at(&battery, contactor_state_frame(0x00, 0x00), ms);
    for (uint32_t pass = ms + 20; pass < ms + 500; pass += 50) {
      set_millis64(pass);
      battery.transmit_can(pass);
    }
  }
  EXPECT_EQ(get_event_pointer(EVENT_CONTACTOR_OPEN)->occurences, 0);
}

// The pack comes back open from a BMS power cycle, which only deserves a warning if it stays open.
TEST(BydAtto3ContactorTests, BmsResetOnlyWarnsIfThePackStaysOpen) {
  byd_precharge_setup();
  BydAttoBattery battery;
  battery.setup();
  const auto* event = get_event_pointer(EVENT_CONTACTOR_OPEN);
  const auto reset_bms = [&](uint32_t from_ms) {
    datalayer.system.status.bms_reset_status = BMS_RESET_POWERED_OFF;
    run_contactors(&battery, 0x00, from_ms, from_ms + 30000, true);
    datalayer.system.status.bms_reset_status = BMS_RESET_POWERING_ON;
    run_contactors(&battery, 0x00, from_ms + 30000, from_ms + 33000);
    datalayer.system.status.bms_reset_status = BMS_RESET_IDLE;
  };

  run_contactors(&battery, 0x86, 1000, 4000);
  reset_bms(4000);
  run_contactors(&battery, 0x00, 37000, 45000);
  run_contactors(&battery, 0x86, 45000, 60000);
  EXPECT_EQ(event->occurences, 0);

  reset_bms(60000);
  run_contactors(&battery, 0x00, 93000, 107000);
  EXPECT_EQ(event->occurences, 0);
  run_contactors(&battery, 0x00, 107000, 110000);
  EXPECT_EQ(event->state, EVENT_STATE_ACTIVE);
}

TEST(BydAtto3ContactorTests, UnexpectedOpenWarningReturnsAfterEventsAreCleared) {
  byd_precharge_setup();
  BydAttoBattery battery;
  battery.setup();
  const auto* event = get_event_pointer(EVENT_CONTACTOR_OPEN);

  run_contactors(&battery, 0x86, 1000, 4000);
  run_contactors(&battery, 0x00, 4000, 6000);
  EXPECT_EQ(event->state, EVENT_STATE_ACTIVE);
  reset_all_events();
  EXPECT_NE(event->state, EVENT_STATE_ACTIVE);
  run_contactors(&battery, 0x00, 6000, 6200);
  EXPECT_EQ(event->state, EVENT_STATE_ACTIVE);
}

// A real close: b1 goes 0x40 well before b0 reports closed, and the car walks the link up over ~900ms.
// Asserting pack voltage before the BMS has precharged reads as a stuck contactor - P1A3400.
TEST(BydAtto3PrechargeTests, RampsTheLinkOnlyAfterTheBmsStartsPrecharging) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  EXPECT_EQ(warmup(battery, 0x00, 0x00, 0), kLowLink);

  rx_at(battery, contactor_state_frame(0x00, 0x40), 600);
  EXPECT_EQ(link_on_tick(battery, 600), kLowLink);
  EXPECT_EQ(link_on_tick(battery, 700), 268);
  rx_at(battery, contactor_state_frame(0x40, 0x44), 700);
  EXPECT_EQ(link_on_tick(battery, 1000), 404);
  EXPECT_EQ(link_on_tick(battery, 1500), kPackVolts - 1);

  delete battery;
}

TEST(BydAtto3PrechargeTests, AcceptsPackModeAsPrechargeStart) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  EXPECT_EQ(warmup(battery, 0x00, 0x00, 0), kLowLink);

  rx_at(battery, contactor_state_frame(0x40, 0x00), 600);
  EXPECT_EQ(link_on_tick(battery, 600), kLowLink);
  EXPECT_EQ(link_on_tick(battery, 700), 268);

  delete battery;
}

// A slow BMS must still see the real floating link. Its eventual edge starts the normal ramp.
TEST(BydAtto3PrechargeTests, WaitsForALateBmsResponseBeforeRamping) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  EXPECT_EQ(warmup(battery, 0x00, 0x00, 0), kLowLink);
  EXPECT_EQ(link_on_tick(battery, 3300), kLowLink);
  EXPECT_EQ(link_on_tick(battery, 3500), kLowLink);

  rx_at(battery, contactor_state_frame(0x00, 0x40), 3600);
  EXPECT_EQ(link_on_tick(battery, 3600), kLowLink);
  EXPECT_EQ(link_on_tick(battery, 3700), 268);
  EXPECT_EQ(link_on_tick(battery, 4000), 404);
  EXPECT_EQ(link_on_tick(battery, 4500), kPackVolts - 1);

  delete battery;
}

CAN_frame hv_bus_frame(uint16_t dV) {
  return byd_checksummed_frame(0x35E, {0x01, 0, 0x60, (uint8_t)(dV & 0xFF), (uint8_t)(dV >> 8), 0, 0});
}

// A slow inverter DC link must hold the reported link down until the BMS has closed main.
TEST(BydAtto3PrechargeTests, FollowsTheMeasuredBusUntilMainCloses) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  EXPECT_EQ(warmup(battery, 0x00, 0x00, 0), kLowLink);

  rx_at(battery, hv_bus_frame(0), 550);
  rx_at(battery, contactor_state_frame(0x00, 0x40), 600);
  EXPECT_EQ(link_on_tick(battery, 600), kLowLink);
  rx_at(battery, hv_bus_frame(2000), 650);
  EXPECT_EQ(link_on_tick(battery, 700), 200);
  rx_at(battery, hv_bus_frame(3000), 1650);
  EXPECT_EQ(link_on_tick(battery, 1700), 300);
  rx_at(battery, hv_bus_frame(4300), 1750);
  EXPECT_EQ(link_on_tick(battery, 1800), kPackVolts - 1);

  rx_at(battery, contactor_state_frame(0x84, 0x41), 1850);
  EXPECT_EQ(link_on_tick(battery, 1900), kPackVolts - 1);
  rx_at(battery, hv_bus_frame(0), 1950);
  EXPECT_EQ(link_on_tick(battery, 2000), kPackVolts - 1);

  delete battery;
}

TEST(BydAtto3PrechargeTests, FallsBackToTheTimedRampWhenTheBusReadingIsStale) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  EXPECT_EQ(warmup(battery, 0x00, 0x00, 0), kLowLink);
  rx_at(battery, hv_bus_frame(2000), 500);

  rx_at(battery, contactor_state_frame(0x00, 0x40), 3600);
  EXPECT_EQ(link_on_tick(battery, 3600), kLowLink);
  EXPECT_EQ(link_on_tick(battery, 3700), 268);

  delete battery;
}

namespace {

// 0x444 charging at 5A: b2:b3 = 5000 - 50, b5 = whole-percent SOC.
CAN_frame charging_current_frame(uint8_t soc = 98) {
  return byd_checksummed_frame(0x444, {0x58, 0x02, 0x56, 0x13, 0x64, soc, 0x00});
}

// 0x446: lowest cell 15 at 3494mV, highest cell 155 at max_mV.
CAN_frame cell_extrema_frame(uint16_t max_mV) {
  return byd_checksummed_frame(0x446, {15, 0xA6, 0x0D, 0x00, 155, (uint8_t)(max_mV & 0xFF), (uint8_t)(max_mV >> 8)});
}

CAN_frame grant_frame(uint8_t grant) {
  return byd_checksummed_frame(0x347, {0xCF, grant, 0x00, 0xF9, 0x03, 0x88, 0x13});
}

// 0x344 as the BMS sends it in a charge: b0 pack mode, b2 low nibble the charge state.
CAN_frame charge_state_frame(uint8_t mode, uint8_t state) {
  return byd_checksummed_frame(0x344, {mode, 0x41, (uint8_t)(0x10 | state), 0x00, 0x00, 0x84, 0x09});
}

const uint8_t kReady = 0x0;
const uint8_t kCharging = 0x1;
const uint8_t kFinished = 0x2;
const uint8_t kAborted = 0x4;

void tick(BydAttoBattery* battery, uint32_t ms) {
  set_millis64(ms);
  battery->update_values();
  battery->transmit_can(ms);
}

// Boots into a closed pack drawing charge current until the session arms, then raises the charge flag.
BydAttoBattery* charging_battery(uint32_t* ms) {
  byd_precharge_setup();
  datalayer_extended.bydAtto3.native_termination_enabled = true;
  datalayer_extended.bydAtto3.balancing_enabled = false;
  datalayer_extended.bydAtto3.termination_cell_max_mV = 0;
  auto battery = new BydAttoBattery();
  battery->setup();
  for (*ms = 0; *ms < 34000; *ms += 50) {
    rx_at(battery, contactor_state_frame(*ms >= 32000 ? 0x85 : 0x84, 0x41), *ms);
    rx_at(battery, charging_current_frame(), *ms);
    rx_at(battery, cell_extrema_frame(3600), *ms);
    tick(battery, *ms);
  }
  return battery;
}

// cycles x 50ms of the BMS broadcasting the same mode, charge state, grant and SOC.
void bms_cycles(BydAttoBattery* battery, int cycles, uint8_t mode, uint8_t state, uint8_t grant, uint8_t soc,
                uint32_t* ms) {
  for (int i = 0; i < cycles; i++) {
    *ms += 50;
    rx_at(battery, charge_state_frame(mode, state), *ms);
    rx_at(battery, grant_frame(grant), *ms);
    rx_at(battery, charging_current_frame(soc), *ms);
    tick(battery, *ms);
  }
}

// Every recorded end runs: grant withdrawn, charge flag clears ~1s later, verdict ~1s after that.
void bms_ends_charge(BydAttoBattery* battery, uint8_t end_grant, uint8_t verdict, uint8_t soc, uint32_t* ms) {
  bms_cycles(battery, 20, 0x85, kCharging, end_grant, soc, ms);
  bms_cycles(battery, 20, 0x84, kCharging, end_grant, soc, ms);
  bms_cycles(battery, 4, 0x84, verdict, end_grant, soc, ms);
}

uint8_t tx_byte(uint32_t id, uint8_t index) {
  const CAN_frame* frame = last_transmitted_frame(id);
  return frame ? frame->data.u8[index] : 0xFF;
}

}  // namespace

TEST(BydAtto3TerminationTests, ReachesChargingInTheHarness) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  ASSERT_NE(last_transmitted_frame(0x24A), nullptr);
  EXPECT_EQ(last_transmitted_frame(0x24A)->data.u8[0], 0x88);
  delete battery;
}

// Each step follows the car: stop offering on the grant, wind down on the flag, complete on the verdict.
TEST(BydAtto3TerminationTests, FollowsTheBmsThroughTheEndOfACharge) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  rx_at(battery, cell_extrema_frame(3752), ms);
  bms_cycles(battery, 20, 0x85, kCharging, 0x5A, 99, &ms);
  EXPECT_NE(tx_byte(0x47E, 3), 0x00);

  bms_cycles(battery, 20, 0x85, kCharging, 0x00, 100, &ms);
  EXPECT_EQ(tx_byte(0x47E, 3), 0x00);
  EXPECT_EQ(tx_byte(0x47E, 2), 0x0C);
  EXPECT_EQ(tx_byte(0x24A, 3), 0x00);
  EXPECT_EQ(tx_byte(0x24A, 6), 0x0E);

  bms_cycles(battery, 20, 0x84, kCharging, 0x00, 100, &ms);
  EXPECT_EQ(tx_byte(0x47E, 2), 0x0E);
  EXPECT_EQ(tx_byte(0x24A, 6), 0x00);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_max_mV, 0);

  bms_cycles(battery, 4, 0x84, kFinished, 0x00, 100, &ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_max_mV, 3752);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_delta_mV, 3752 - 3494);
  EXPECT_EQ(tx_byte(0x47E, 2), 0x0F);
  EXPECT_EQ(tx_byte(0x24A, 0), 0x8C);

  delete battery;
}

// The 168-cell PW4 ends its grant on 0x01, not 0x00 (dioko81, 2026-09-26), and also sits at 0x01 when a
// session opens.
TEST(BydAtto3TerminationTests, Pw4EndsOnGrantOne) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  rx_at(battery, cell_extrema_frame(3751), ms);
  bms_cycles(battery, 20, 0x85, kReady, 0x01, 99, &ms);
  bms_cycles(battery, 20, 0x85, kCharging, 0x1D, 99, &ms);
  EXPECT_NE(tx_byte(0x47E, 3), 0x00);

  bms_ends_charge(battery, 0x01, kFinished, 100, &ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_max_mV, 3751);
  EXPECT_EQ(tx_byte(0x47E, 2), 0x0F);

  delete battery;
}

// dav2481's interrupted car charge also ended on "finished", at SOC 91.
TEST(BydAtto3TerminationTests, FinishedBelowFullIsNotATermination) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  bms_cycles(battery, 20, 0x85, kCharging, 0x5A, 91, &ms);
  bms_ends_charge(battery, 0x00, kFinished, 91, &ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_max_mV, 0);
  EXPECT_EQ(datalayer_extended.bydAtto3.charge_session_state, 5);

  delete battery;
}

TEST(BydAtto3TerminationTests, BmsAbortIsNotATermination) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  bms_cycles(battery, 20, 0x85, kCharging, 0x5A, 100, &ms);
  bms_ends_charge(battery, 0x00, kAborted, 100, &ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_max_mV, 0);
  EXPECT_EQ(datalayer_extended.bydAtto3.charge_session_state, 5);

  delete battery;
}

// A "finished" left over from before this session was never this charge's verdict.
TEST(BydAtto3TerminationTests, FinishedWithoutChargingSeenIsNotATermination) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  bms_cycles(battery, 20, 0x85, kFinished, 0x5A, 100, &ms);
  bms_cycles(battery, 20, 0x84, kFinished, 0x00, 100, &ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_max_mV, 0);

  delete battery;
}

TEST(BydAtto3TerminationTests, NoVerdictRestsAfterTheTimeout) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  bms_cycles(battery, 20, 0x85, kCharging, 0x5A, 100, &ms);
  bms_cycles(battery, 20, 0x84, kCharging, 0x00, 100, &ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.charge_session_state, 4);

  bms_cycles(battery, 80, 0x84, kCharging, 0x00, 100, &ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.charge_session_state, 5);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_max_mV, 0);

  delete battery;
}

// 2026-09-14: the emulator stood down first and the grant fell to 0x01 afterwards. Not a termination.
TEST(BydAtto3TerminationTests, GrantEndAfterTheEmulatorStandsDownIsNotATermination) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  rx_at(battery, cell_extrema_frame(3755), ms);
  bms_cycles(battery, 2, 0x85, kCharging, 0x2D, 100, &ms);

  datalayer.system.info.equipment_stop_active = true;
  for (int i = 0; i < 2; i++) {
    ms += 50;
    tick(battery, ms);
  }
  EXPECT_EQ(last_transmitted_frame(0x24A)->data.u8[0], 0x8C);

  bms_ends_charge(battery, 0x01, kFinished, 100, &ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_max_mV, 0);

  datalayer.system.info.equipment_stop_active = false;
  delete battery;
}

TEST(BydAtto3TerminationTests, CorruptedGrantCannotStopTheCharge) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  bms_cycles(battery, 20, 0x85, kCharging, 0x1D, 99, &ms);

  for (int i = 0; i < 4; i++) {
    ms += 50;
    rx_at(battery, byd_corrupt_frame(0x347, {0xCF, 0x00, 0x00, 0xF9, 0x03, 0x88, 0x13}), ms);
    tick(battery, ms);
  }
  EXPECT_NE(tx_byte(0x47E, 3), 0x00);

  bms_cycles(battery, 4, 0x85, kCharging, 0x00, 99, &ms);
  EXPECT_EQ(tx_byte(0x47E, 3), 0x00);

  delete battery;
}

TEST(BydAtto3TerminationTests, CorruptedChargeStateCannotEndTheCharge) {
  uint32_t ms = 0;
  auto battery = charging_battery(&ms);
  rx_at(battery, cell_extrema_frame(3751), ms);
  bms_cycles(battery, 20, 0x85, kCharging, 0x1D, 100, &ms);
  bms_cycles(battery, 20, 0x85, kCharging, 0x00, 100, &ms);
  bms_cycles(battery, 20, 0x84, kCharging, 0x00, 100, &ms);

  ms += 50;
  rx_at(battery, byd_corrupt_frame(0x344, {0x84, 0x41, 0x10 | kAborted, 0x00, 0x00, 0x84, 0x09}), ms);
  tick(battery, ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.charge_session_state, 4);

  bms_cycles(battery, 4, 0x84, kFinished, 0x00, 100, &ms);
  EXPECT_EQ(datalayer_extended.bydAtto3.termination_cell_max_mV, 3751);

  delete battery;
}

// DM (PHEV) packs set 0x344 b0 bit 0x20. One such frame latches DM handling until reboot.
TEST(BydAtto3DmPackTests, ContactorFeedbackBitLatchesDmHandling) {
  byd_precharge_setup();
  datalayer_extended.bydAtto3.native_termination_enabled = true;
  datalayer_extended.bydAtto3.keep_iso_disabled = true;
  auto battery = new BydAttoBattery();
  battery->setup();
  // 0x7E7 reads of one DID among the frames sent from index `from` on.
  auto polls = [](uint16_t did, size_t from) {
    int count = 0;
    const std::vector<CAN_frame>& frames = get_transmitted_frames();
    for (size_t i = from; i < frames.size(); i++) {
      const CAN_frame& f = frames[i];
      if (f.ID == 0x7E7 && f.data.u8[1] == 0x22 && f.data.u8[2] == (did >> 8) && f.data.u8[3] == (did & 0xFF)) {
        count++;
      }
    }
    return count;
  };

  // Bit clear: no 0x343, capacity read on 0x1FFC, numbers as broadcast, native termination left alone.
  uint32_t ms = 0;
  for (; ms < 1000; ms += 100) {
    rx_at(battery, contactor_state_frame(0x02, 0x00), ms);
    rx_at(battery, cell_extrema_frame(3300), ms);
    rx_at(battery, temperature_frame(), ms);
    tick(battery, ms);
  }
  ASSERT_NE(last_transmitted_frame(0x441), nullptr);
  EXPECT_EQ(last_transmitted_frame(0x343), nullptr);
  EXPECT_GT(polls(0x1FFC, 0), 0);
  EXPECT_EQ(polls(0x1FFD, 0), 0);
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_min_cell_voltage_number, 15);
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_max_cell_voltage_number, 155);
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_min_temp_module_number, 9);
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_max_temp_module_number, 1);
  EXPECT_TRUE(datalayer_extended.bydAtto3.native_termination_enabled);

  // One frame with the bit, then two seconds without it: the latch has to hold.
  const size_t latched_from = get_transmitted_frames().size();
  rx_at(battery, contactor_state_frame(0x22, 0x00), ms);
  for (; ms < 3000; ms += 100) {
    rx_at(battery, contactor_state_frame(0x02, 0x00), ms);
    rx_at(battery, cell_extrema_frame(3300), ms);
    rx_at(battery, temperature_frame(), ms);
    tick(battery, ms);
  }
  const CAN_frame* dm_343 = last_transmitted_frame(0x343);
  ASSERT_NE(dm_343, nullptr);
  EXPECT_EQ(dm_343->data.u8[0], 0xB4);  // pack open
  EXPECT_EQ(dm_343->data.u8[7], computeBydChecksum(dm_343->data.u8));
  // DM packs lack 0x1FFC, the capacity read moves to 0x1FFD.
  EXPECT_GT(polls(0x1FFD, latched_from), 0);
  EXPECT_EQ(polls(0x1FFC, latched_from), 0);
  // DM packs number cells and sensors from zero.
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_min_cell_voltage_number, 16);
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_max_cell_voltage_number, 156);
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_min_temp_module_number, 10);
  EXPECT_EQ(datalayer_extended.bydAtto3.BMS_max_temp_module_number, 2);
  EXPECT_TRUE(datalayer_extended.bydAtto3.native_termination_enabled);
  // The isolation-disable routine is never requested, though the setting is on and the BMS is alive.
  EXPECT_EQ(datalayer_extended.bydAtto3.iso_command_status, 0);

  delete battery;
}

// Closed with no charge session, 0x441 b6 stays FF on Atto packs and is 00 on DM packs.
TEST(BydAtto3DmPackTests, ClosedPack0x441Byte6FollowsPackFamily) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  ASSERT_EQ(warmup(battery, 0x84, 0x41, 0), kPackVolts - 1);
  EXPECT_EQ(last_transmitted_frame(0x441)->data.u8[6], 0xFF);

  ASSERT_EQ(warmup(battery, 0xA4, 0x41, 600), kPackVolts - 1);
  const CAN_frame* frame = last_transmitted_frame(0x441);
  EXPECT_EQ(frame->data.u8[6], 0x00);
  EXPECT_EQ(frame->data.u8[7], computeBydChecksum(frame->data.u8));

  delete battery;
}

// Near full a DM pack shows bit 0x10 in place of 0x20; booting into that state must still latch.
TEST(BydAtto3DmPackTests, NearFullFeedbackBitLatchesDmHandling) {
  byd_precharge_setup();
  auto battery = new BydAttoBattery();
  battery->setup();

  for (uint32_t ms = 0; ms < 1000; ms += 100) {
    rx_at(battery, contactor_state_frame(0x12, 0x00), ms);
    tick(battery, ms);
  }
  EXPECT_NE(last_transmitted_frame(0x343), nullptr);

  delete battery;
}

// With native termination and a full charge due every N days, the schedule lifts the top of the
// SOC window to 100 % once N days have passed, so the inverter is shown room to charge the pack
// full. It drops again once a terminated charge has reset the count.
TEST(BydAtto3Tests, FullChargeScheduleLiftsTheSocWindowTop) {
  const DATALAYER_INFO_BYDATTO3 saved = datalayer_extended.bydAtto3;  // not reset between tests
  auto battery = new BydAttoBattery();
  battery->setup();
  datalayer.battery_settings.soc_scaling_active = true;
  datalayer.battery_settings.min_percentage = 2000;
  datalayer.battery_settings.max_percentage = 8000;
  datalayer.battery.status.real_soc = 8000;
  datalayer_extended.bydAtto3.native_termination_enabled = true;
  datalayer_extended.bydAtto3.full_charge_every_days = 7;
  datalayer_extended.bydAtto3.full_charge_hours = 7 * 24;

  battery->transmit_can(100);
  scale_pack_values(datalayer.battery);
  update_aggregate_values();

  EXPECT_TRUE(datalayer.battery_settings.soc_window_top_lifted);
  EXPECT_EQ(datalayer.battery.status.reported_soc, 7500);  // 80 % real in a 20-100 % window
  EXPECT_EQ(datalayer.aggregate.reported_soc, 7500);

  datalayer_extended.bydAtto3.full_charge_hours = 0;  // What a terminated charge does
  battery->transmit_can(200);
  scale_pack_values(datalayer.battery);
  update_aggregate_values();

  EXPECT_FALSE(datalayer.battery_settings.soc_window_top_lifted);
  EXPECT_EQ(datalayer.battery.status.reported_soc, 10000);  // Back in the 20-80 % window
  EXPECT_EQ(datalayer.aggregate.reported_soc, 10000);

  delete battery;
  datalayer_extended.bydAtto3 = saved;
}
