#include <gtest/gtest.h>

#include <Arduino.h>  // Emul: set_millis64() to control the test clock
#include <functional>
#include <string>

#include "../Software/src/battery/BATTERIES.h"
#include "../Software/src/battery/TEST-FAKE-BATTERY.h"
#include "../Software/src/communication/inverter_off_grid/comm_inverter_off_grid.h"
#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/datalayer/datalayer_extended.h"
#include "../Software/src/devboard/safety/safety.h"
#include "../Software/src/devboard/safety/tesla_lfp_soc100.h"
#include "../Software/src/devboard/utils/events.h"
#include "../Software/src/devboard/utils/system_clock.h"

using State = TeslaLfpSoc100State;

namespace {

const uint32_t MIN = 60, H = 3600;  // In seconds

class TeslaLfpSoc100Test : public ::testing::Test {
 protected:
  void SetUp() override {
    init_events();
    battery = new TestFakeBattery(&datalayer.battery, CAN_Interface::CAN_NATIVE);
    user_selected_battery_type = BatteryType::TeslaModel3Y;
    user_selected_battery_chemistry = battery_chemistry_enum::LFP;
    user_selected_tesla_lfp_version = 1;
    user_selected_tesla_lfp_balancing_soc100 = true;
    prepare();
  }

  void TearDown() override {
    user_selected_tesla_lfp_balancing_soc100 = user_selected_tesla_lfp_balancing_resume = false;
    user_selected_tesla_lfp_balancing_delta_mV = 10;
    user_selected_tesla_lfp_balancing_hours = 0;
    user_selected_battery_type = BatteryType::None;
    user_selected_battery_chemistry = battery_chemistry_enum::NMC;
    user_selected_tesla_lfp_version = 0;
    user_selected_inverter_offgrid = false;
    inverter_off_grid_keep_battery = true;
    handle_inverter_off_grid(false);
    emulator_pause_request_ON = false;
    emulator_pause_status = NORMAL;
    set_millis64(0);
  }

  // In use at 94 % SOC, with an old bleed time from the BMS
  void prepare() {
    reset_all_events();
    reset_tesla_lfp_soc100();
    tesla_lfp_balancing_rearm = 0;
    emulator_pause_request_ON = datalayer.system.info.equipment_stop_active = false;
    datalayer.battery_settings.user_requests_balancing = false;
    pack = &datalayer.battery;
    for (auto* one : {&datalayer.battery, &datalayer.battery2}) {
      one->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      one->status.current_dA = 0;
      one->status.real_soc = 9400;
      one->info.max_cell_voltage_mV = 3650;
      one->info.max_design_voltage_dV = 3880;
      one->status.voltage_dV = 3800;
      one->status.cell_max_voltage_mV = 3500;
      one->status.cell_min_voltage_mV = 3470;
      one->status.balancing_status = BALANCING_STATUS_READY;
      one->status.balancing_time_s = 7096;
    }
    run(1);
  }

  void run(uint32_t seconds) {
    while (seconds--) {
      set_millis64(now += 1000);
      update_tesla_lfp_soc100(now);
      datalayer.system.status.dc_bus_live = !open();
    }
  }

  void cells(uint16_t max_mV, uint16_t min_mV) {
    pack->status.cell_max_voltage_mV = max_mV;
    pack->status.cell_min_voltage_mV = min_mV;
  }

  void bms(bool bleeding, int32_t needed_s) {
    pack->status.balancing_status = bleeding ? BALANCING_STATUS_ACTIVE : BALANCING_STATUS_READY;
    pack->status.balancing_time_s = needed_s;
  }

  void full_charge(uint16_t soc = 9900) {
    pack->status.real_soc = soc;
    cells(3650, 3600);
    run(2);  // Until it has read the old bleed time
    ASSERT_EQ(state(), State::Pulsing);
  }

  // Full charge, the BMS needs 2.5 hours, contactors open, bleeding
  void balance(uint16_t soc = 9900) {
    full_charge(soc);
    bms(false, 9000);
    run(2 * MIN);
    ASSERT_TRUE(open());
    bms(true, 9000);
    run(1);
    ASSERT_EQ(state(), State::Balancing);
  }

  State state() const { return get_tesla_lfp_soc100_state(); }
  std::string text() const { return get_tesla_lfp_soc100_status_text(); }
  bool paused() const { return emulator_pause_request_ON; }
  bool open() const { return datalayer.system.info.equipment_stop_active; }
  static int count(EVENTS_ENUM_TYPE event) { return get_event_pointer(event)->occurences; }

  uint32_t now = 100000;
  DATALAYER_BATTERY_TYPE* pack = &datalayer.battery;
};

}  // namespace

