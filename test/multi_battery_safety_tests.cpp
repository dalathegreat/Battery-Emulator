#include <gtest/gtest.h>

#include <array>
#include <string>
#include <utility>

#include "../Software/src/battery/BATTERIES.h"
#include "../Software/src/battery/TEST-FAKE-BATTERY.h"
#include "../Software/src/datalayer/battery_aggregate.h"
#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/devboard/safety/safety.h"
#include "../Software/src/devboard/safety/tesla_lfp_soc100.h"
#include "../Software/src/devboard/utils/events.h"

/* Packs 2 and 3 are held to the same safety layer as pack 1. Every joined pack takes its share of
   whatever current the inverter pushes or pulls, so a cell at its limit in any one pack has to
   stop the whole installation - which the limits do once they reach the aggregate the inverter
   reads. Until v8.2.0 a pack 2 cell excursion faulted the system; after it, packs 2 and 3 only
   raised a warning and kept charging and discharging. */

namespace {

// A pack whose integration finds its own SOC implausible, as the LEAF's can
class ImplausibleSocBattery : public TestFakeBattery {
 public:
  explicit ImplausibleSocBattery(DATALAYER_BATTERY_TYPE* pack) : TestFakeBattery(pack, CAN_Interface::CAN_NATIVE) {}
  bool soc_plausible() override { return false; }
};

class MultiBatterySafetyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The global DataLayerResetListener has already reset datalayer and events and deleted the packs.
    init_events();  // Event levels are only assigned here, and the critical events have to fault
    battery = new TestFakeBattery();
    battery2 = new TestFakeBattery(&datalayer.battery2, CAN_Interface::CAN_NATIVE);
    battery3 = new TestFakeBattery(&datalayer.battery3, CAN_Interface::CAN_NATIVE);
    battery2->battery_index = 2;  // Numbered as setup_battery() does, so each reads its own current
    battery3->battery_index = 3;
    datalayer.system.info.configured_batteries = 3;
    datalayer.system.info.CPU_free_heap = 200000;  // Keep the low-heap check quiet
    emulator_pause_request_ON = false;             // Globals other suites leave behind
    emulator_pause_status = NORMAL;
    // The detection latches are globals with no reset inside safety.cpp
    battery_detected = true;
    battery2_detected = true;
    battery3_detected = true;
    datalayer.system.status.battery2_allowed_contactor_closing = true;
    datalayer.system.status.battery3_allowed_contactor_closing = true;

    for (DATALAYER_BATTERY_TYPE* pack : packs()) {
      pack->status.voltage_dV = 3700;
      pack->status.real_soc = 5000;
      pack->status.cell_max_voltage_mV = 3800;
      pack->status.cell_min_voltage_mV = 3750;
    }
    datalayer.aggregate.real_soc = 5000;
    datalayer.aggregate.reported_soc = 5000;

    // The cell latches are statics inside safety.cpp: one healthy pass releases any that an
    // earlier test left set, so these tests do not depend on the order they run in
    run_cycle();
    reset_all_events();
  }

  static std::array<DATALAYER_BATTERY_TYPE*, 3> packs() {
    return {&datalayer.battery, &datalayer.battery2, &datalayer.battery3};
  }

  // One pass of the core loop: the drivers publish fresh BMS limits, then the safety layer runs
  // and the aggregate folds the joined packs into what the inverter is told
  static void run_cycle() {
    const bool detected[3] = {battery_detected, battery2_detected, battery3_detected};
    uint8_t i = 0;
    for (DATALAYER_BATTERY_TYPE* pack : packs()) {
      pack->status.max_charge_power_W = 5000;
      pack->status.max_discharge_power_W = 5000;
      if (detected[i++]) {
        pack->status.CAN_battery_still_alive = CAN_STILL_ALIVE;  // Still talking
      }
    }
    update_machineryprotection(0);
    combine_pack_limits();
    update_aggregate_limits();
  }

  static EVENTS_STATE_TYPE state(EVENTS_ENUM_TYPE event) { return get_event_pointer(event)->state; }
};

}  // namespace

