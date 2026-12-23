#include <gtest/gtest.h>

#include <string>

#include "../Software/src/battery/BATTERIES.h"
#include "../Software/src/battery/BYD-ATTO-3-BATTERY.h"
#include "../Software/src/communication/contactorcontrol/comm_contactorcontrol.h"
#include "../Software/src/communication/inverter_off_grid/comm_inverter_off_grid.h"
#include "../Software/src/datalayer/battery_aggregate.h"
#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/datalayer/datalayer_extended.h"
#include "../Software/src/devboard/safety/safety.h"
#include "../Software/src/devboard/utils/events.h"
#include "../Software/src/devboard/utils/types.h"
#include "../Software/src/inverter/BYD-MODBUS.h"
#include "../Software/src/inverter/INVERTERS.h"

#include "Arduino.h"

// The reset schedule, brought in to tell when the interval restarted
extern uint32_t lastPowerRemovalTime;
extern bool periodicResetDeferred;
extern bool balancingPeriodSkipped;

/* The inverter_off_grid input of the Unified firmware. The signal raises an info event, and with
   "Keep battery available when inverter goes off grid" on - the default - holds back what would
   take the battery from the house, and applies the "Inverter run entirely offgrid" behaviour, for as
   long as it lasts. */

namespace {

const unsigned long kHourMs = 60UL * 60UL * 1000UL;

// Puts everything back as the firmware boots: on grid, the setting on, offgrid unticked. The suite
// also runs shuffled in one process, so nothing may be left for the next test to inherit.
void restore_defaults() {
  user_selected_inverter_offgrid = false;
  user_selected_accept_inverter_reboot = false;
  inverter_off_grid_keep_battery = true;
  emulator_pause_request_ON = false;  // Left set by other suites, and reset_all_events() raises it again
  handle_inverter_off_grid(false);
  init_events();
  reset_all_events();
}

class InverterOffGridTest : public ::testing::Test {
 protected:
  void SetUp() override { restore_defaults(); }
  void TearDown() override { restore_defaults(); }
};

TEST_F(InverterOffGridTest, EventFollowsTheSignal) {
  handle_inverter_off_grid(true);
  EXPECT_TRUE(inverter_is_off_grid());
  EXPECT_EQ(get_event_pointer(EVENT_INVERTER_OFF_GRID)->state, EVENT_STATE_ACTIVE);
  EXPECT_STREQ(get_event_level_string(EVENT_INVERTER_OFF_GRID), "INFO");
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_INFO) << "An info event leaves the system status alone";
  EXPECT_EQ(datalayer.system.status.system_status, ACTIVE);

  handle_inverter_off_grid(true);
  EXPECT_EQ(get_event_pointer(EVENT_INVERTER_OFF_GRID)->occurences, 1) << "Raised once a spell, not every pass";

  handle_inverter_off_grid(false);
  EXPECT_FALSE(inverter_is_off_grid());
  EXPECT_EQ(get_event_pointer(EVENT_INVERTER_OFF_GRID)->state, EVENT_STATE_INACTIVE) << "Clears by itself";
}

TEST_F(InverterOffGridTest, EventRaisedAgainAfterTheEventsWereCleared) {
  handle_inverter_off_grid(true);
  reset_all_events();
  handle_inverter_off_grid(true);
  EXPECT_EQ(get_event_pointer(EVENT_INVERTER_OFF_GRID)->state, EVENT_STATE_ACTIVE);
}

// Without the downgrade, a missing inverter is an error and stops the system. Off grid with the
// setting on it counts as with "Inverter run entirely offgrid" ticked, re-counted at once both ways.
TEST_F(InverterOffGridTest, OffgridBehaviourAppliesWhileOffGrid) {
  set_event(EVENT_CAN_INVERTER_MISSING, 0);
  ASSERT_EQ(get_event_level(), EVENT_LEVEL_ERROR);
  ASSERT_EQ(datalayer.system.status.system_status, FAULT);

  handle_inverter_off_grid(true);
  EXPECT_TRUE(inverter_off_grid_takeover());
  EXPECT_STREQ(get_event_level_string(EVENT_CAN_INVERTER_MISSING), "WARNING");
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_WARNING) << "Must not wait for the next event to be set or cleared";
  EXPECT_EQ(datalayer.system.status.system_status, ACTIVE);

  handle_inverter_off_grid(false);
  EXPECT_FALSE(inverter_off_grid_takeover());
  EXPECT_STREQ(get_event_level_string(EVENT_CAN_INVERTER_MISSING), "ERROR");
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_ERROR);
  EXPECT_EQ(datalayer.system.status.system_status, FAULT);
}