TEST_F(TeslaLfpSoc100Test, FullChargeStartsTheCheck) {
  struct Case {
    const char* name;
    bool starts;
    std::function<void()> change;
  };
  const Case all[] = {
      {"cell limit", true, [&] { cells(3650, 3600); }},
      {"pack voltage limit", true, [&] { pack->status.voltage_dV = 3881; }},
      {"SOC 100 %", true, [&] { pack->status.real_soc = 10000; }},
      {"no limit", false, [&] { pack->status.real_soc = 9990; }},
      {"one cell far ahead", true, [&] { pack->status.real_soc = 5000, cells(3650, 3300); }},
      {"cell limit below 50 %", false, [&] { pack->status.real_soc = 4990, cells(3650, 3300); }},
      {"pack not heard from", false, [&] { pack->status.CAN_battery_still_alive = 0, cells(3650, 3600); }},
      {"manual balancing", false,
       [&] { datalayer.battery_settings.user_requests_balancing = true, cells(3650, 3600); }},
      {"offgrid", false, [&] { user_selected_inverter_offgrid = true, cells(3650, 3600); }},
      {"power cut", false, [&] { handle_inverter_off_grid(true), cells(3650, 3600); }},
      {"setting off", false, [&] { user_selected_tesla_lfp_balancing_soc100 = false, cells(3650, 3600); }},
      {"BYD Blade", true, [&] { user_selected_tesla_lfp_version = 3, cells(3650, 3600); }},
      {"other LFP version", false, [&] { user_selected_tesla_lfp_version = 0, cells(3650, 3600); }},
      {"not LFP", false, [&] { user_selected_battery_chemistry = battery_chemistry_enum::NCA, cells(3650, 3600); }},
      {"other battery", false, [&] { user_selected_battery_type = BatteryType::TeslaModelSX, cells(3650, 3600); }},
  };
  for (const Case& one : all) {
    user_selected_inverter_offgrid = false;
    handle_inverter_off_grid(false);
    SetUp();
    one.change();
    for (int second = 1; second <= 2; second++) {
      run(1);
      EXPECT_EQ(state() == State::Pulsing, one.starts) << one.name;
    }
  }
}

TEST_F(TeslaLfpSoc100Test, PausesThenOpensTheContactorsWithoutCurrent) {
  full_charge();
  EXPECT_EQ(text(), "Balancing: cell limit reached, pulsing allowed for up to 30 min");
  bms(false, 9000);
  run(44);
  EXPECT_EQ(state(), State::Pulsing);
  run(1);
  EXPECT_EQ(text(), "Balancing needed, about 7 h. Opening contactors");
  EXPECT_EQ(state(), State::WaitingForPause);
  run(4);
  EXPECT_FALSE(paused());
  run(1);
  EXPECT_TRUE(paused());
  EXPECT_EQ(state(), State::WaitingForOpen);
  run(14);
  EXPECT_FALSE(open());
  run(1);
  EXPECT_TRUE(open());
  EXPECT_EQ(text(), "Balancing: waiting for the battery to start");
}

// What the BMS says after the stop: seconds of bleeding still needed, one value per 30 s, the last one stays
TEST_F(TeslaLfpSoc100Test, TheBleedTimeDecides) {
  struct Case {
    const char* name;
    std::vector<int32_t> needed_s;
    uint16_t lowest_mV;
    int16_t current_dA;
    uint16_t soc;
    State after_5_min, after_34_min;
  };
  const State Pulsing = State::Pulsing, NotNeeded = State::NotNeeded, WaitingForOpen = State::WaitingForOpen,
              Balancing = State::Balancing, NotStarted = State::NotStarted;  // Nothing bleeds here
  const Case all[] = {
      {"new and high", {7096, 9000}, 3600, 0, 9900, Balancing, NotStarted},
      {"high once", {7096, 9000, 1200}, 3600, 0, 9900, Pulsing, NotNeeded},
      {"new and low", {7096, 1799}, 3600, 0, 9900, Pulsing, NotNeeded},
      {"rises",
       {7096, 1000, 1100, 1200, 1300, 1400, 1500, 1600, 1700, 1800},
       3600,
       0,
       9900,
       WaitingForOpen,
       NotStarted},
      {"old and high", {7096}, 3600, 0, 9900, Pulsing, Pulsing},  // Hours old: a new check follows
      {"old and high, heavily imbalanced", {65535}, 3550, 0, 6000, Balancing, NotStarted},
      {"the same with a current", {65535}, 3550, 5, 9900, Pulsing, Balancing},
      {"old and low", {0}, 3600, 0, 9900, Pulsing, NotNeeded},
      {"low with a current", {7096, 1000}, 3600, 5, 9900, Pulsing, Pulsing},  // It is frozen, so not final
      {"balanced already", {7096, 9000}, 3640, 0, 9900, Pulsing, NotNeeded},
      {"no data, 49 mV", {-1}, 3601, 0, 9900, Pulsing, NotNeeded},
      {"no data with a current", {-1}, 3601, 5, 9900, Pulsing, Pulsing},
      {"no more data", {7096, -1}, 3601, 0, 9900, Pulsing, Pulsing},
      {"no data, 50 mV", {-1}, 3600, 0, 9900, Pulsing, Balancing},
      {"the same at a low SOC", {-1}, 3550, 0, 9400, Pulsing, Pulsing},
  };
  for (const Case& one : all) {
    prepare();
    pack->status.balancing_time_s = one.needed_s[0];
    pack->status.current_dA = one.current_dA;
    full_charge(one.soc);
    cells(3650, one.lowest_mV);
    for (size_t i = 1; i < one.needed_s.size(); i++) {
      pack->status.balancing_time_s = one.needed_s[i];
      run(30);
    }
    run(5 * MIN - (one.needed_s.size() - 1) * 30);
    EXPECT_EQ(state(), one.after_5_min) << one.name;
    run(29 * MIN);
    EXPECT_EQ(state(), one.after_34_min) << one.name;
  }
}

