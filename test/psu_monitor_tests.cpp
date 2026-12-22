#include <gtest/gtest.h>

#include "../Software/src/communication/psu_monitor/comm_psu_monitor.h"
#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/devboard/safety/safety.h"
#include "../Software/src/devboard/utils/events.h"

// The power supply alarm inputs: EVENT_SUPPLY_AC_FAULT and EVENT_SUPPLY_BATTERY_LOW follow them,
// and "Pause operation when power supply battery is low" pauses charge/discharge while the backup
// battery is low with AC mains missing, resuming when mains is back.

namespace {

PsuSignals supply(bool ac_ok, bool bat_low, bool has_ac_ok = true, bool has_bat_low = true) {
  PsuSignals s;
  s.has_ac_ok = has_ac_ok;
  s.has_bat_low = has_bat_low;
  s.ac_ok = ac_ok;
  s.bat_low = bat_low;
  return s;
}

bool active(EVENTS_ENUM_TYPE event) {
  return get_event_pointer(event)->state == EVENT_STATE_ACTIVE;
}

}  // namespace

class PsuMonitorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    datalayer = DataLayer();
    init_events();  // For the levels: the events are warnings
    reset_all_events();
    psu_pause_on_battery_low = true;
    emulator_pause_request_ON = false;
    emulator_pause_status = NORMAL;
    datalayer.system.info.equipment_stop_active = false;
  }

  void TearDown() override {
    // Lift whatever pause a test left, then let the monitor see a healthy supply so it lets go
    // of any pause it still counts as its own. The module keeps its state between tests.
    setBatteryPause(false, false, EquipmentStop::RESUME, false);
    handle_psu_signals(supply(true, false));
    datalayer.system.info.equipment_stop_active = false;
    psu_pause_on_battery_low = true;
    reset_all_events();
  }
};

TEST_F(PsuMonitorTest, EventsFollowTheInputs) {
  handle_psu_signals(supply(true, false));
  EXPECT_FALSE(active(EVENT_SUPPLY_AC_FAULT));
  EXPECT_FALSE(active(EVENT_SUPPLY_BATTERY_LOW));

  handle_psu_signals(supply(false, false));
  EXPECT_TRUE(active(EVENT_SUPPLY_AC_FAULT));
  EXPECT_FALSE(active(EVENT_SUPPLY_BATTERY_LOW));
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_WARNING);

  handle_psu_signals(supply(false, true));
  EXPECT_TRUE(active(EVENT_SUPPLY_AC_FAULT));
  EXPECT_TRUE(active(EVENT_SUPPLY_BATTERY_LOW));

  handle_psu_signals(supply(true, true));
  EXPECT_FALSE(active(EVENT_SUPPLY_AC_FAULT)) << "Clears itself once mains is back";
  EXPECT_TRUE(active(EVENT_SUPPLY_BATTERY_LOW));

  handle_psu_signals(supply(true, false));
  EXPECT_FALSE(active(EVENT_SUPPLY_BATTERY_LOW)) << "Clears itself once the battery recovers";
}

TEST_F(PsuMonitorTest, EventRaisedOncePerEpisodeAndAgainAfterClearingEvents) {
  for (int i = 0; i < 100; i++) {
    handle_psu_signals(supply(false, false));
  }
  EXPECT_EQ(get_event_pointer(EVENT_SUPPLY_AC_FAULT)->occurences, 1) << "Not counted again on every pass";

  reset_all_events();  // The events page's clear, while mains is still missing
  handle_psu_signals(supply(false, false));
  EXPECT_TRUE(active(EVENT_SUPPLY_AC_FAULT));
}

TEST_F(PsuMonitorTest, InputsTheBoardDoesNotHaveRaiseNothing) {
  handle_psu_signals(supply(false, true, false, false));
  EXPECT_FALSE(active(EVENT_SUPPLY_AC_FAULT));
  EXPECT_FALSE(active(EVENT_SUPPLY_BATTERY_LOW));
  EXPECT_FALSE(emulator_pause_request_ON);
}