TEST_F(InverterOffGridTest, OffgridBehaviourCoversModbusInverters) {
  set_event(EVENT_MODBUS_INVERTER_MISSING, 0);
  handle_inverter_off_grid(true);
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_WARNING);
}

// With "Inverter run entirely offgrid" ticked, the inverter coming back on grid changes nothing.
TEST_F(InverterOffGridTest, BackOnGridKeepsTheOffgridSetting) {
  user_selected_inverter_offgrid = true;
  set_event(EVENT_CAN_INVERTER_MISSING, 0);
  ASSERT_EQ(get_event_level(), EVENT_LEVEL_WARNING);

  handle_inverter_off_grid(true);
  handle_inverter_off_grid(false);
  EXPECT_STREQ(get_event_level_string(EVENT_CAN_INVERTER_MISSING), "WARNING");
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_WARNING);
  EXPECT_EQ(datalayer.system.status.system_status, ACTIVE);
}

// The downgrade is a short allowlist, and being off grid must not widen it.
TEST_F(InverterOffGridTest, OffGridDoesNotDowngradeOtherFaults) {
  handle_inverter_off_grid(true);
  set_event(EVENT_BATTERY_OVERHEAT, 0, 1);
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_ERROR);
}

TEST_F(InverterOffGridTest, SettingOffOnlyRaisesTheEvent) {
  inverter_off_grid_keep_battery = false;
  set_event(EVENT_CAN_INVERTER_MISSING, 0);

  handle_inverter_off_grid(true);
  EXPECT_TRUE(inverter_is_off_grid()) << "The main page shows OFF GRID whatever the setting";
  EXPECT_EQ(get_event_pointer(EVENT_INVERTER_OFF_GRID)->state, EVENT_STATE_ACTIVE);
  EXPECT_FALSE(inverter_off_grid_takeover());
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_ERROR);
}

// The setting applies on saving, so it can be switched off in the middle of an outage.
TEST_F(InverterOffGridTest, SwitchingTheSettingOffEndsTheTakeover) {
  set_event(EVENT_CAN_INVERTER_MISSING, 0);
  handle_inverter_off_grid(true);
  ASSERT_EQ(get_event_level(), EVENT_LEVEL_WARNING);

  inverter_off_grid_keep_battery = false;
  handle_inverter_off_grid(true);
  EXPECT_FALSE(inverter_off_grid_takeover());
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_ERROR);
  EXPECT_EQ(get_event_pointer(EVENT_INVERTER_OFF_GRID)->state, EVENT_STATE_ACTIVE) << "The event itself stays";

  inverter_off_grid_keep_battery = true;
  handle_inverter_off_grid(true);
  EXPECT_TRUE(inverter_off_grid_takeover());
  EXPECT_EQ(get_event_level(), EVENT_LEVEL_WARNING);
}

TEST_F(InverterOffGridTest, MessageSaysWhatTheSettingDoes) {
  handle_inverter_off_grid(true);
  const std::string on = get_event_message_string(EVENT_INVERTER_OFF_GRID).c_str();
  EXPECT_EQ(on, "Inverter is running off grid. Battery maintenance skipped until back on grid.");

  inverter_off_grid_keep_battery = false;
  const std::string off = get_event_message_string(EVENT_INVERTER_OFF_GRID).c_str();
  EXPECT_EQ(off, "Inverter is running off grid.");
}

/* The BMS reset side. A reset pauses the battery, which an inverter running off grid has to
   carry the backed up loads, so the scheduled one is given up as often as it falls due. */