// The main page never speaks about a bleed time that older battery software does not tell
TEST_F(TeslaLfpSoc100Test, NoBleedTimeInTheTextsOfOlderSoftware) {
  bms(false, -1);
  full_charge();
  run(29 * MIN);
  EXPECT_EQ(text(), "Balancing: cell limit reached, pulsing allowed for up to 30 min");
  run(2 * MIN);
  EXPECT_EQ(text(), "Balancing: checking if it is needed");
  run(2 * MIN);
  EXPECT_EQ(text(), "Balancing: opening contactors");
  run(MIN);
  EXPECT_EQ(text(), "Balancing: waiting for the battery to start");
  bms(true, -1);
  run(MIN);
  EXPECT_EQ(text(), "Balancing: active");

  prepare();  // Newer software, the time still moves
  full_charge();
  for (int minute = 1; minute <= 31; minute++) {
    bms(false, 1000 + minute % 2);
    run(MIN);
  }
  EXPECT_EQ(text(), "Balancing: waiting for the bleed time estimate of the battery");
}

// As on 25 Dec on the pack: low after 30 minutes, high enough after 35
TEST_F(TeslaLfpSoc100Test, AMovingBleedTimeGets15MinutesMore) {
  full_charge();
  for (int minute = 1; minute <= 36; minute++) {
    ASSERT_FALSE(paused());
    bms(false, minute * 50);
    run(MIN);
  }
  EXPECT_TRUE(paused());

  prepare();
  full_charge();
  cells(3600, 3550);
  run(5 * MIN);  // The old time does not count
  for (int minute = 6; minute <= 45; minute++) {
    ASSERT_EQ(state(), State::Pulsing);
    bms(false, 1000 + minute % 2);
    run(MIN);
  }
  EXPECT_EQ(state(), State::Armed);  // Not final: a new check at the next stop
}

TEST_F(TeslaLfpSoc100Test, ADischargeCancelsTheCheck) {
  for (uint16_t soc : {10000, 9900, 9700, 6000}) {
    prepare();
    full_charge(soc);
    cells(3400, 3340);
    pack->status.real_soc = std::min(9500, soc - 400);
    run(MIN);
    EXPECT_EQ(state(), State::Pulsing) << soc;
    pack->status.real_soc--;
    bms(false, 9000);
    run(H);
    EXPECT_FALSE(paused()) << soc;
    EXPECT_EQ(text(), "Balancing: waiting for full charge") << soc;
    full_charge(soc);
  }
  datalayer.battery_settings.user_requests_balancing = true;  // "Manual LFP balancing" does too
  run(1);
  EXPECT_EQ(state(), State::Armed);
}

TEST_F(TeslaLfpSoc100Test, WaitsForTheCurrentAndGivesUpAfter5Minutes) {
  battery2 = new TestFakeBattery(&datalayer.battery2, CAN_Interface::CAN_NATIVE);
  full_charge();
  datalayer.battery2.status.balancing_time_s = 9000;
  bms(false, 9000);
  datalayer.battery2.status.current_dA = -10;
  run(50);
  EXPECT_TRUE(paused());
  run(4 * MIN);
  EXPECT_FALSE(open());
  run(MIN);
  EXPECT_FALSE(open());
  EXPECT_FALSE(paused());
  EXPECT_EQ(count(EVENT_BALANCING_CANCELLED), 1);
  EXPECT_EQ(text(), "Balancing: next check after the SOC has been below 95%");
}

TEST_F(TeslaLfpSoc100Test, ResumeBeforeTheOpeningCancelsIt) {
  full_charge();
  bms(false, 9000);
  run(MIN);
  ASSERT_TRUE(paused());
  setBatteryPause(false, false);
  run(H);
  EXPECT_FALSE(open());
  EXPECT_EQ(state(), State::WaitingForRearm);
}

