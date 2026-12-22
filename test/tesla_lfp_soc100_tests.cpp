#include <gtest/gtest.h>

#include <string>

#include <Arduino.h>  // Emul: set_millis64() to control the test clock

#include "../Software/src/battery/BATTERIES.h"
#include "../Software/src/battery/TESLA-BATTERY.h"
#include "../Software/src/battery/TEST-FAKE-BATTERY.h"
#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/datalayer/datalayer_extended.h"
#include "../Software/src/devboard/safety/safety.h"
#include "../Software/src/devboard/safety/tesla_lfp_soc100.h"
#include "../Software/src/devboard/utils/events.h"

/* "Balancing at SOC100%" (Tesla Model 3/Y, LFP): each time SOC reaches 100 %, pause after 5 s
   and open the contactors (equipment stop) after 20 s. Fires on the rising edge only. */

// Defined in TESLA-BATTERY.cpp
void write_signal_value(CAN_frame* frame, uint16_t start_bit, uint8_t bit_length, int64_t value, bool is_signed);

namespace {

bool page_has(TeslaBattery& b, const char* text) {
  return std::string(b.get_status_renderer().get_status_html().c_str()).find(text) != std::string::npos;
}

const uint32_t T0 = 100000;

class TeslaLfpSoc100Test : public ::testing::Test {
 protected:
  void SetUp() override {
    // The global DataLayerResetListener has already reset datalayer and deleted the packs.
    reset_all_events();
    reset_tesla_lfp_soc100();
    battery = new TestFakeBattery(&datalayer.battery, CAN_Interface::CAN_NATIVE);
    user_selected_tesla_lfp_balancing_soc100 = true;
    user_selected_battery_type = BatteryType::TeslaModel3Y;
    user_selected_battery_chemistry = battery_chemistry_enum::LFP;
    emulator_pause_request_ON = false;
    emulator_pause_status = NORMAL;
    datalayer.system.info.equipment_stop_active = false;
    datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
    set_soc(9500);
  }

  void TearDown() override {
    user_selected_tesla_lfp_balancing_soc100 = false;
    user_selected_battery_type = BatteryType::None;
    user_selected_battery_chemistry = battery_chemistry_enum::NMC;
    emulator_pause_request_ON = false;
    emulator_pause_status = NORMAL;
    datalayer.system.info.equipment_stop_active = false;
    reset_tesla_lfp_soc100();
    set_millis64(0);
  }

  void set_soc(uint16_t pptt) { datalayer.battery.status.real_soc = pptt; }

  // Runs the 10 ms task from 'from' to 'to' inclusive
  void run(uint32_t from, uint32_t to) {
    for (uint32_t t = from; t <= to; t += 10) {
      set_millis64(t);
      update_tesla_lfp_soc100(t);
    }
  }