class InverterOffGridResetTest : public InverterOffGridTest {
 protected:
  void SetUp() override {
    InverterOffGridTest::SetUp();
    datalayer.system.status.bms_reset_status = BMS_RESET_IDLE;
    datalayer.system.info.equipment_stop_active = false;
    remote_bms_reset = false;
    periodic_bms_reset = true;
    contactor_control_enabled = true;  // Lets a reset go straight to powered off
    periodic_bms_reset_interval_h = 24;
    periodic_bms_reset_defer_low_soc = false;
    periodic_bms_reset_skip_balancing = false;
    datalayer.battery.status.real_soc = 5000;
    datalayer.aggregate.reported_soc = 5000;
    datalayer.battery.status.balancing_status = BALANCING_STATUS_READY;
    datalayer.battery2.status.balancing_status = BALANCING_STATUS_UNKNOWN;
    datalayer.battery3.status.balancing_status = BALANCING_STATUS_UNKNOWN;
    set_millis64(0);
    lastPowerRemovalTime = 0;
    periodicResetDeferred = false;
    balancingPeriodSkipped = false;
  }

  void TearDown() override {
    periodic_bms_reset = false;
    remote_bms_reset = false;
    contactor_control_enabled = false;
    periodic_bms_reset_interval_h = 24;
    periodic_bms_reset_defer_low_soc = false;
    periodic_bms_reset_skip_balancing = false;
    datalayer.battery.status.balancing_status = BALANCING_STATUS_UNKNOWN;
    periodicResetDeferred = false;
    balancingPeriodSkipped = false;
    datalayer.system.status.bms_reset_status = BMS_RESET_IDLE;
    setBatteryPause(false, false, EquipmentStop::UNCHANGED, false);
    InverterOffGridTest::TearDown();
  }
};

TEST_F(InverterOffGridResetTest, PeriodicResetSkippedForAsLongAsOffGrid) {
  handle_inverter_off_grid(true);

  set_millis64(25 * kHourMs);
  handle_BMSpower();
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_IDLE);
  EXPECT_EQ(lastPowerRemovalTime, 25 * kHourMs) << "The period restarts from the skip";

  // Still off grid when the next one falls due: unlike balancing, there is no allowance to use up
  set_millis64(50 * kHourMs);
  handle_BMSpower();
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_IDLE);
  EXPECT_EQ(lastPowerRemovalTime, 50 * kHourMs);
  EXPECT_FALSE(emulator_pause_request_ON) << "A skipped reset must not pause the battery";

  // Back on grid, the reset runs a full period after the last skip
  handle_inverter_off_grid(false);
  set_millis64(60 * kHourMs);
  handle_BMSpower();
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_IDLE);
  set_millis64(75 * kHourMs);
  handle_BMSpower();
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_POWERED_OFF);
}

TEST_F(InverterOffGridResetTest, OffGridSkipLeavesTheBalancingAllowanceAlone) {
  periodic_bms_reset_skip_balancing = true;
  datalayer.battery.status.balancing_status = BALANCING_STATUS_ACTIVE;

  handle_inverter_off_grid(true);
  set_millis64(25 * kHourMs);
  handle_BMSpower();
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_IDLE);
  EXPECT_FALSE(balancingPeriodSkipped);

  // On grid again with balancing still active, the balancing guard gets its one period
  handle_inverter_off_grid(false);
  set_millis64(50 * kHourMs);
  handle_BMSpower();
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_IDLE);
  EXPECT_TRUE(balancingPeriodSkipped);
}

// Off grid wins over a deferral too, and ends it: the next try is a new one.
TEST_F(InverterOffGridResetTest, OffGridEndsADeferral) {
  periodic_bms_reset_defer_low_soc = true;
  datalayer.battery.status.real_soc = 1000;

  set_millis64(25 * kHourMs);
  handle_BMSpower();
  ASSERT_TRUE(periodicResetDeferred);

  handle_inverter_off_grid(true);
  set_millis64(26 * kHourMs);
  datalayer.battery.status.real_soc = 5000;
  handle_BMSpower();
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_IDLE);
  EXPECT_FALSE(periodicResetDeferred);
  EXPECT_EQ(lastPowerRemovalTime, 26 * kHourMs);
}

TEST_F(InverterOffGridResetTest, SettingOffLetsThePeriodicResetRun) {
  inverter_off_grid_keep_battery = false;
  handle_inverter_off_grid(true);

  set_millis64(25 * kHourMs);
  handle_BMSpower();
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_POWERED_OFF);
}

// "Perform a BMS Power reset now" on the settings page calls start_bms_reset() directly: a reset
// asked for by hand goes ahead off grid as well.
TEST_F(InverterOffGridResetTest, ResetStartedByHandStillRuns) {
  periodic_bms_reset = false;
  remote_bms_reset = true;
  handle_inverter_off_grid(true);

  start_bms_reset();
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_POWERED_OFF);
}

}  // namespace