TEST_F(TeslaLfpSoc100Test, BalancingEnds) {
  struct Case {
    const char* name;
    const char* end;  // As on the main page, nullptr = goes on
    std::function<void()> change;
  };
  const char* const done = "Balancing: finished. You can close the contactors";
  const char* const stopped = "Balancing: stopped before it was finished. You can close the contactors";
  const Case all[] = {
      {"the BMS needs no more time", done, [&] { bms(false, 0), run(6 * MIN); }},
      {"no more time, but a rest is shorter", nullptr, [&] { bms(false, 0), run(6 * MIN - 2); }},
      {"no more time, but still bleeding", done, [&] { bms(true, 0), run(H); }},
      {"cell delta of 10 mV", done, [&] { cells(3500, 3490), run(5 * MIN); }},
      {"not for 5 minutes", nullptr, [&] { cells(3500, 3490), run(4 * MIN), cells(3500, 3489), run(4 * MIN); }},
      {"cells on the flat part of the curve", nullptr, [&] { cells(3459, 3449), run(H); }},
      {"30 mV", nullptr, [&] { cells(3530, 3500), run(H); }},
      {"30 mV chosen", done, [&] { user_selected_tesla_lfp_balancing_delta_mV = 30, cells(3530, 3500), run(5 * MIN); }},
      {"the 5 minutes of rest", nullptr, [&] { bms(false, 9000), run(5 * MIN); }},
      {"stopped for an hour", stopped, [&] { bms(false, 9000), run(H); }},
      {"the same with older battery software", done, [&] { bms(false, -1), run(H); }},
      {"not yet", nullptr, [&] { bms(false, -1), run(H - 2); }},
      {"no news for a day", nullptr, [&] { pack->status.balancing_status = BALANCING_STATUS_UNKNOWN, run(24 * H); }},
  };
  for (const Case& one : all) {
    prepare();
    balance();
    EXPECT_EQ(text(), "Balancing: active, about 7 h left");
    one.change();
    run(1);
    EXPECT_EQ(state(), one.end == done      ? State::Finished
                       : one.end == stopped ? State::Stopped
                                            : State::Balancing)
        << one.name;
    EXPECT_EQ(count(EVENT_BALANCING_END), one.end == done) << one.name;
    EXPECT_EQ(count(EVENT_BALANCING_STOPPED_EARLY), one.end == stopped) << one.name;
    if (one.end) {
      run(24 * H);
      EXPECT_TRUE(open()) << one.name;  // By default the user closes them
      EXPECT_EQ(text(), one.end) << one.name;
      set_event(EVENT_12V_LOW, 0, 1);
      EXPECT_NE(text().find("Check the events before you close"), std::string::npos) << one.name;
    }
    setBatteryPause(false, false, EquipmentStop::RESUME);  // By the user, that ends it as well
    run(1);
    EXPECT_EQ(count(EVENT_BALANCING_END), one.end != stopped) << one.name;
    user_selected_tesla_lfp_balancing_delta_mV = 10;
  }
}

TEST_F(TeslaLfpSoc100Test, ClosesTheContactorsAndResumes) {
  user_selected_tesla_lfp_balancing_resume = true;
  for (uint32_t start : {100000u, UINT32_MAX - 60 * 1000}) {  // The second time millis() starts again meanwhile
    now = start;
    prepare();
    balance();
    cells(3500, 3490);
    run(5 * MIN + 1);
    EXPECT_FALSE(open());
    EXPECT_TRUE(paused());
    EXPECT_EQ(text(), "Balancing: closing contactors");
    datalayer.system.status.dc_bus_live = false;
    run(1);
    EXPECT_TRUE(paused());
    run(6);
    EXPECT_FALSE(paused());
    EXPECT_EQ(text(), "Balancing: next check after the SOC has been below 95%");
  }
}

TEST_F(TeslaLfpSoc100Test, LeavesTheContactorsOpen) {
  struct Case {
    const char* name;
    std::function<void()> change;
  };
  const Case all[] = {
      {"stop pressed", [&] { setBatteryPause(true, false, EquipmentStop::STOP); }},
      {"paused by somebody else", [&] { setBatteryPause(true, false); }},
      {"resumed", [&] { setBatteryPause(false, false); }},
      {"error", [&] { set_event(EVENT_CELL_CRITICAL_OVER_VOLTAGE, 0, 1); }},
      {"12 V low", [&] { set_event(EVENT_12V_LOW, 0, 1); }},
      {"welded contactor of pack 2", [&] { set_event(EVENT_CONTACTOR_WELDED, 0, 2); }},
      {"blown fuse", [&] { set_event_latched(EVENT_BATTERY_FUSE, 0, 1); }},
      {"current", [&] { pack->status.current_dA = 10; }},
      {"unticked", [&] { user_selected_tesla_lfp_balancing_resume = false; }},
  };
  for (const Case& one : all) {
    prepare();
    user_selected_tesla_lfp_balancing_resume = true;
    user_selected_tesla_lfp_balancing_hours = 12;
    balance();
    one.change();
    cells(3500, 3490);
    run(5 * MIN + 1);
    EXPECT_EQ(state(), State::Finished) << one.name;
    EXPECT_EQ(count(EVENT_BALANCING_NOT_CLOSED), user_selected_tesla_lfp_balancing_resume) << one.name;
    // Decided once: they must not close later at an unexpected time
    reset_all_events();
    pack->status.current_dA = 0;
    user_selected_tesla_lfp_balancing_resume = true;
    run(24 * H);
    EXPECT_TRUE(open()) << one.name;
  }

  prepare();
  setBatteryPause(true, false);  // Before the check: not ours to end
  balance();
  cells(3500, 3490);
  run(24 * H);
  EXPECT_TRUE(open());
}