  bool paused() const { return emulator_pause_request_ON; }
  bool contactors_opened() const { return datalayer.system.info.equipment_stop_active; }
};

TEST_F(TeslaLfpSoc100Test, PausesAfter5sAndOpensContactorsAfter20s) {
  run(T0 - 100, T0 - 10);  // Arms at 95 %
  set_soc(10000);
  run(T0, T0 + 4990);
  EXPECT_FALSE(paused()) << "No pause before 5 s";
  EXPECT_FALSE(contactors_opened());

  run(T0 + 5000, T0 + 5000);
  EXPECT_TRUE(paused()) << "Paused at 5 s";
  EXPECT_FALSE(contactors_opened()) << "Contactors still closed at 5 s";

  run(T0 + 5010, T0 + 19990);
  EXPECT_FALSE(contactors_opened()) << "No contactor opening before 20 s";

  run(T0 + 20000, T0 + 20000);
  EXPECT_TRUE(contactors_opened()) << "Contactors opened at 20 s";
  EXPECT_EQ(get_event_pointer(EVENT_EQUIPMENT_STOP)->state, EVENT_STATE_ACTIVE);
}

TEST_F(TeslaLfpSoc100Test, DoesNothingWhenSettingOff) {
  user_selected_tesla_lfp_balancing_soc100 = false;
  run(T0 - 100, T0 - 10);
  set_soc(10000);
  run(T0, T0 + 21000);
  EXPECT_FALSE(paused());
  EXPECT_FALSE(contactors_opened());
}

TEST_F(TeslaLfpSoc100Test, DoesNothingForNonLfpChemistry) {
  user_selected_battery_chemistry = battery_chemistry_enum::NCA;
  run(T0 - 100, T0 - 10);
  set_soc(10000);
  run(T0, T0 + 21000);
  EXPECT_FALSE(paused());
  EXPECT_FALSE(contactors_opened());
}

TEST_F(TeslaLfpSoc100Test, DoesNothingForOtherBatteryTypes) {
  user_selected_battery_type = BatteryType::TeslaModelSX;
  run(T0 - 100, T0 - 10);
  set_soc(10000);
  run(T0, T0 + 21000);
  EXPECT_FALSE(paused());
  EXPECT_FALSE(contactors_opened());
}

TEST_F(TeslaLfpSoc100Test, DoesNotFireWhenAlreadyAt100AtBoot) {
  set_soc(10000);  // First valid SOC is already 100 %: no rising edge
  run(T0, T0 + 21000);
  EXPECT_FALSE(paused());
  EXPECT_FALSE(contactors_opened());
}

TEST_F(TeslaLfpSoc100Test, IgnoresSocBeforeBatteryIsHeardFrom) {
  datalayer.battery.status.CAN_battery_still_alive = 0;
  set_soc(0);
  run(T0 - 100, T0 - 10);  // Must not arm on the power-on 0 %
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  set_soc(10000);
  run(T0, T0 + 21000);
  EXPECT_FALSE(paused());
  EXPECT_FALSE(contactors_opened());
}

TEST_F(TeslaLfpSoc100Test, DoesNotRefireAfterUserResumesAt100) {
  run(T0 - 100, T0 - 10);
  set_soc(10000);
  run(T0, T0 + 20000);
  ASSERT_TRUE(contactors_opened());

  // User presses "Close Contactors" while still at 100 %
  setBatteryPause(false, false, EquipmentStop::RESUME);
  run(T0 + 21000, T0 + 45000);
  EXPECT_FALSE(paused());
  EXPECT_FALSE(contactors_opened());
}

TEST_F(TeslaLfpSoc100Test, FiresAgainAfterSocDropsBelow99) {
  run(T0 - 100, T0 - 10);
  set_soc(10000);
  run(T0, T0 + 20000);
  ASSERT_TRUE(contactors_opened());
  setBatteryPause(false, false, EquipmentStop::RESUME);

  set_soc(9950);  // 99.5 %: inside the hysteresis, not re-armed
  run(T0 + 21000, T0 + 22000);
  set_soc(10000);
  run(T0 + 22010, T0 + 45000);
  EXPECT_FALSE(contactors_opened());

  set_soc(9800);  // Below 99 %: re-armed
  run(T0 + 45010, T0 + 46000);
  set_soc(10000);
  run(T0 + 46010, T0 + 66010);
  EXPECT_TRUE(paused());
  EXPECT_TRUE(contactors_opened());
}

TEST_F(TeslaLfpSoc100Test, WorksAcrossMillisWrap) {
  const uint32_t wrap = 0xFFFFFFFFu - 1000u;
  set_millis64(wrap);
  update_tesla_lfp_soc100(wrap);  // Arm
  set_soc(10000);
  update_tesla_lfp_soc100(wrap + 10);  // Trigger at wrap + 10
  update_tesla_lfp_soc100(wrap + 10 + 4990);
  EXPECT_FALSE(paused());
  update_tesla_lfp_soc100(wrap + 10 + 5000);  // Wrapped past 0
  EXPECT_TRUE(paused());
  update_tesla_lfp_soc100(wrap + 10 + 19990);
  EXPECT_FALSE(contactors_opened());
  update_tesla_lfp_soc100(wrap + 10 + 20000);
  EXPECT_TRUE(contactors_opened());
}

/* 0x333 UI_chargeTerminationPct: the SOC max percentage setting, as in v13.8.0, and 100 % only while
   "Balancing at SOC100%" is active */

class TeslaChargeTerminationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The global DataLayerResetListener has already reset datalayer.
    user_selected_tesla_lfp_balancing_soc100 = false;
    user_selected_battery_type = BatteryType::TeslaModel3Y;
    user_selected_battery_chemistry = battery_chemistry_enum::LFP;
    datalayer.battery_settings.soc_scaling_active = true;
    datalayer.battery_settings.user_requests_balancing = false;
    datalayer.battery_settings.max_percentage = 8000;  // 80 %
  }
  void TearDown() override {
    user_selected_tesla_lfp_balancing_soc100 = false;
    user_selected_battery_type = BatteryType::None;
    user_selected_battery_chemistry = battery_chemistry_enum::NMC;
  }
};