TEST_F(MultiBatterySafetyTest, CellOvervoltageOnPack2StopsChargingTheInstallation) {
  datalayer.battery2.status.cell_max_voltage_mV = datalayer.battery2.info.max_cell_voltage_mV;

  run_cycle();

  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE_BAT2), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.battery2.status.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 5000u);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 0u);
  // Only charging is blocked, and it is a warning: the system keeps running
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 5000u);
  EXPECT_EQ(datalayer.system.status.system_status, ACTIVE);
}

TEST_F(MultiBatterySafetyTest, CellUndervoltageOnPack3StopsDischargingTheInstallation) {
  datalayer.battery3.status.cell_min_voltage_mV = datalayer.battery3.info.min_cell_voltage_mV;

  run_cycle();

  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE_BAT3), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.battery3.status.max_discharge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 5000u);
  EXPECT_EQ(datalayer.system.status.system_status, ACTIVE);
}

// Same hysteresis as pack 1: charging resumes only once the highest cell is 20 mV below the
// ceiling, so it does not chatter at the knee
TEST_F(MultiBatterySafetyTest, Pack2ChargeBlockReleasesOnlyBelowTheHysteresis) {
  const uint16_t ceiling_mV = datalayer.battery2.info.max_cell_voltage_mV;

  datalayer.battery2.status.cell_max_voltage_mV = ceiling_mV;
  run_cycle();
  ASSERT_EQ(datalayer.aggregate.max_charge_power_W, 0u);

  datalayer.battery2.status.cell_max_voltage_mV = ceiling_mV - 10;
  run_cycle();
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 0u);

  datalayer.battery2.status.cell_max_voltage_mV = ceiling_mV - 21;
  run_cycle();
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 5000u);
}

// Each pack has its own latch: one pack dropping back below its ceiling must not release the
// block another pack still needs
TEST_F(MultiBatterySafetyTest, OnePackReleasingDoesNotReleaseAnother) {
  datalayer.battery2.status.cell_max_voltage_mV = datalayer.battery2.info.max_cell_voltage_mV;
  datalayer.battery3.status.cell_max_voltage_mV = datalayer.battery3.info.max_cell_voltage_mV;
  run_cycle();

  datalayer.battery3.status.cell_max_voltage_mV = 3800;
  datalayer.battery2.status.cell_max_voltage_mV = datalayer.battery2.info.max_cell_voltage_mV - 10;
  run_cycle();

  EXPECT_EQ(datalayer.battery3.status.max_charge_power_W, 5000u);
  EXPECT_EQ(datalayer.battery2.status.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 0u);
}

TEST_F(MultiBatterySafetyTest, CriticalCellOvervoltageOnPack2FaultsTheSystem) {
  datalayer.battery2.status.cell_max_voltage_mV = datalayer.battery2.info.max_cell_voltage_mV + 100;

  run_cycle();
  run_cycle();  // The fault zeroes pack 1 from the next pass on

  EXPECT_EQ(state(EVENT_CELL_CRITICAL_OVER_VOLTAGE_BAT2), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CELL_CRITICAL_OVER_VOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.system.status.system_status, FAULT);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 0u);
}

TEST_F(MultiBatterySafetyTest, CriticalCellUndervoltageOnPack3FaultsTheSystem) {
  datalayer.battery3.status.cell_min_voltage_mV = datalayer.battery3.info.min_cell_voltage_mV - 100;

  run_cycle();
  run_cycle();

  EXPECT_EQ(state(EVENT_CELL_CRITICAL_UNDER_VOLTAGE_BAT3), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CELL_CRITICAL_UNDER_VOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.system.status.system_status, FAULT);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 0u);
}

// A pack that has not spoken yet still holds its 3700 mV power-on default, which is above an LFP
// ceiling. That is not a measurement and must not trip anything; its first real reading is.
TEST_F(MultiBatterySafetyTest, SilentPackDefaultsAreNotCheckedButItsReadingsAre) {
  battery2_detected = false;
  datalayer.battery2.info.max_cell_voltage_mV = 3650;
  datalayer.battery2.status.cell_max_voltage_mV = 3700;
  datalayer.battery2.status.cell_min_voltage_mV = 3700;

  run_cycle();

  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE_BAT2), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.battery2.status.max_charge_power_W, 5000u);

  // The pack speaks, and its reading is at the ceiling
  datalayer.battery2.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  datalayer.battery2.status.cell_max_voltage_mV = 3650;
  datalayer.battery2.status.cell_min_voltage_mV = 3600;
  run_cycle();

  EXPECT_TRUE(battery2_detected);
  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE_BAT2), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.battery2.status.max_charge_power_W, 0u);
}