// It may well be bleeding, so nothing else than the cell delta or the time ends it
TEST_F(TeslaLfpSoc100Test, ASilentBmsHas12HoursFromItsLastWord) {
  user_selected_tesla_lfp_balancing_resume = true;
  for (const bool bleeding : {true, false}) {
    prepare();
    balance();
    bleeding ? run(3 * H) : (prepare(), full_charge(), bms(false, 9000), run(65));
    pack->status.balancing_status = BALANCING_STATUS_UNKNOWN;
    run(12 * H - 1);
    EXPECT_EQ(text(), bleeding ? "Balancing: active, contactors close in 0 h 0 min"
                               : "Balancing: no balancing data from the battery, contactors close in 0 h 0 min");
    run(1);
    EXPECT_FALSE(open());
    EXPECT_EQ(count(EVENT_BALANCING_END), bleeding);
  }

  prepare();
  user_selected_tesla_lfp_balancing_resume = false;
  full_charge();
  bms(false, 9000);
  run(65);
  pack->status.balancing_status = BALANCING_STATUS_UNKNOWN;
  run(24 * H);
  EXPECT_EQ(text(), "Balancing: contactors open, no balancing data from the battery");
}

TEST_F(TeslaLfpSoc100Test, ABleedCircuitFaultKeepsTheContactorsOpen) {
  battery2 = new TestFakeBattery(&datalayer.battery2, CAN_Interface::CAN_NATIVE);
  user_selected_tesla_lfp_balancing_resume = true;
  user_selected_tesla_lfp_balancing_hours = 5;
  for (auto* tesla : {&datalayer_extended.tesla, &datalayer_extended.tesla_2}) {
    prepare();
    datalayer.battery2.status.cell_min_voltage_mV = 3495;
    balance();
    tesla->BMS_alertMatrixActive[63] = true;  // BMS_a131
    run(6 * H);
    EXPECT_EQ(state(), State::Balancing);  // The hours of the user are over
    EXPECT_FALSE(tesla_lfp_soc100_warning());
    cells(3500, 3490);
    run(5 * MIN);
    EXPECT_EQ(state(), State::Finished);
    EXPECT_TRUE(open());

    prepare();
    full_charge();
    bms(false, 9000);
    run(12 * MIN);
    EXPECT_EQ(text(), "Balancing: did not start. The battery reports a bleed circuit fault (BMS_a131)");
    EXPECT_TRUE(tesla_lfp_soc100_warning());
    run(5 * H);
    EXPECT_TRUE(open());
    tesla->BMS_alertMatrixActive[63] = false;
    run(24 * H);
    EXPECT_TRUE(open());  // Decided once
    setBatteryPause(false, false, EquipmentStop::RESUME);
    run(1);
    EXPECT_FALSE(tesla_lfp_soc100_warning());  // The user has seen it
  }
}

TEST_F(TeslaLfpSoc100Test, ButtonsPressedWhileClosingAreRespected) {
  user_selected_tesla_lfp_balancing_resume = true;
  balance();
  cells(3500, 3490);
  run(5 * MIN + 1);
  ASSERT_EQ(state(), State::Closing);
  setBatteryPause(true, false);
  run(MIN);
  EXPECT_TRUE(paused());
  EXPECT_EQ(state(), State::WaitingForRearm);
}

// A heavily imbalanced pack needs days, the user wants it back every day
TEST_F(TeslaLfpSoc100Test, ClosesAfterTheHoursOfTheUser) {
  user_selected_tesla_lfp_balancing_resume = true;
  user_selected_tesla_lfp_balancing_hours = 5;
  balance(6000);
  EXPECT_EQ(text(), "Balancing: active, contactors close in 4 h 59 min");
  user_selected_tesla_lfp_balancing_hours = 24;  // The BMS needs less
  EXPECT_EQ(text(), "Balancing: active, about 7 h left");
  bms(true, 65535);
  run(1);
  EXPECT_EQ(text(), "Balancing: active, contactors close in 23 h 59 min");
  user_selected_tesla_lfp_balancing_resume = false;
  EXPECT_EQ(text(), "Balancing: active, more than 48 h left");
  user_selected_tesla_lfp_balancing_resume = true;
  user_selected_tesla_lfp_balancing_hours = 2;  // Works at once
  run(2 * H - 5 * MIN);
  EXPECT_TRUE(open());
  EXPECT_EQ(text(), "Balancing: active, contactors close in 0 h 4 min");
  run(5 * MIN);
  EXPECT_FALSE(open());
  EXPECT_EQ(count(EVENT_BALANCING_END), 1);
  run(10);
  EXPECT_EQ(text(), "Balancing: next check after the SOC has been below 56%, or at full charge");
}