TEST_F(TeslaChargeTerminationTest, SendsSocMaxPercentage) {
  EXPECT_EQ(tesla_charge_termination_pct_x10(), 800);
  datalayer.battery_settings.max_percentage = 9550;  // 95.5 %
  EXPECT_EQ(tesla_charge_termination_pct_x10(), 955);
}

// As in v13.8.0: SOC scaling off does not change it, nor does forced balancing
TEST_F(TeslaChargeTerminationTest, ScalingOffStillSendsSocMaxPercentage) {
  datalayer.battery_settings.soc_scaling_active = false;
  EXPECT_EQ(tesla_charge_termination_pct_x10(), 800);
}

TEST_F(TeslaChargeTerminationTest, ForcedBalancingStillSendsSocMaxPercentage) {
  datalayer.battery_settings.user_requests_balancing = true;
  EXPECT_EQ(tesla_charge_termination_pct_x10(), 800);
}

TEST_F(TeslaChargeTerminationTest, BalancingAtSoc100Sends100) {
  user_selected_tesla_lfp_balancing_soc100 = true;
  EXPECT_EQ(tesla_charge_termination_pct_x10(), 1000);
  datalayer.battery_settings.soc_scaling_active = false;
  EXPECT_EQ(tesla_charge_termination_pct_x10(), 1000);
}

// Only where the setting applies: not for other chemistries or other Tesla packs
TEST_F(TeslaChargeTerminationTest, BalancingAtSoc100CheckboxIgnoredWhereItDoesNotApply) {
  user_selected_tesla_lfp_balancing_soc100 = true;
  datalayer.battery_settings.soc_scaling_active = false;
  user_selected_battery_chemistry = battery_chemistry_enum::NCA;
  EXPECT_EQ(tesla_charge_termination_pct_x10(), 800);
  user_selected_battery_chemistry = battery_chemistry_enum::LFP;
  user_selected_battery_type = BatteryType::TeslaModelSX;
  EXPECT_EQ(tesla_charge_termination_pct_x10(), 800);
}

TEST_F(TeslaChargeTerminationTest, NeverAbove100) {
  datalayer.battery_settings.max_percentage = 10230;  // Out of range, must be clamped
  EXPECT_EQ(tesla_charge_termination_pct_x10(), 1000);
}

TEST_F(TeslaChargeTerminationTest, Encodes100PercentInBits16To25) {
  CAN_frame f = {.FD = false, .ext_ID = false, .DLC = 5, .ID = 0x333, .data = {0x84, 0x30, 0x84, 0x07, 0x02}};
  user_selected_tesla_lfp_balancing_soc100 = true;
  write_signal_value(&f, 16, 10, tesla_charge_termination_pct_x10(), false);
  const uint64_t v = (uint64_t)f.data.u8[0] | ((uint64_t)f.data.u8[1] << 8) | ((uint64_t)f.data.u8[2] << 16) |
                     ((uint64_t)f.data.u8[3] << 24) | ((uint64_t)f.data.u8[4] << 32);
  EXPECT_EQ((v >> 16) & 0x3FF, 1000u);  // 100.0 %
  EXPECT_EQ(f.data.u8[0], 0x84);        // Other signals untouched, incl. UI_brickBalancingDisabled (bit 4) = 0
  EXPECT_EQ(f.data.u8[1], 0x30);
  EXPECT_EQ(f.data.u8[3] & 0xFC, 0x07 & 0xFC);
  EXPECT_EQ(f.data.u8[4], 0x02);
}

/* 0x2F2 BMS_vehNm: keep awake / wake up reason, shown on the More battery info page */