// The pack is named in the event text, and pack 1 keeps the event name it always had
TEST_F(MultiBatterySafetyTest, CellEventsNameThePack) {
  datalayer.battery.status.cell_max_voltage_mV = datalayer.battery.info.max_cell_voltage_mV;
  datalayer.battery3.status.cell_max_voltage_mV = datalayer.battery3.info.max_cell_voltage_mV;

  run_cycle();

  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE), EVENT_STATE_ACTIVE);
  EXPECT_STREQ(get_event_enum_string(EVENT_CELL_OVER_VOLTAGE), "CELL_OVER_VOLTAGE");
  const std::string pack3_message = get_event_message_string(EVENT_CELL_OVER_VOLTAGE_BAT3).c_str();
  EXPECT_NE(pack3_message.find("(Battery 3)"), std::string::npos);
}

// The joined packs share one link but not one design window. A pack with a lower ceiling than
// pack 1 has to stop charging at its own ceiling.
TEST_F(MultiBatterySafetyTest, Pack2OverItsDesignVoltageStopsCharging) {
  datalayer.battery2.info.max_design_voltage_dV = 3900;
  for (DATALAYER_BATTERY_TYPE* pack : packs()) {
    pack->status.voltage_dV = 3950;  // Inside pack 1's window, above pack 2's
  }

  run_cycle();

  EXPECT_EQ(state(EVENT_BATTERY2_OVERVOLTAGE), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_BATTERY_OVERVOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.battery2.status.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 5000u);

  // Back inside the window: the warning clears and charging resumes
  for (DATALAYER_BATTERY_TYPE* pack : packs()) {
    pack->status.voltage_dV = 3850;
  }
  run_cycle();

  EXPECT_EQ(state(EVENT_BATTERY2_OVERVOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 5000u);
}

TEST_F(MultiBatterySafetyTest, Pack3UnderItsDesignVoltageStopsDischarging) {
  datalayer.battery3.status.voltage_dV = datalayer.battery3.info.min_design_voltage_dV - 1;

  run_cycle();

  EXPECT_EQ(state(EVENT_BATTERY3_UNDERVOLTAGE), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_BATTERY_UNDERVOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.battery3.status.max_discharge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 5000u);
}

// Tesla: with open contactors the voltage is about 10 V. No warning, but still no discharge
TEST_F(MultiBatterySafetyTest, VoltageBehindOpenContactorsIsNotAnUndervoltage) {
  auto& pack = datalayer.battery;
  pack.status.voltage_dV = 106;
  run_cycle();
  EXPECT_EQ(state(EVENT_BATTERY_UNDERVOLTAGE), EVENT_STATE_ACTIVE);
  pack.status.voltage_is_output_side = true;  // A warning from before the opening goes away
  run_cycle();
  EXPECT_EQ(state(EVENT_BATTERY_UNDERVOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(pack.status.max_discharge_power_W, 0u);
  pack.status.cell_min_voltage_mV = pack.info.min_cell_voltage_mV - 1;
  run_cycle();
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE), EVENT_STATE_ACTIVE);  // A really low battery still shows
}

// While the cell deviation event was shared, battery 2 and 3 being fine cleared the warning
// battery 1 had raised, in the same pass
TEST_F(MultiBatterySafetyTest, HealthyPackDoesNotClearAnotherPacksCellDeviation) {
  datalayer.battery.status.cell_max_voltage_mV = 4000;
  datalayer.battery.status.cell_min_voltage_mV = 3400;  // 600 mV, the limit is 500 mV

  run_cycle();

  EXPECT_EQ(state(EVENT_CELL_DEVIATION_HIGH), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CELL_DEVIATION_HIGH_BAT2), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_CELL_DEVIATION_HIGH_BAT3), EVENT_STATE_INACTIVE);

  // Each pack clears only its own
  datalayer.battery2.status.cell_min_voltage_mV = 3200;
  run_cycle();
  datalayer.battery.status.cell_min_voltage_mV = 3750;
  run_cycle();

  EXPECT_EQ(state(EVENT_CELL_DEVIATION_HIGH), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_CELL_DEVIATION_HIGH_BAT2), EVENT_STATE_ACTIVE);
}