TEST_F(PsuMonitorTest, PausesWhenBatteryLowWithoutMainsAndResumesWhenMainsIsBack) {
  handle_psu_signals(supply(false, false));
  EXPECT_FALSE(emulator_pause_request_ON) << "Mains failure alone is no reason to pause";

  datalayer.battery.status.max_charge_power_W = 5000;
  datalayer.battery.status.max_discharge_power_W = 5000;
  handle_psu_signals(supply(false, true));
  EXPECT_TRUE(emulator_pause_request_ON);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 0u);

  handle_psu_signals(supply(false, false));
  EXPECT_TRUE(emulator_pause_request_ON) << "A battery no longer reading low is not mains coming back";

  handle_psu_signals(supply(true, true));
  EXPECT_FALSE(emulator_pause_request_ON) << "Resumes when mains is back, low battery or not";
  EXPECT_FALSE(active(EVENT_SUPPLY_AC_FAULT));

  handle_psu_signals(supply(true, true));
  EXPECT_FALSE(emulator_pause_request_ON) << "With mains there, a low battery does not pause again";
}

TEST_F(PsuMonitorTest, BatteryLowBeforeMainsFailurePausesWhenMainsFails) {
  handle_psu_signals(supply(true, true));
  EXPECT_FALSE(emulator_pause_request_ON);
  handle_psu_signals(supply(false, true));
  EXPECT_TRUE(emulator_pause_request_ON);
}

TEST_F(PsuMonitorTest, NeverPausesWithoutBatLowInput) {
  for (int i = 0; i < 10; i++) {
    handle_psu_signals(supply(false, true, true, false));
  }
  EXPECT_TRUE(active(EVENT_SUPPLY_AC_FAULT));
  EXPECT_FALSE(emulator_pause_request_ON);
}

TEST_F(PsuMonitorTest, WithoutAcOkInputTheBatteryDecidesAlone) {
  handle_psu_signals(supply(true, true, false, true));
  EXPECT_TRUE(emulator_pause_request_ON);
  EXPECT_FALSE(active(EVENT_SUPPLY_AC_FAULT));

  handle_psu_signals(supply(true, false, false, true));
  EXPECT_FALSE(emulator_pause_request_ON);
}

TEST_F(PsuMonitorTest, SettingOffMeansNoPause) {
  psu_pause_on_battery_low = false;
  handle_psu_signals(supply(false, true));
  EXPECT_FALSE(emulator_pause_request_ON);
  EXPECT_TRUE(active(EVENT_SUPPLY_AC_FAULT)) << "The events do not depend on the setting";
  EXPECT_TRUE(active(EVENT_SUPPLY_BATTERY_LOW));
}

TEST_F(PsuMonitorTest, SwitchingTheSettingOffResumes) {
  handle_psu_signals(supply(false, true));
  ASSERT_TRUE(emulator_pause_request_ON);

  psu_pause_on_battery_low = false;  // Saved from the settings page during the outage
  handle_psu_signals(supply(false, true));
  EXPECT_FALSE(emulator_pause_request_ON);
}

TEST_F(PsuMonitorTest, PausesAgainWhenResumedWhileStillFailing) {
  handle_psu_signals(supply(false, true));
  ASSERT_TRUE(emulator_pause_request_ON);

  setBatteryPause(false, false);  // Resume button, or a BMS reset finishing, during the outage
  handle_psu_signals(supply(false, true));
  EXPECT_TRUE(emulator_pause_request_ON);

  handle_psu_signals(supply(true, true));
  EXPECT_FALSE(emulator_pause_request_ON);
}

TEST_F(PsuMonitorTest, LeavesAPauseItDidNotAskForAlone) {
  setBatteryPause(true, false);  // Paused by the user before the supply ran low
  handle_psu_signals(supply(false, true));
  handle_psu_signals(supply(true, false));
  EXPECT_TRUE(emulator_pause_request_ON) << "Mains coming back must not resume the user's pause";
}

TEST_F(PsuMonitorTest, PauseRequestedOnTopIsNotResumedWhenMainsIsBack) {
  handle_psu_signals(supply(false, true));
  ASSERT_TRUE(emulator_pause_request_ON);

  setBatteryPause(true, false);  // The user pauses as well, or a BMS reset starts
  handle_psu_signals(supply(true, false));
  EXPECT_TRUE(emulator_pause_request_ON) << "The later pause is not the supply's to lift";
}

TEST_F(PsuMonitorTest, EquipmentStopDuringThePauseStaysInForce) {
  handle_psu_signals(supply(false, true));
  ASSERT_TRUE(emulator_pause_request_ON);

  setBatteryPause(true, false, EquipmentStop::STOP, false);
  handle_psu_signals(supply(true, false));
  EXPECT_TRUE(emulator_pause_request_ON);
  EXPECT_TRUE(datalayer.system.info.equipment_stop_active);
}