/* The BYD Atto 3's balancing cycle opens the pack for the hold time after a full charge. Off grid
   the pack is all the backed up loads have, so a cycle does not start then, and one under way closes
   the pack again at once. A friend of the driver, so it can set the cycle up without a charge session
   and step it on its own. */
struct BydAttoBalancingProbe {
  static constexpr uint8_t IDLE = BydAttoBattery::BALANCING_IDLE;
  static constexpr uint8_t OPENING = BydAttoBattery::BALANCING_OPENING;
  static constexpr uint8_t WAITING = BydAttoBattery::BALANCING_WAITING;
  static constexpr uint8_t CLOSING = BydAttoBattery::BALANCING_CLOSING;

  BydAttoBattery battery;
  unsigned long now = 100000;

  // Balancing on, and the pack resting closed after a full charge, as a termination leaves it
  BydAttoBalancingProbe() {
    datalayer_extended.bydAtto3.balancing_enabled = true;
    datalayer_extended.bydAtto3.balancing_hold_minutes = 30;
    datalayer.battery.status.current_dA = 0;
    battery.contactor_feedback = BydAttoBattery::BMS_FEEDBACK_MAIN_CLOSED;
    battery.contactorState = BydAttoBattery::CONTACTORS_ACTIVE;
    battery.chargeSessionState = BydAttoBattery::CHG_SESSION_HOLD;
    battery.chargeSessionTerminated = true;
  }
  ~BydAttoBalancingProbe() { datalayer_extended.bydAtto3.balancing_enabled = false; }

  // What confirm_charge_termination() does with balancing on
  void arm() {
    battery.balancingState = BydAttoBattery::BALANCING_ARMED;
    battery.balancingStateMillis = now;
  }

  void run_s(unsigned seconds) {
    for (unsigned s = 0; s < seconds; s++) {
      now += 1000;
      battery.handle_balancing(now);
    }
  }

  // To the end of the settle time, with the open then under way as the contactor machine takes it up
  void run_until_opening() {
    run_s(10);
    ASSERT_EQ(state(), OPENING);
    battery.requestContactorOpen = false;
    battery.contactorState = BydAttoBattery::CONTACTORS_AWAIT_ZERO_CURRENT;
  }

  // The pack has opened and gone to standby, as 0x344 reports it
  void pack_opened() {
    battery.contactor_feedback = 0;
    battery.contactorState = BydAttoBattery::CONTACTORS_STANDBY;
  }

  uint8_t state() const { return battery.balancingState; }
  bool open_requested() const { return battery.requestContactorOpen; }
  bool close_requested() const { return battery.requestContactorClose; }
  bool cycle_done() const { return battery.balancingCycleDone; }
};

namespace {

TEST_F(InverterOffGridTest, BydAttoBalancingOpensThePackOnGrid) {
  BydAttoBalancingProbe probe;
  probe.arm();
  probe.run_s(10);
  EXPECT_EQ(probe.state(), BydAttoBalancingProbe::OPENING);
  EXPECT_TRUE(probe.open_requested());
}

// The next full charge after the outage still gets its cycle.
TEST_F(InverterOffGridTest, BydAttoBalancingSkippedOffGrid) {
  BydAttoBalancingProbe probe;
  handle_inverter_off_grid(true);
  probe.arm();
  probe.run_s(10);
  EXPECT_EQ(probe.state(), BydAttoBalancingProbe::IDLE);
  EXPECT_FALSE(probe.open_requested());
  EXPECT_FALSE(probe.cycle_done()) << "A skipped cycle must not count as done";

  handle_inverter_off_grid(false);
  probe.arm();
  probe.run_s(10);
  EXPECT_EQ(probe.state(), BydAttoBalancingProbe::OPENING);
  EXPECT_TRUE(probe.open_requested());
}

TEST_F(InverterOffGridTest, BydAttoBalancingOpenCalledOffWhenGoingOffGrid) {
  BydAttoBalancingProbe probe;
  probe.arm();
  probe.run_until_opening();

  handle_inverter_off_grid(true);
  probe.run_s(1);
  EXPECT_EQ(probe.state(), BydAttoBalancingProbe::CLOSING);
  EXPECT_TRUE(probe.close_requested()) << "Cancels the wind-down before the pack opens";
}

TEST_F(InverterOffGridTest, BydAttoBalancingHoldEndsWhenGoingOffGrid) {
  BydAttoBalancingProbe probe;
  probe.arm();
  probe.run_until_opening();
  probe.pack_opened();
  probe.run_s(60);
  ASSERT_EQ(probe.state(), BydAttoBalancingProbe::WAITING);
  ASSERT_FALSE(probe.close_requested());

  handle_inverter_off_grid(true);
  probe.run_s(1);
  EXPECT_EQ(probe.state(), BydAttoBalancingProbe::CLOSING);
  EXPECT_TRUE(probe.close_requested()) << "Closes at once, not when the 30 minutes are up";
}

TEST_F(InverterOffGridTest, BydAttoBalancingRunsOffGridWithTheSettingOff) {
  BydAttoBalancingProbe probe;
  inverter_off_grid_keep_battery = false;
  handle_inverter_off_grid(true);
  probe.arm();
  probe.run_s(10);
  EXPECT_EQ(probe.state(), BydAttoBalancingProbe::OPENING);
}

}  // namespace