TEST_F(TeslaLfpSoc100Test, BalancingDoesNotStart) {
  user_selected_tesla_lfp_balancing_resume = true;
  balance();
  prepare();
  full_charge();
  bms(false, 9000);
  run(12 * MIN);
  EXPECT_EQ(state(), State::NotStarted);
  EXPECT_EQ(count(EVENT_BALANCING_NOT_STARTED), 1);
  EXPECT_EQ(text(), "Balancing: did not start. BMS is resting, contactors close in 3 h 49 min");
  user_selected_tesla_lfp_balancing_hours = 2;
  EXPECT_EQ(text(), "Balancing: did not start. BMS is resting, contactors close in 1 h 49 min");
  user_selected_tesla_lfp_balancing_hours = 0;
  bms(true, 9000);
  run(1);
  EXPECT_EQ(state(), State::Balancing);  // A late start

  prepare();
  full_charge();
  bms(false, 9000);
  run(2 * MIN);
  bms(false, -1);  // The same with older battery software
  run(1);
  EXPECT_EQ(text(), "Balancing: waiting for the battery to start");
  run(4 * H - 2 * MIN);
  EXPECT_TRUE(open());
  run(2 * MIN);
  EXPECT_FALSE(open());
  EXPECT_EQ(text(), "Balancing: did not start last time. Next try after the SOC has been below 95%");
  pack->status.real_soc = 9490;
  cells(3400, 3390);
  run(1);
  EXPECT_EQ(text(), "Balancing: did not start last time. Next try at full charge");
  EXPECT_TRUE(tesla_lfp_soc100_warning());
  bms(false, 1000);
  full_charge();
  EXPECT_FALSE(tesla_lfp_soc100_warning());
  bms(false, 9000);
  run(2 * MIN);
  ASSERT_TRUE(open());
  setBatteryPause(false, false, EquipmentStop::RESUME);  // By the user
  run(1);
  EXPECT_FALSE(tesla_lfp_soc100_warning());

  prepare();
  full_charge();
  bms(false, 9000);
  run(12 * MIN);
  pack->status.balancing_status = BALANCING_STATUS_UNKNOWN;  // Not known if it bleeds
  run(5 * H);
  EXPECT_EQ(text(), "Balancing: did not start. BMS is resting, contactors close in 7 h 0 min");
  run(7 * H);
  EXPECT_FALSE(open());
}

TEST_F(TeslaLfpSoc100Test, NothingToDoOnceTheContactorsAreOpen) {
  user_selected_tesla_lfp_balancing_resume = true;
  full_charge();
  bms(false, 9000);
  run(65);
  ASSERT_TRUE(open());
  run(9 * MIN);
  bms(false, 0);
  run(MIN - 1);
  EXPECT_EQ(text(), "Balancing: waiting for the battery to start");
  run(1);
  EXPECT_EQ(text(), "Balancing: closing contactors");
  EXPECT_EQ(count(EVENT_BALANCING_NOT_STARTED), 0);
}

// "Last balanced" and "Last balance check" on the page More Battery Info
TEST_F(TeslaLfpSoc100Test, RemembersTheLastRunAndTheLastCheck) {
  tesla_lfp_balancing_history = {};
  auto expect = [](const char* last_balanced, const char* last_check) {
    EXPECT_EQ(get_tesla_lfp_last_balanced_text(), last_balanced);
    EXPECT_EQ(get_tesla_lfp_last_check_text(), last_check);
  };
  clock_valid = false;
  expect("", "");  // Nothing known
  ASSERT_TRUE(clock_set_utc(1798270000));
  expect("no run yet", "no check yet");
  balance();
  expect("running now, from 50&nbsp;mV", "0 h 1 min ago, needed");
  cells(3520, 3512);
  run(6 * MIN);
  expect("0 h 1 min ago, 50&nbsp;to&nbsp;8&nbsp;mV", "0 h 7 min ago, balanced");
  set_millis64(now += (3 * 24 + 18) * H * 1000);
  expect("3 d 18 h ago, 50&nbsp;to&nbsp;8&nbsp;mV", "3 d 18 h ago, balanced");
  prepare();  // Also a restart: the history is read from flash
  full_charge();
  bms(false, 600);
  run(30 * MIN);
  EXPECT_EQ(state(), State::NotNeeded);
  expect("3 d 18 h ago, 50&nbsp;to&nbsp;8&nbsp;mV", "0 h 0 min ago, not&nbsp;needed");
  clock_valid = false;  // After a power cut, until the inverter or the network has told the time
  expect("waiting for the time from the inverter", "0 h 0 min ago, not&nbsp;needed");

  prepare();
  full_charge();
  bms(false, 9000);
  run(MIN);
  expect("waiting for the time from the inverter", "0 h 0 min ago, needed");
  bms(false, 0);  // Nothing to do after all
  run(11 * MIN);
  expect("waiting for the time from the inverter", "0 h 11 min ago, not&nbsp;needed");
  EXPECT_TRUE(clock_set_utc(1798270000 + 9 * 24 * H));
  run(1);
  EXPECT_EQ(tesla_lfp_balancing_history.check_utc_s, 1798270000 + 9 * 24 * H - 11 * MIN - 15);  // Now it is stored

  prepare();
  full_charge();
  bms(false, 9000);
  run(12 * MIN);
  EXPECT_EQ(state(), State::NotStarted);
  bms(true, 9000);
  run(1);
  setBatteryPause(false, false, EquipmentStop::RESUME);  // The user has enough
  run(1);
  expect("0 h 0 min ago, 50&nbsp;to&nbsp;50&nbsp;mV", "0 h 11 min ago, not&nbsp;finished");

  user_selected_tesla_lfp_balancing_resume = true;
  for (const bool balanced : {true, false}) {  // The BMS says nothing once the contactors are open
    prepare();
    full_charge();
    bms(false, 9000);
    run(65);
    pack->status.balancing_status = BALANCING_STATUS_UNKNOWN;
    cells(3500, balanced ? 3490 : 3489);
    run(12 * H + 10);
    EXPECT_FALSE(open());
    EXPECT_EQ(get_tesla_lfp_last_check_text(),
              std::string("12 h 0 min ago, ") + (balanced ? "balanced" : "not&nbsp;finished"));
  }

  tesla_lfp_balancing_history = {};
  prepare();
  pack->status.real_soc = 9900;
  setBatteryPause(true, false, EquipmentStop::STOP);  // By the user, at full charge
  bms(true, 9000);
  run(3);
  expect("running now, from 30&nbsp;mV", "0 h 0 min ago, needed");
  setBatteryPause(false, false, EquipmentStop::RESUME);
}