// Every pair of packs is compared for the one shared SOH difference event. A battery 3 within
// range used to clear the warning battery 2 had just raised.
TEST_F(MultiBatterySafetyTest, Pack3WithinRangeDoesNotClearPack2SohDifference) {
  datalayer.battery.status.soh_pptt = 9000;
  datalayer.battery2.status.soh_pptt = 6000;  // 30 % apart, the limit is 25 %
  datalayer.battery3.status.soh_pptt = 8800;

  run_cycle();

  EXPECT_EQ(state(EVENT_SOH_DIFFERENCE), EVENT_STATE_ACTIVE);

  datalayer.battery2.status.soh_pptt = 8500;
  run_cycle();

  EXPECT_EQ(state(EVENT_SOH_DIFFERENCE), EVENT_STATE_INACTIVE);
}

// Battery 2 and 3 are compared with each other too. Each is within range of battery 1 here, but
// they are 40 % apart, which only comparing them with battery 1 never caught.
TEST_F(MultiBatterySafetyTest, SohDifferenceBetweenPack2AndPack3IsReported) {
  datalayer.battery.status.soh_pptt = 7000;
  datalayer.battery2.status.soh_pptt = 5000;
  datalayer.battery3.status.soh_pptt = 9000;

  run_cycle();

  EXPECT_EQ(state(EVENT_SOH_DIFFERENCE), EVENT_STATE_ACTIVE);
}

// A pack still holding the 9900 power-on default is left out, and the packs with a reading are
// still compared. With no pair left to compare, the event stays as it was.
TEST_F(MultiBatterySafetyTest, SohDifferenceLeavesOutAPackAtItsDefault) {
  datalayer.battery.status.soh_pptt = 9900;
  datalayer.battery2.status.soh_pptt = 6000;  // 30 % apart from pack 3
  datalayer.battery3.status.soh_pptt = 9000;

  run_cycle();

  EXPECT_EQ(state(EVENT_SOH_DIFFERENCE), EVENT_STATE_ACTIVE);

  datalayer.battery3.status.soh_pptt = 9900;
  run_cycle();

  EXPECT_EQ(state(EVENT_SOH_DIFFERENCE), EVENT_STATE_ACTIVE);
}

// The low SOH error judges the SOH the inverter is sent, the weakest pack's. Pack 1 alone used to
// decide, so a worn out pack 2 or 3 never raised it.
TEST_F(MultiBatterySafetyTest, LowSohOnPack2RaisesTheLowSohError) {
  datalayer.battery.status.soh_pptt = 9000;
  datalayer.battery2.status.soh_pptt = 2000;
  datalayer.battery3.status.soh_pptt = 8500;

  update_aggregate_values();
  run_cycle();

  EXPECT_EQ(state(EVENT_SOH_LOW), EVENT_STATE_ACTIVE);
  EXPECT_EQ(get_event_pointer(EVENT_SOH_LOW)->data, 2000);

  datalayer.battery2.status.soh_pptt = 8000;
  update_aggregate_values();
  run_cycle();

  EXPECT_EQ(state(EVENT_SOH_LOW), EVENT_STATE_INACTIVE);
}

// A pack that has not decoded its SOH yet is not part of what the inverter is sent, so it cannot
// raise the error either
TEST_F(MultiBatterySafetyTest, UndecodedSohDoesNotRaiseTheLowSohError) {
  datalayer.battery.status.soh_pptt = 9000;
  datalayer.battery2.status.soh_available = false;
  datalayer.battery2.status.soh_pptt = 0;
  datalayer.battery3.status.soh_pptt = 8500;

  update_aggregate_values();
  run_cycle();

  EXPECT_EQ(state(EVENT_SOH_LOW), EVENT_STATE_INACTIVE);
}

// Every pack's integration is asked whether its SOC is plausible, and the pack that answers no is
// the one named. Only pack 1 used to be asked.
TEST_F(MultiBatterySafetyTest, ImplausibleSocOnPack3IsReportedForPack3) {
  delete battery3;
  battery3 = new ImplausibleSocBattery(&datalayer.battery3);
  datalayer.battery3.status.real_soc = 4200;

  run_cycle();

  EXPECT_EQ(state(EVENT_SOC_PLAUSIBILITY_ERROR_BAT3), EVENT_STATE_ACTIVE);
  EXPECT_EQ(get_event_pointer(EVENT_SOC_PLAUSIBILITY_ERROR_BAT3)->data, 4200);
  EXPECT_EQ(state(EVENT_SOC_PLAUSIBILITY_ERROR), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_SOC_PLAUSIBILITY_ERROR_BAT2), EVENT_STATE_INACTIVE);
}