class TeslaVehNmTest : public ::testing::Test {
 protected:
  // The global DataLayerResetListener has already reset datalayer.
  void SetUp() override {
    datalayer_extended.tesla = DATALAYER_INFO_TESLA{};
    // Null until the pack sends its manufacture date. Arduino's String prints nothing for null,
    // the test String stub throws, so give the page a date.
    static char date[] = "2021-01-01";
    datalayer_extended.tesla.battery_manufactureDate = date;
  }
  void feed(TeslaBattery& b, uint8_t b0, uint8_t b1) {
    CAN_frame f = {.FD = false, .ext_ID = false, .DLC = 2, .ID = 0x2F2, .data = {b0, b1}};
    b.handle_incoming_can_frame(f);
    b.update_values();
  }
};

TEST_F(TeslaVehNmTest, NotReceivedUntilFirstFrame) {
  TeslaBattery b;
  b.update_values();
  EXPECT_FALSE(datalayer_extended.tesla.BMS_vehNm_seen);
  EXPECT_TRUE(page_has(b, "Keep Awake Reason: Not received"));
}

TEST_F(TeslaVehNmTest, DecodesFrameFromRealLog) {
  TeslaBattery b;
  feed(b, 0x20, 0x00);  // As in EV-CANlogs tesla-model3-battery-only.log (BMS faulted)
  EXPECT_TRUE(datalayer_extended.tesla.BMS_vehNm_seen);
  EXPECT_EQ(datalayer_extended.tesla.BMS_nmKeepAwakeReason, 2);  // CRITICAL_ALERT
  EXPECT_EQ(datalayer_extended.tesla.BMS_nmWakeUpReason, 0);     // NONE
  EXPECT_FALSE(datalayer_extended.tesla.BMS_nmGoingToSleep);
  EXPECT_FALSE(datalayer_extended.tesla.BMS_hvsBusAsleep);
  EXPECT_TRUE(page_has(b, "Keep Awake Reason: CRITICAL_ALERT"));
}

TEST_F(TeslaVehNmTest, DecodesAllFields) {
  TeslaBattery b;
  feed(b, 0x55, 0x03);  // goingToSleep=1, hvsBusAsleep=1, keepAwake=5 BMS_ACTIVE, wakeUp=3 WANT_TO_CHARGE
  EXPECT_TRUE(datalayer_extended.tesla.BMS_nmGoingToSleep);
  EXPECT_TRUE(datalayer_extended.tesla.BMS_hvsBusAsleep);
  EXPECT_EQ(datalayer_extended.tesla.BMS_nmKeepAwakeReason, 5);
  EXPECT_EQ(datalayer_extended.tesla.BMS_nmWakeUpReason, 3);
  EXPECT_TRUE(page_has(b, "Keep Awake Reason: BMS_ACTIVE"));
  EXPECT_TRUE(page_has(b, "Wake Up Reason: WANT_TO_CHARGE"));
}

TEST_F(TeslaVehNmTest, UnknownValuesDoNotCrash) {
  TeslaBattery b;
  feed(b, 0xF0, 0x07);  // keepAwake=15, wakeUp=7: outside the known lists
  EXPECT_TRUE(page_has(b, "Keep Awake Reason: UNKNOWN"));
}

TEST_F(TeslaVehNmTest, KeepAwakeReasonIsFourBits) {
  TeslaBattery b;
  feed(b, 0x80, 0x00);  // keepAwake=8 OTA: needs bit 7 (newer firmware)
  EXPECT_EQ(datalayer_extended.tesla.BMS_nmKeepAwakeReason, 8);
  EXPECT_TRUE(page_has(b, "Keep Awake Reason: OTA"));
  feed(b, 0x70, 0x00);  // keepAwake=7 PRECONDITIONING
  EXPECT_TRUE(page_has(b, "Keep Awake Reason: PRECONDITIONING"));
}

TEST_F(TeslaVehNmTest, IgnoresShortFrame) {
  TeslaBattery b;
  CAN_frame f = {.FD = false, .ext_ID = false, .DLC = 1, .ID = 0x2F2, .data = {0x50}};
  b.handle_incoming_can_frame(f);
  b.update_values();
  EXPECT_FALSE(datalayer_extended.tesla.BMS_vehNm_seen);
}