TEST_F(TeslaLfpSoc100Test, OneRunPerFullCharge) {
  auto run_at = [&](uint16_t soc) {
    prepare();
    balance(soc);
    setBatteryPause(false, false, EquipmentStop::RESUME);  // The user has enough
    run(H);
    EXPECT_FALSE(open());
    EXPECT_EQ(state(), State::WaitingForRearm);
  };
  auto check_at = [&](uint16_t soc) {
    pack->status.real_soc = soc;
    run(2);
    return state() == State::Pulsing;
  };
  run_at(9900);
  EXPECT_FALSE(check_at(9500));
  EXPECT_TRUE(check_at(9490));
  run_at(6000);  // Heavily imbalanced: after a drop of 4 %
  EXPECT_FALSE(check_at(5600));
  EXPECT_TRUE(check_at(5590));
  run_at(9400);
  EXPECT_FALSE(check_at(9890));
  EXPECT_TRUE(check_at(9900));
  run_at(6000);  // It does not take the place of the run at full charge
  EXPECT_FALSE(check_at(9490));
  EXPECT_TRUE(check_at(9500));
}

TEST_F(TeslaLfpSoc100Test, OpenedByTheUserOrARebootOnlyShowsTheProgress) {
  user_selected_tesla_lfp_balancing_resume = true;
  setBatteryPause(true, false, EquipmentStop::STOP);
  pack->status.real_soc = 7000;
  bms(true, 5400);
  reset_tesla_lfp_soc100();
  run(MIN);
  EXPECT_EQ(text(), "Balancing: active, about 4 h left");
  bms(false, 0);
  run(24 * H);
  EXPECT_TRUE(open());
  setBatteryPause(false, false, EquipmentStop::RESUME);
  run(2);
  full_charge();  // Service work at 70 % is no run

  // Opened at full charge: no check straight after the user has closed them
  setBatteryPause(true, false, EquipmentStop::STOP);
  run(2);
  setBatteryPause(false, false, EquipmentStop::RESUME);
  run(H);
  EXPECT_EQ(text(), "Balancing: next check after the SOC has been below 95%");
}

// The house has no other source: only the user opens the contactors, and closes them
TEST_F(TeslaLfpSoc100Test, OffgridItDoesNotStartByItself) {
  user_selected_inverter_offgrid = user_selected_tesla_lfp_balancing_resume = true;
  for (uint16_t soc : {5500, 9900, 10000}) {
    pack->status.real_soc = soc;
    cells(3650, 3400);
    bms(false, 9000);
    run(2 * H);
    EXPECT_EQ(text(), "Balancing: only by hand, inverter is offgrid");
    EXPECT_FALSE(paused() || open());
  }
  setBatteryPause(true, false, EquipmentStop::STOP);
  run(MIN);
  bms(true, 9000);
  run(5);
  EXPECT_EQ(text(), "Balancing: active, about 7 h left");
  cells(3480, 3475);
  bms(false, 0);
  run(H);
  EXPECT_EQ(text(), "Balancing: finished. You can close the contactors");
  EXPECT_TRUE(open());
  setBatteryPause(false, false, EquipmentStop::RESUME);
  run(H);
  EXPECT_EQ(text(), "Balancing: only by hand, inverter is offgrid");
  EXPECT_FALSE(open());
}

// A power cut, reported by the inverter: the battery stays in use, and the check comes when the grid is back
TEST_F(TeslaLfpSoc100Test, NoOpeningWhileTheInverterReportsOffGrid) {
  handle_inverter_off_grid(true);
  pack->status.real_soc = 10000;
  cells(3650, 3600);
  bms(false, 9000);
  run(2 * H);
  EXPECT_EQ(text(), "Balancing: only by hand, inverter is offgrid");
  EXPECT_FALSE(paused() || open());
  handle_inverter_off_grid(false);
  run(1);
  EXPECT_EQ(state(), State::Pulsing);

  handle_inverter_off_grid(true);  // During the check
  run(1);
  EXPECT_EQ(state(), State::Armed);
  handle_inverter_off_grid(false);
  run(2);
  bms(false, 8000);
  run(2 * MIN);
  EXPECT_TRUE(open());

  for (uint32_t seconds : {47, 60}) {  // Shortly before the opening: before and after the pause
    prepare();
    full_charge();
    bms(false, 9000);
    run(seconds);
    EXPECT_EQ(state(), seconds == 60 ? State::WaitingForOpen : State::WaitingForPause);
    handle_inverter_off_grid(true);
    run(1);
    EXPECT_EQ(state(), State::WaitingForRearm);
    EXPECT_FALSE(paused());
    run(H);
    EXPECT_FALSE(paused() || open());
    handle_inverter_off_grid(false);
  }

  prepare();  // The pause of somebody else stays on
  setBatteryPause(true, false);
  full_charge();
  bms(false, 9000);
  run(47);
  ASSERT_EQ(state(), State::WaitingForPause);
  handle_inverter_off_grid(true);
  run(MIN);
  EXPECT_TRUE(paused());
  EXPECT_FALSE(open());

  prepare();  // "Keep battery available when inverter goes off grid" switched off: as if it was on grid
  inverter_off_grid_keep_battery = false;
  handle_inverter_off_grid(true);
  balance();
}