// The inverter is held to every pack's own limits, and the pack it overruns is the one named.
// Only pack 1 used to be checked.
TEST_F(MultiBatterySafetyTest, ChargeLimitOverrunOnPack2IsReportedForPack2) {
  datalayer.battery2.status.current_dA = 200;  // 7400 W into pack 2 at 370.0 V, its limit is 5000 W

  for (uint8_t pass = 0; pass <= MAX_CHARGE_DISCHARGE_LIMIT_FAILURES + 1; pass++) {
    run_cycle();
  }

  EXPECT_EQ(state(EVENT_CHARGE_LIMIT_EXCEEDED_BAT2), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CHARGE_LIMIT_EXCEEDED), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_CHARGE_LIMIT_EXCEEDED_BAT3), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_DISCHARGE_LIMIT_EXCEEDED_BAT2), EVENT_STATE_INACTIVE);

  // Back within its limit, pack 2's alert clears
  datalayer.battery2.status.current_dA = 0;
  run_cycle();

  EXPECT_EQ(state(EVENT_CHARGE_LIMIT_EXCEEDED_BAT2), EVENT_STATE_INACTIVE);
}

// A pause clears every pack's alert on the way in, not only pack 1's
TEST_F(MultiBatterySafetyTest, PauseClearsADischargeLimitAlertOnPack3) {
  datalayer.battery3.status.current_dA = -200;  // 7400 W out of pack 3, its limit is 5000 W

  for (uint8_t pass = 0; pass <= MAX_CHARGE_DISCHARGE_LIMIT_FAILURES + 1; pass++) {
    run_cycle();
  }
  ASSERT_EQ(state(EVENT_DISCHARGE_LIMIT_EXCEEDED_BAT3), EVENT_STATE_ACTIVE);

  emulator_pause_request_ON = true;
  run_cycle();
  emulator_pause_request_ON = false;

  EXPECT_EQ(state(EVENT_DISCHARGE_LIMIT_EXCEEDED_BAT3), EVENT_STATE_INACTIVE);
}

// Battery full follows the SOC the inverter is sent, which a full pack 2 can bring to 100 % on its
// own. The event is about the installation and names no pack, and charging stops for all of them.
TEST_F(MultiBatterySafetyTest, FullInstallationNamesNoPack) {
  datalayer.battery_settings.soc_scaling_active = false;
  datalayer.battery.status.real_soc = 9950;
  datalayer.battery2.status.real_soc = 10000;
  datalayer.battery3.status.real_soc = 9950;

  update_aggregate_values();
  run_cycle();

  EXPECT_EQ(state(EVENT_BATTERY_FULL), EVENT_STATE_ACTIVE);
  const std::string message = get_event_message_string(EVENT_BATTERY_FULL).c_str();
  EXPECT_EQ(message.find("(Battery"), std::string::npos) << message;
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 5000u);
}

// Some BMSes report a little over 100% at the top of charge, which has to count as full too
TEST_F(MultiBatterySafetyTest, ASocAbove100PercentIsFullAndJustBelowIsNot) {
  datalayer.battery_settings.soc_scaling_active = false;
  for (auto [soc, full] : {std::pair<uint16_t, bool>{10200, true}, {9999, false}}) {
    SCOPED_TRACE(soc);
    datalayer.battery2.status.real_soc = soc;
    update_aggregate_values();
    run_cycle();

    EXPECT_EQ(state(EVENT_BATTERY_FULL) == EVENT_STATE_ACTIVE, full);
    EXPECT_EQ(datalayer.aggregate.max_charge_power_W, full ? 0u : 5000u);
    datalayer.battery2.status.real_soc = 5000;  // Clears the full flag for the next row
    update_aggregate_values();
    run_cycle();
    reset_all_events();
  }
}