/* A restart pauses the battery for up to ten seconds before the reboot. Asked for by the inverter,
   off grid it is declined even when "Accept reboot command from inverter" is on, and reported the
   same way as one that setting declines. */
class BydModbusRebootProbe : public BydModbusInverter {
 public:
  using BydModbusInverter::mbPV;
};

namespace {

TEST_F(InverterOffGridTest, BydModbusRestartDeclinedOffGrid) {
  user_selected_accept_inverter_reboot = true;
  handle_inverter_off_grid(true);
  BydModbusRebootProbe inverter;
  inverter.mbPV[407] = 1;
  inverter.update_values();
  EXPECT_EQ(get_event_pointer(EVENT_INVERTER_REBOOT_DECLINED)->state, EVENT_STATE_ACTIVE);
  EXPECT_EQ(get_event_pointer(EVENT_INVERTER_REBOOT_DECLINED)->data, 1);
  EXPECT_EQ(get_event_pointer(EVENT_RESTARTING)->state, EVENT_STATE_INACTIVE);
  EXPECT_FALSE(emulator_pause_request_ON);
}

TEST_F(InverterOffGridTest, RestartDeclinedMessageMentionsOffGrid) {
  const std::string on = get_event_message_string(EVENT_INVERTER_REBOOT_DECLINED).c_str();
  EXPECT_NE(on.find("off grid"), std::string::npos);

  inverter_off_grid_keep_battery = false;
  const std::string off = get_event_message_string(EVENT_INVERTER_REBOOT_DECLINED).c_str();
  EXPECT_EQ(off.find("off grid"), std::string::npos);
}

}  // namespace

/* An MQTT SET_LIMITS discharge limit holds the battery back for later. Off grid that would leave the
   house short, so the limit is set aside until the inverter is back on grid, and the manual limit
   applies meanwhile. The remote charge limit stays. */
namespace {

class InverterOffGridLimitsTest : public InverterOffGridTest {
 protected:
  void SetUp() override {
    InverterOffGridTest::SetUp();
    // The global DataLayerResetListener has already reset datalayer and deleted the packs.
    datalayer.battery_settings.soc_scaling_active = false;
    datalayer.system.info.configured_batteries = 1;
    battery2_detected = false;
    battery3_detected = false;
    emulator_pause_request_ON = false;
    datalayer.battery.status.voltage_dV = 3700;
    datalayer.battery.status.max_charge_power_W = 10000;
    datalayer.battery.status.max_discharge_power_W = 10000;
    datalayer.battery_settings.max_user_set_discharge_dA = 200;  // 20.0 A by hand
    // As an automation holding the battery for later leaves them
    datalayer.battery_settings.remote_settings_limit_charge = true;
    datalayer.battery_settings.max_remote_set_charge_dA = 50;
    datalayer.battery_settings.remote_settings_limit_discharge = true;
    datalayer.battery_settings.max_remote_set_discharge_dA = 0;
  }