// A power cut while the contactors are open: closed early, but only when the user wants them closed by itself
TEST_F(TeslaLfpSoc100Test, ClosesEarlyWhenTheInverterGoesOffGrid) {
  for (bool bleeding : {true, false}) {
    user_selected_tesla_lfp_balancing_resume = true;
    prepare();
    if (bleeding) {
      balance();
    } else {  // The BMS has not started, and would rest for 4 hours
      full_charge();
      bms(false, 9000);
      run(15 * MIN);
      ASSERT_EQ(state(), State::NotStarted);
    }
    run(MIN);
    EXPECT_TRUE(open());
    handle_inverter_off_grid(true);
    run(1);
    EXPECT_EQ(state(), State::Closing);
    run(7);
    EXPECT_FALSE(paused() || open());
    EXPECT_EQ(text(), "Balancing: only by hand, inverter is offgrid");
    EXPECT_EQ(tesla_lfp_balancing_history.result,
              bleeding ? TeslaLfpCheckResult::NotFinished : TeslaLfpCheckResult::NotStarted);
    handle_inverter_off_grid(false);
    run(H);
    EXPECT_FALSE(paused() || open()) << "One run per full charge";
  }

  user_selected_tesla_lfp_balancing_resume = false;
  prepare();
  balance();
  handle_inverter_off_grid(true);
  run(H);
  EXPECT_EQ(state(), State::Balancing);
  EXPECT_TRUE(open());
  user_selected_tesla_lfp_balancing_resume = true;  // Enabled during the power cut
  run(8);
  EXPECT_FALSE(paused() || open());

  prepare();  // Opened by the user
  setBatteryPause(true, false, EquipmentStop::STOP);
  bms(true, 9000);
  run(H);
  EXPECT_TRUE(open());
}

TEST_F(TeslaLfpSoc100Test, SwitchedOffWhileOpening) {
  for (uint32_t seconds : {47, 60}) {  // Before and after the pause
    user_selected_tesla_lfp_balancing_soc100 = true;
    prepare();
    full_charge();
    bms(false, 9000);
    run(seconds);
    EXPECT_EQ(state(), seconds == 60 ? State::WaitingForOpen : State::WaitingForPause);
    EXPECT_EQ(paused(), seconds == 60);
    user_selected_tesla_lfp_balancing_soc100 = false;
    run(MIN);
    EXPECT_FALSE(paused());
    EXPECT_FALSE(open());
  }

  user_selected_tesla_lfp_balancing_soc100 = user_selected_tesla_lfp_balancing_resume = true;  // And while closing
  prepare();
  balance();
  cells(3500, 3490);
  run(5 * MIN + 1);
  ASSERT_EQ(state(), State::Closing);
  user_selected_tesla_lfp_balancing_soc100 = false;
  run(1);
  EXPECT_FALSE(paused());
}

TEST_F(TeslaLfpSoc100Test, TwoPacks) {
  battery2 = new TestFakeBattery(&datalayer.battery2, CAN_Interface::CAN_NATIVE);
  user_selected_tesla_lfp_balancing_resume = true;
  pack = &datalayer.battery2;  // Only the second one needs it
  datalayer.battery.status.cell_min_voltage_mV = 3495;
  balance();
  EXPECT_EQ(get_event_pointer(EVENT_BALANCING_START)->data, 5);  // Cell deltas in mV
  EXPECT_EQ(get_event_pointer(EVENT_BALANCING_START_BAT2)->data, 50);
  EXPECT_EQ(get_event_pointer(EVENT_BALANCING_START_BAT2)->state, EVENT_STATE_INACTIVE);
  EXPECT_EQ(text(), "Balancing: active, about 7 h left");
  datalayer.battery.status.balancing_time_s = -1;  // Older software in the first one
  run(1);
  EXPECT_EQ(text(), "Balancing: active");
  cells(3500, 3489);
  run(H);
  EXPECT_TRUE(open());
  cells(3500, 3490);
  datalayer.battery.status.CAN_battery_still_alive = 0;  // Nothing known about the other one
  datalayer.battery.status.balancing_status = BALANCING_STATUS_UNKNOWN;
  run(H);
  EXPECT_EQ(text(), "Balancing: active, contactors close in 11 h 0 min");
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  run(5 * MIN);
  EXPECT_FALSE(open());
  EXPECT_EQ(get_event_pointer(EVENT_BALANCING_END_BAT2)->data, 10);
}