TEST_F(MultiBatterySafetyTest, EmptyInstallationNamesNoPack) {
  datalayer.battery_settings.soc_scaling_active = false;
  datalayer.battery3.status.real_soc = 0;

  update_aggregate_values();
  run_cycle();

  EXPECT_EQ(state(EVENT_BATTERY_EMPTY), EVENT_STATE_ACTIVE);
  const std::string message = get_event_message_string(EVENT_BATTERY_EMPTY).c_str();
  EXPECT_EQ(message.find("(Battery"), std::string::npos) << message;
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 5000u);
}

// A BMS can report its pack full whatever the SOC reads, as the LEAF's does at 92-96 %. A pack on
// the DC link reporting so raises the installation's event, one held out of the link does not, and
// the event clears once no pack on the link reports it any more.
TEST_F(MultiBatterySafetyTest, BmsReportedFullRaisesBatteryFullForPacksOnTheLink) {
  datalayer.system.status.battery3_allowed_contactor_closing = false;
  datalayer.battery3.status.bms_reports_full = true;
  run_cycle();
  EXPECT_EQ(state(EVENT_BATTERY_FULL), EVENT_STATE_INACTIVE);

  datalayer.battery2.status.bms_reports_full = true;
  run_cycle();
  EXPECT_EQ(state(EVENT_BATTERY_FULL), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 0u);

  datalayer.battery2.status.bms_reports_full = false;
  run_cycle();
  EXPECT_EQ(state(EVENT_BATTERY_FULL), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 5000u);
}

TEST_F(MultiBatterySafetyTest, BmsReportedEmptyRaisesBatteryEmpty) {
  datalayer.battery2.status.bms_reports_empty = true;

  run_cycle();

  EXPECT_EQ(state(EVENT_BATTERY_EMPTY), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 5000u);
}

/* The cell warnings used to stay active until a restart or "Clear events", long after the cell
   had come back. Each warning follows its block and the block's hysteresis. */
TEST_F(MultiBatterySafetyTest, CellOvervoltageClearsWithTheChargeBlock) {
  const uint16_t ceiling_mV = datalayer.battery.info.max_cell_voltage_mV;

  datalayer.battery.status.cell_max_voltage_mV = ceiling_mV;
  run_cycle();
  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 0u);

  // Inside the hysteresis band: still blocked, still reported
  datalayer.battery.status.cell_max_voltage_mV = ceiling_mV - 20;
  run_cycle();
  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 0u);

  // Below it: the block releases and the warning goes with it
  datalayer.battery.status.cell_max_voltage_mV = ceiling_mV - 21;
  run_cycle();
  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 5000u);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 5000u);
}

// "Balancing at full charge" (Tesla LFP) charges again 60 mV per cell below the limits, 388.0 -> 381.6 V and 3650 -> 3590 mV
TEST_F(MultiBatterySafetyTest, BalancingAtFullChargeWaitsLongerBeforeChargingAgain) {
  const auto saved_type = user_selected_battery_type;
  const auto saved_chemistry = user_selected_battery_chemistry;
  user_selected_battery_type = BatteryType::TeslaModel3Y;
  user_selected_battery_chemistry = battery_chemistry_enum::LFP;
  user_selected_tesla_lfp_version = 1;
  auto& pack = datalayer.battery;
  pack.info.number_of_cells = 108;
  pack.info.max_design_voltage_dV = 3880;
  pack.info.max_cell_voltage_mV = 3650;
  auto charge_W = [&](uint16_t voltage_dV, uint16_t cell_mV) {
    pack.status.voltage_dV = voltage_dV;
    pack.status.cell_max_voltage_mV = cell_mV;
    run_cycle();
    return pack.status.max_charge_power_W;
  };
  for (const bool on : {true, false}) {
    user_selected_tesla_lfp_balancing_soc100 = on;
    EXPECT_EQ(charge_W(3881, 3600), 0u);
    EXPECT_EQ(charge_W(3817, 3600), on ? 0u : 5000u);
    EXPECT_EQ(state(EVENT_BATTERY_OVERVOLTAGE), on ? EVENT_STATE_ACTIVE : EVENT_STATE_INACTIVE);
    EXPECT_EQ(charge_W(3816, 3600), 5000u);
    EXPECT_EQ(charge_W(3800, 3650), 0u);
    EXPECT_EQ(charge_W(3800, 3590), on ? 0u : 5000u);
    EXPECT_EQ(charge_W(3800, 3589), 5000u);
  }
  user_selected_battery_type = saved_type;
  user_selected_battery_chemistry = saved_chemistry;
  user_selected_tesla_lfp_version = 0;
}