  static void run_cycle() {
    update_aggregate_values();
    update_aggregate_limits();
  }
};

TEST_F(InverterOffGridLimitsTest, RemoteDischargeLimitSetAsideOffGrid) {
  run_cycle();
  ASSERT_EQ(datalayer.aggregate.max_discharge_current_dA, 0);

  handle_inverter_off_grid(true);
  run_cycle();
  EXPECT_FALSE(remote_discharge_cap_active());
  EXPECT_EQ(datalayer.aggregate.max_discharge_current_dA, 200) << "The manual limit applies instead";
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 7400u);  // 20.0 A at 370.0 V
  EXPECT_EQ(datalayer.aggregate.max_charge_current_dA, 50) << "The remote charge limit stays";

  handle_inverter_off_grid(false);
  run_cycle();
  EXPECT_TRUE(remote_discharge_cap_active());
  EXPECT_EQ(datalayer.aggregate.max_discharge_current_dA, 0) << "Back on grid, while it lasts";
}

TEST_F(InverterOffGridLimitsTest, RemoteDischargeLimitKeptWithTheSettingOff) {
  inverter_off_grid_keep_battery = false;
  handle_inverter_off_grid(true);
  run_cycle();
  EXPECT_TRUE(remote_discharge_cap_active());
  EXPECT_EQ(datalayer.aggregate.max_discharge_current_dA, 0);
}

}  // namespace

/* The input's debounce. A change counts once it has held for a second; with the port's return_delay,
   the return to on grid only once it has held that long, for a signal that comes back before the
   inverter does - the grid's own voltage, sensed ahead of the inverter. */
namespace {

TEST(InverterOffGridDebounce, FirstReadingCountsAtOnce) {
  OffGridDebounce off;
  EXPECT_TRUE(off.update(true, 5000, 0));
  OffGridDebounce on;
  EXPECT_FALSE(on.update(false, 5000, 300000)) << "Booting with the grid there, the delay does not apply";
}

TEST(InverterOffGridDebounce, ChangeCountsAfterASecond) {
  OffGridDebounce debounce;
  debounce.update(false, 0, 0);
  EXPECT_FALSE(debounce.update(true, 100, 0));
  EXPECT_FALSE(debounce.update(true, 1099, 0));
  EXPECT_TRUE(debounce.update(true, 1100, 0));
  EXPECT_TRUE(debounce.update(false, 5000, 0));
  EXPECT_TRUE(debounce.update(false, 5999, 0));
  EXPECT_FALSE(debounce.update(false, 6000, 0));
}

TEST(InverterOffGridDebounce, ReturnDelayHoldsOffGrid) {
  const uint32_t delay_ms = 120000;
  OffGridDebounce debounce;
  debounce.update(true, 0, delay_ms);
  EXPECT_TRUE(debounce.update(false, 10000, delay_ms));
  EXPECT_TRUE(debounce.update(false, 11000, delay_ms)) << "Not back after the usual second";
  EXPECT_TRUE(debounce.update(false, 129999, delay_ms));
  EXPECT_FALSE(debounce.update(false, 130000, delay_ms));
}

TEST(InverterOffGridDebounce, ReturnDelayStartsOverWhenTheSignalComesBack) {
  const uint32_t delay_ms = 60000;
  OffGridDebounce debounce;
  debounce.update(true, 0, delay_ms);
  debounce.update(false, 1000, delay_ms);
  debounce.update(true, 30000, delay_ms);
  EXPECT_TRUE(debounce.update(false, 30500, delay_ms));
  EXPECT_TRUE(debounce.update(false, 90499, delay_ms)) << "Counted from the last return";
  EXPECT_FALSE(debounce.update(false, 90500, delay_ms));
}

TEST(InverterOffGridDebounce, ReturnDelayLeavesGoingOffGridAlone) {
  OffGridDebounce debounce;
  debounce.update(false, 0, 300000);
  EXPECT_FALSE(debounce.update(true, 1000, 300000));
  EXPECT_TRUE(debounce.update(true, 2000, 300000));
}

TEST(InverterOffGridDebounce, ReturnDelayAcrossMillisWrap) {
  const uint32_t delay_ms = 120000;
  const uint32_t back = UINT32_MAX - 5000;
  OffGridDebounce debounce;
  debounce.update(true, back - 1000, delay_ms);
  debounce.update(false, back, delay_ms);
  EXPECT_TRUE(debounce.update(false, back + delay_ms - 1, delay_ms));
  EXPECT_FALSE(debounce.update(false, back + delay_ms, delay_ms));
}

}  // namespace