/* 0x472 BMS_chargeInfo: what the BMS asks for while charging, shown on the More battery info page */

class TeslaChargeInfoTest : public TeslaVehNmTest {
 protected:
  void feed472(TeslaBattery& b, uint8_t dlc, std::initializer_list<uint8_t> bytes) {
    CAN_frame f = {.FD = false, .ext_ID = false, .DLC = dlc, .ID = 0x472, .data = {}};
    uint8_t i = 0;
    for (uint8_t x : bytes) {
      f.data.u8[i++] = x;
    }
    b.handle_incoming_can_frame(f);
    b.update_values();
  }
};

TEST_F(TeslaChargeInfoTest, NotReceivedUntilFirstFrame) {
  TeslaBattery b;
  b.update_values();
  EXPECT_EQ(datalayer_extended.tesla.BMS_chargeInfo_format, 0);
  EXPECT_TRUE(page_has(b, "BMS Charge Info: Not received (0x472)"));
}

TEST_F(TeslaChargeInfoTest, DecodesUsersPackFrame) {
  TeslaBattery b;
  feed472(b, 8, {0x00, 0x00, 0x00, 0x00, 0x00, 0xE0, 0xFF, 0x7F});  // From the user's 2022 LFP pack
  EXPECT_EQ(datalayer_extended.tesla.BMS_chargeInfo_format, 1);
  EXPECT_EQ(datalayer_extended.tesla.BMS_voltageRegCurrentTarget, 0);
  EXPECT_EQ(datalayer_extended.tesla.BMS_vehicleChargeDcCurrentLimit, 0);
  EXPECT_EQ(datalayer_extended.tesla.BMS_chargeCurrentLimitMode, 0);
  EXPECT_TRUE(page_has(b, "BMS Charge Limit Reason: NONE"));
}

TEST_F(TeslaChargeInfoTest, DecodesEveryField) {
  TeslaBattery b;
  // Packed independently: (byte 0 not decoded), vreg 0xABC, limit 0x123, user 3, mode 7 (bytes 5-7: fields not decoded)
  feed472(b, 8, {0x39, 0xBC, 0x3A, 0x12, 0x3B, 0x7E, 0x5F, 0x08});
  EXPECT_EQ(datalayer_extended.tesla.BMS_voltageRegCurrentTarget, 0xABC);
  EXPECT_EQ(datalayer_extended.tesla.BMS_vehicleChargeDcCurrentLimit, 0x123);
  EXPECT_EQ(datalayer_extended.tesla.BMS_userChargeCurrentLimitMode, 3);
  EXPECT_EQ(datalayer_extended.tesla.BMS_chargeCurrentLimitMode, 7);
  EXPECT_TRUE(page_has(b, "BMS Charge Limit Reason: BRICK_VOLTAGE_REG"));
  EXPECT_TRUE(page_has(b, "BMS User Charge Limit Reason: HIGH_SOC"));
  EXPECT_TRUE(page_has(b, "BMS Voltage Regulator Current Target: 1374.0 A"));  // 0xABC * 0.5
  EXPECT_TRUE(page_has(b, "BMS Charge DC Current Limit: 145.5 A"));            // 0x123 * 0.5
}

TEST_F(TeslaChargeInfoTest, OlderFourByteFrameIsNotDecoded) {
  TeslaBattery b;
  feed472(b, 4, {0x6B, 0x05, 0x00, 0x00});  // As in the 2023 EV-CANlogs pack log
  EXPECT_EQ(datalayer_extended.tesla.BMS_chargeInfo_format, 2);
  EXPECT_EQ(datalayer_extended.tesla.BMS_voltageRegCurrentTarget, 0);
  EXPECT_TRUE(page_has(b, "Older firmware format"));
}

TEST_F(TeslaChargeInfoTest, UnknownLimitReasonDoesNotCrash) {
  TeslaBattery b;
  feed472(b, 8, {0x00, 0x00, 0x00, 0x00, 0xF8, 0x7F, 0xFF, 0x07});  // mode 31: outside the list
  EXPECT_TRUE(page_has(b, "BMS Charge Limit Reason: UNKNOWN"));
}

}  // namespace