TEST_F(MultiBatterySafetyTest, CellUndervoltageClearsWithTheDischargeBlock) {
  const uint16_t floor_mV = datalayer.battery.info.min_cell_voltage_mV;

  datalayer.battery.status.cell_min_voltage_mV = floor_mV;
  run_cycle();
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 0u);

  // Inside the hysteresis band: still blocked, still reported
  datalayer.battery.status.cell_min_voltage_mV = floor_mV + 20;
  run_cycle();
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 0u);

  // Above it: the block releases and the warning goes with it
  datalayer.battery.status.cell_min_voltage_mV = floor_mV + 21;
  run_cycle();
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 5000u);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 5000u);
}

// Each pack has its own discharge latch: one pack rising back above its floor must not release
// the block another pack still needs
TEST_F(MultiBatterySafetyTest, OnePackReleasingItsDischargeBlockDoesNotReleaseAnother) {
  datalayer.battery2.status.cell_min_voltage_mV = datalayer.battery2.info.min_cell_voltage_mV;
  datalayer.battery3.status.cell_min_voltage_mV = datalayer.battery3.info.min_cell_voltage_mV;
  run_cycle();

  datalayer.battery3.status.cell_min_voltage_mV = 3750;
  datalayer.battery2.status.cell_min_voltage_mV = datalayer.battery2.info.min_cell_voltage_mV + 10;
  run_cycle();

  EXPECT_EQ(datalayer.battery3.status.max_discharge_power_W, 5000u);
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE_BAT3), EVENT_STATE_INACTIVE);
  EXPECT_EQ(datalayer.battery2.status.max_discharge_power_W, 0u);
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE_BAT2), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 0u);
}

// Each pack clears only its own warning: packs 2 and 3 being healthy in the same pass must not
// clear what pack 1 raised, and pack 1 recovering must not clear pack 2's
TEST_F(MultiBatterySafetyTest, HealthyPackDoesNotClearAnotherPacksCellVoltageEvents) {
  datalayer.battery.status.cell_max_voltage_mV = datalayer.battery.info.max_cell_voltage_mV;
  datalayer.battery.status.cell_min_voltage_mV = datalayer.battery.info.min_cell_voltage_mV;
  run_cycle();
  run_cycle();  // A second pass, so packs 2 and 3 have run after pack 1 more than once

  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE_BAT2), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE_BAT3), EVENT_STATE_INACTIVE);

  datalayer.battery2.status.cell_max_voltage_mV = datalayer.battery2.info.max_cell_voltage_mV;
  datalayer.battery2.status.cell_min_voltage_mV = datalayer.battery2.info.min_cell_voltage_mV;
  datalayer.battery.status.cell_max_voltage_mV = 3800;
  datalayer.battery.status.cell_min_voltage_mV = 3750;
  run_cycle();

  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE_BAT2), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE_BAT2), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.aggregate.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.aggregate.max_discharge_power_W, 0u);
}

// The critical events stay latched by design: the cells coming back clears the warnings only
TEST_F(MultiBatterySafetyTest, CriticalCellEventsStayActiveAfterRecovery) {
  datalayer.battery2.status.cell_max_voltage_mV = datalayer.battery2.info.max_cell_voltage_mV + 100;
  datalayer.battery3.status.cell_min_voltage_mV = datalayer.battery3.info.min_cell_voltage_mV - 100;
  run_cycle();

  datalayer.battery2.status.cell_max_voltage_mV = 3800;
  datalayer.battery3.status.cell_min_voltage_mV = 3750;
  run_cycle();

  EXPECT_EQ(state(EVENT_CELL_OVER_VOLTAGE_BAT2), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_CELL_UNDER_VOLTAGE_BAT3), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_CELL_CRITICAL_OVER_VOLTAGE_BAT2), EVENT_STATE_ACTIVE);
  EXPECT_EQ(state(EVENT_CELL_CRITICAL_UNDER_VOLTAGE_BAT3), EVENT_STATE_ACTIVE);
  EXPECT_EQ(datalayer.system.status.system_status, FAULT);
}
