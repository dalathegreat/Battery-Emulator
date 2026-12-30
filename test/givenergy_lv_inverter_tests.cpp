#include <HardwareSerial.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "../Software/src/battery/BATTERIES.h"
#include "../Software/src/battery/TEST-FAKE-BATTERY.h"
#include "../Software/src/communication/inverter_off_grid/comm_inverter_off_grid.h"
#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/devboard/utils/events.h"
#include "../Software/src/devboard/utils/types.h"
#include "../Software/src/inverter/GIVENERGY-LV-FRAMES.h"
#include "../Software/src/inverter/GIVENERGY-LV-RS485.h"
#include "../Software/src/inverter/INVERTERS.h"

// Tests for the GivEnergy LV inverter module: how it frames requests out of
// the serial stream, when it replies, and the values it replies with. The wire
// format itself is covered by givenergy_lv_frames_tests.cpp.

namespace {

// The module reads and writes the harness's Serial2.
void feed(const std::vector<uint8_t>& bytes) {
  Serial2.rx_buffer.append(bytes.begin(), bytes.end());
}

// What the module has written since Serial2.tx_buffer was last cleared.
std::vector<uint8_t> sent() {
  return {Serial2.tx_buffer.begin(), Serial2.tx_buffer.end()};
}

std::vector<uint8_t> with_crc(std::vector<uint8_t> frame) {
  const uint16_t crc = givenergy_lv::crc16(frame.data(), frame.size());
  frame.push_back(crc & 0xFF);
  frame.push_back(crc >> 8);
  return frame;
}

const std::vector<uint8_t> kHrPoll = {0x01, 0x03, 0x00, 0x00, 0x00, 0x1C, 0x44, 0x03};

// Feeds a holding-register poll at `start_ms` and returns after the turnaround has passed.
void poll(GivEnergyLvRs485Inverter& inverter, uint64_t start_ms) {
  feed(kHrPoll);
  set_millis64(start_ms);
  inverter.receive();
  set_millis64(start_ms + 75);
  inverter.receive();
}

// Holding register `index` of a reply to kHrPoll.
uint16_t hr(const std::vector<uint8_t>& reply, int index) {
  return static_cast<uint16_t>(reply[3 + 2 * index] << 8 | reply[3 + 2 * index + 1]);
}

class GivEnergyLvInverter : public ::testing::Test {
 protected:
  void SetUp() override {
    datalayer = DataLayer();
    set_millis64(1000);
    Serial2.rx_buffer.clear();
    Serial2.tx_buffer.clear();
    // A real pack voltage, so update_values() marks the module ready to reply. Tests that care
    // about the not-ready state override this back to 0 before constructing the inverter.
    datalayer.battery.status.voltage_dV = 520;
    // Normal mid-charge cell voltages. DataLayer's 3700 mV defaults are just outside what the
    // inverter accepts (strictly between 2200 and 3700 mV), and no pack shows them in normal running.
    datalayer.aggregate.cell_max_voltage_mV = 3300;
    datalayer.aggregate.cell_min_voltage_mV = 3280;
    // The battery allows 80 A each way: a zero limit means the battery side has stopped that
    // direction.
    datalayer.aggregate.max_charge_current_dA = 800;
    datalayer.aggregate.max_discharge_current_dA = 800;
    user_selected_givenergy_lv_serial.clear();
  }
  void TearDown() override {
    user_selected_givenergy_lv_serial.clear();
    Serial2.rx_buffer.clear();
    Serial2.tx_buffer.clear();
  }
};

}  // namespace

TEST_F(GivEnergyLvInverter, RepliesOnlyAfterThe75MillisecondTurnaround) {
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  feed(kHrPoll);
  inverter.receive();
  set_millis64(1074);
  inverter.receive();
  EXPECT_TRUE(sent().empty()) << "replied before the 75 ms turnaround the G3 needs";
  set_millis64(1075);
  inverter.receive();
  ASSERT_EQ(sent().size(), 61u);
  EXPECT_EQ(sent()[0], 0x01);
  EXPECT_EQ(sent()[1], 0x03);
  EXPECT_EQ(sent()[2], 0x38);
}

TEST_F(GivEnergyLvInverter, FindsAPollAfterLineNoiseAndAcrossReceiveCalls) {
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  feed({0x00, 0xFF, 0x13, 0x01});
  feed({kHrPoll.begin(), kHrPoll.begin() + 3});
  inverter.receive();
  feed({kHrPoll.begin() + 3, kHrPoll.end()});
  inverter.receive();
  set_millis64(1075);
  inverter.receive();
  EXPECT_EQ(sent().size(), 61u);
}

// A write gets the battery's 5-byte reply, not an echo. Hearing that reply back, even in the same
// read as the next poll, can't look like a request, and the same write arriving again is answered
// again.
TEST_F(GivEnergyLvInverter, AnswersWritesWithTheFiveByteReplyAndIgnoresItsOwnReply) {
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  const std::vector<uint8_t> write = with_crc({0x01, 0x06, 0x00, 0x02, 0x00, 0x01});
  const std::vector<uint8_t> reply = {0x01, 0x06, 0x00, 0x23, 0xA0};
  feed(write);
  inverter.receive();

  feed(reply);  // the transceiver echoing our 5-byte reply, then the next poll, in one read
  feed(kHrPoll);
  set_millis64(1075);
  inverter.receive();
  ASSERT_EQ(sent(), reply);
  set_millis64(1150);
  inverter.receive();
  ASSERT_EQ(sent().size(), 5u + 61u) << "answered its own reply";
  EXPECT_EQ(sent()[5], 0x01);
  EXPECT_EQ(sent()[6], 0x03);

  feed(write);
  set_millis64(1151);
  inverter.receive();
  set_millis64(1226);
  inverter.receive();
  ASSERT_EQ(sent().size(), 5u + 61u + 5u);
  const std::vector<uint8_t> all = sent();
  EXPECT_EQ(std::vector<uint8_t>(all.end() - 5, all.end()), reply);
}

// The module answers from the second consecutive update that sees a pack voltage (the constructor
// counts as the first), so the battery's other frames have arrived too.
TEST_F(GivEnergyLvInverter, RepliesFromTheSecondConsecutiveUpdateThatSeesAPackVoltage) {
  datalayer.battery.status.voltage_dV = 0;  // the battery hasn't decoded a pack voltage yet
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  poll(inverter, 1100);
  EXPECT_TRUE(sent().empty()) << "replied before the battery had reported a real voltage";

  // The pack voltage frame has landed, but the cell frames haven't: the cells still hold
  // DataLayer's 3700 mV defaults, and the safety layer has blocked charge on them.
  datalayer.battery.status.voltage_dV = 520;
  datalayer.aggregate.voltage_dV = 520;
  datalayer.aggregate.cell_max_voltage_mV = 3700;
  datalayer.aggregate.cell_min_voltage_mV = 3700;
  datalayer.aggregate.max_charge_current_dA = 0;
  inverter.update_values();
  poll(inverter, 1200);
  EXPECT_TRUE(sent().empty()) << "replied on the first update that saw a pack voltage";

  datalayer.battery.status.voltage_dV = 0;
  inverter.update_values();
  datalayer.battery.status.voltage_dV = 520;
  inverter.update_values();
  poll(inverter, 1300);
  EXPECT_TRUE(sent().empty()) << "a voltage that went back to 0 still counted as the first look";

  // One update later the cells are real and the safety layer has let charge through again.
  datalayer.aggregate.cell_max_voltage_mV = 3300;
  datalayer.aggregate.cell_min_voltage_mV = 3280;
  datalayer.aggregate.max_charge_current_dA = 750;
  inverter.update_values();
  poll(inverter, 1400);
  ASSERT_EQ(sent().size(), 61u);
  EXPECT_EQ(hr(sent(), 13), 3022u);  // a G3 obeys HR26/HR27 only from battery firmware 3011
  EXPECT_EQ(hr(sent(), 20), 0u);     // no alarms
  EXPECT_EQ(hr(sent(), 22), 5200u);  // 52.00 V
  EXPECT_EQ(hr(sent(), 26), 7500u);  // 75.00 A, set only at this last update

  // Once ready it stays ready, even if a later reading is 0.
  datalayer.battery.status.voltage_dV = 0;
  inverter.update_values();
  Serial2.tx_buffer.clear();
  poll(inverter, 1500);
  EXPECT_EQ(sent().size(), 61u) << "fell silent when the pack voltage read 0";
}

TEST_F(GivEnergyLvInverter, DiscardsRequestsHeardBeforeReady) {
  datalayer.battery.status.voltage_dV = 0;  // the battery hasn't decoded a pack voltage yet
  GivEnergyLvRs485Inverter inverter;
  feed(kHrPoll);
  inverter.receive();  // parsed and discarded while not ready: never queued as a pending reply

  datalayer.battery.status.voltage_dV = 520;
  inverter.update_values();  // the first look at the voltage
  inverter.update_values();  // the second: ready
  set_millis64(1075);
  inverter.receive();
  set_millis64(1081);
  inverter.receive();
  EXPECT_TRUE(sent().empty()) << "answered a request that arrived before the battery was ready";
}

TEST_F(GivEnergyLvInverter, LimitsGoOutInCentiampsCappedAt90A) {
  struct Case {
    uint16_t charge_dA, discharge_dA, charge_cA, discharge_cA;
  };
  const Case cases[] = {
      {300, 800, 3000, 8000},
      {2000, 1500, 9000, 9000},  // a Seplos offering 200 A
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.charge_dA);
    datalayer.aggregate.max_charge_current_dA = c.charge_dA;
    datalayer.aggregate.max_discharge_current_dA = c.discharge_dA;
    const givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
    EXPECT_EQ(s.charge_limit_cA, c.charge_cA);
    EXPECT_EQ(s.discharge_limit_cA, c.discharge_cA);
    EXPECT_EQ(s.limit_cA, 9000);
  }
}

// The cell voltages alone change neither the limits nor HR20: the battery side's limits and the
// safety layer's events do that.
TEST_F(GivEnergyLvInverter, CellVoltagesAloneChangeNeitherTheLimitsNorTheAlarms) {
  datalayer.aggregate.cell_max_voltage_mV = 3650;
  datalayer.aggregate.cell_min_voltage_mV = 2500;
  const auto s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  EXPECT_EQ(s.charge_limit_cA, 8000);
  EXPECT_EQ(s.discharge_limit_cA, 8000);
  EXPECT_EQ(s.alarms, 0u);
}

TEST_F(GivEnergyLvInverter, CycleCountGoesOutInBlock2) {
  datalayer.battery.status.cycle_count = 2;
  uint8_t out[givenergy_lv::MAX_REPLY_LEN];
  givenergy_lv::build_reply(with_crc({0x01, 0x04, 0x00, 0x15, 0x00, 0x13}).data(),
                            GivEnergyLvRs485Inverter::snapshot_from_datalayer(), out);
  EXPECT_EQ(out[5], 0x00);
  EXPECT_EQ(out[6], 0x02);
}

// A fault zeroes all three limits and raises bits 2 and 3, whatever the cause.
TEST_F(GivEnergyLvInverter, FaultZeroesTheLimitsAndRaisesBits2And3) {
  GivEnergyLvRs485Inverter inverter;
  datalayer.system.status.system_status = FAULT;
  inverter.update_values();
  poll(inverter, 1000);
  ASSERT_EQ(sent().size(), 61u);
  EXPECT_EQ(hr(sent(), 20), 0x000Cu);
  EXPECT_EQ(hr(sent(), 25), 0u);
  EXPECT_EQ(hr(sent(), 26), 0u);
  EXPECT_EQ(hr(sent(), 27), 0u);
}

TEST_F(GivEnergyLvInverter, UserChargeVoltageCeilingRaisesBit2) {
  datalayer.battery_settings.user_set_voltage_limits_active = true;
  datalayer.battery_settings.max_user_set_charge_voltage_dV = 564;
  datalayer.aggregate.voltage_dV = 563;
  EXPECT_EQ(GivEnergyLvRs485Inverter::snapshot_from_datalayer().alarms & 0x0004, 0u);
  datalayer.aggregate.voltage_dV = 564;
  EXPECT_EQ(GivEnergyLvRs485Inverter::snapshot_from_datalayer().alarms & 0x0004, 0x0004u);

  datalayer.battery_settings.user_set_voltage_limits_active = false;
  datalayer.aggregate.voltage_dV = 570;
  EXPECT_EQ(GivEnergyLvRs485Inverter::snapshot_from_datalayer().alarms & 0x0004, 0u);
}

// ---- HR20 alarm bits ----
//
// Bit 2 goes out for an over-voltage, bit 3 for an under-voltage or a stopped discharge, and both
// for a fault. A real GivEnergy BMS (3020 and 3022) also raises bit 0 for a discharge over-current
// protection and bits 4 to 7 for over- and under-temperature protections in each direction; the
// module doesn't raise those.

namespace {

class GivEnergyLvAlarms : public GivEnergyLvInverter {
 protected:
  void SetUp() override {
    GivEnergyLvInverter::SetUp();
    init_events();
    reset_all_events();
  }
  void TearDown() override {
    reset_all_events();
    delete battery2;
    battery2 = nullptr;
    delete battery3;
    battery3 = nullptr;
    GivEnergyLvInverter::TearDown();
  }
  static uint16_t alarms() { return GivEnergyLvRs485Inverter::snapshot_from_datalayer().alarms; }
};

}  // namespace

// A zero discharge limit raises bit 3, so the DSP's bound drops to a hard 0, not the about 2 A that
// HR27 = 0 alone leaves outside a calibration. A zero charge limit raises no bit: the DSP stops
// charging 30 s after HR26 reads 0. A limit that is low but not zero raises nothing.
TEST_F(GivEnergyLvAlarms, Bit3GoesOutForAStoppedDischargeAndNothingForAStoppedCharge) {
  struct Case {
    uint16_t charge_dA;
    uint16_t discharge_dA;
    uint16_t expected;
  };
  const Case cases[] = {
      {800, 800, 0x0000}, {30, 30, 0x0000},  // the battery tapering, not stopping
      {0, 800, 0x0000},                      // a BMS that refuses charge, as a full pack's does
      {800, 0, 0x0008},   {0, 0, 0x0008},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(testing::Message() << "charge " << c.charge_dA << " dA, discharge " << c.discharge_dA << " dA");
    datalayer.aggregate.max_charge_current_dA = c.charge_dA;
    datalayer.aggregate.max_discharge_current_dA = c.discharge_dA;
    EXPECT_EQ(alarms(), c.expected);
  }
}

// The safety layer's pack and cell voltage events raise bits 2 and 3 themselves, with the limits
// still open: a forced recovery charge sets a charge limit over them.
TEST_F(GivEnergyLvAlarms, VoltageEventsRaiseBits2And3) {
  struct Case {
    EVENTS_ENUM_TYPE event;
    uint16_t expected;
  };
  const Case cases[] = {
      {EVENT_BATTERY_OVERVOLTAGE, 0x0004},
      {EVENT_BATTERY_UNDERVOLTAGE, 0x0008},
      {EVENT_CELL_OVER_VOLTAGE, 0x0004},
      {EVENT_CELL_UNDER_VOLTAGE, 0x0008},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.event);
    set_event(c.event, 0);
    EXPECT_EQ(alarms(), c.expected);
    clear_event(c.event);
    EXPECT_EQ(alarms(), 0u);
  }
}

TEST_F(GivEnergyLvAlarms, AJoinedSecondOrThirdPacksUnderVoltageRaisesBit3) {
  battery2 = new TestFakeBattery(&datalayer.battery2, CAN_Interface::CAN_NATIVE);
  battery3 = new TestFakeBattery(&datalayer.battery3, CAN_Interface::CAN_NATIVE);
  datalayer.system.status.battery2_allowed_contactor_closing = true;
  datalayer.system.status.battery3_allowed_contactor_closing = true;
  for (uint8_t pack : {2, 3}) {
    SCOPED_TRACE(pack);
    set_event(EVENT_BATTERY_UNDERVOLTAGE, 450, pack);
    EXPECT_EQ(alarms(), 0x0008u);
    clear_event(EVENT_BATTERY_UNDERVOLTAGE, pack);
    EXPECT_EQ(alarms(), 0u);
  }
}

// ---- A full pack ----
//
// A full pack sends a zero charge limit: the safety layer zeroes it at 100% SoC (EVENT_BATTERY_FULL),
// and a BMS that latches full refuses charge until the pack has discharged a little, which can take
// hours. The G3 stops charging on its own 30 s after HR26 reads 0 or HR21 reads 100, so the zero
// limit goes out without HR20 bit 2. The G3 shows bit 2 in the app as a BMS over-voltage for as long
// as it is held, and a real GivEnergy BMS raises it only for a pack or cell over-voltage.

namespace {

class GivEnergyLvFullPack : public GivEnergyLvInverter {
 protected:
  void SetUp() override {
    GivEnergyLvInverter::SetUp();
    init_events();
    reset_all_events();
    datalayer.aggregate.voltage_dV = 546;
    datalayer.aggregate.reported_soc = 10000;        // HR21 = 100
    datalayer.aggregate.max_charge_current_dA = 0;   // the BMS refuses charge
    datalayer.aggregate.cell_max_voltage_mV = 3445;  // a full LFP pack at rest
  }
  void TearDown() override {
    reset_all_events();
    delete battery2;
    battery2 = nullptr;
    GivEnergyLvInverter::TearDown();
  }
  // Back to the fixture's starting state, for each case of a table.
  void start_again() {
    TearDown();
    SetUp();
  }
  // A second pack on the DC link.
  static void join_second_pack() {
    battery2 = new TestFakeBattery(&datalayer.battery2, CAN_Interface::CAN_NATIVE);
    datalayer.system.status.battery2_allowed_contactor_closing = true;
  }
};

}  // namespace

// Bit 2 goes out only for a voltage cause or a fault: the user's ceiling, a pack or cell
// over-voltage on any joined pack, and a fault. A zero charge limit alone doesn't raise it, at a
// full HR21 or below one. A pack off the DC link doesn't count.
TEST_F(GivEnergyLvFullPack, Bit2GoesOutOnlyForAVoltageCauseOrAFault) {
  struct Case {
    const char* name;
    void (*arrange)();
    uint16_t alarms;
  };
  const Case cases[] = {
      {"a zero charge limit alone", [] {}, 0},
      {"a charge limit", [] { datalayer.aggregate.max_charge_current_dA = 250; }, 0},
      {"below the user ceiling",
       [] {
         datalayer.battery_settings.user_set_voltage_limits_active = true;
         datalayer.battery_settings.max_user_set_charge_voltage_dV = 547;
       },
       0},
      {"at the user ceiling",
       [] {
         datalayer.battery_settings.user_set_voltage_limits_active = true;
         datalayer.battery_settings.max_user_set_charge_voltage_dV = 546;
       },
       0x0004},
      {"pack over-voltage", [] { set_event(EVENT_BATTERY_OVERVOLTAGE, 600); }, 0x0004},
      {"cell over-voltage", [] { set_event(EVENT_CELL_OVER_VOLTAGE, 0); }, 0x0004},
      {"a joined second pack", [] { join_second_pack(); }, 0},
      {"cell over-voltage on a joined second pack",
       [] {
         join_second_pack();
         set_event(EVENT_CELL_OVER_VOLTAGE, 0, 2);
       },
       0x0004},
      {"a second pack off the link",
       [] {
         join_second_pack();
         datalayer.system.status.battery2_allowed_contactor_closing = false;
         set_event(EVENT_CELL_OVER_VOLTAGE, 0, 2);
       },
       0},
      {"fault", [] { set_event(EVENT_DUMMY_ERROR, 0); }, 0x000C},
      // the BMS still refusing charge after the pack has discharged a little: HR21 reads 96
      {"96% SoC", [] { datalayer.aggregate.reported_soc = 9600; }, 0},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.name);
    start_again();
    c.arrange();
    EXPECT_EQ(GivEnergyLvRs485Inverter::snapshot_from_datalayer().alarms, c.alarms);
  }
}

// The DSP skips its full block and its BMS power limits if HR19 bits 0 and 1 are both clear, and
// HR15 bit 0 cancels the block. Without bit 2 for a full pack the module relies on both.
TEST_F(GivEnergyLvFullPack, Hr15StaysClearAndHr19KeepsBit0Or1OnTheWire) {
  for (int16_t current_dA : {-50, 0, 1, 157}) {
    SCOPED_TRACE(current_dA);
    datalayer.aggregate.current_dA = current_dA;
    Serial2.tx_buffer.clear();
    GivEnergyLvRs485Inverter inverter;
    inverter.update_values();
    poll(inverter, millis64());
    ASSERT_EQ(sent().size(), 61u);
    EXPECT_EQ(hr(sent(), 15), 0u);
    EXPECT_NE(hr(sent(), 19) & 0x0003, 0u);
    EXPECT_EQ(hr(sent(), 20), 0u);
    EXPECT_EQ(hr(sent(), 21), 100u);
    EXPECT_EQ(hr(sent(), 26), 0u);
  }
}

// HR19's direction bits: 2 charging, 3 discharging, following the sign of the current with no
// deadband. At exactly zero the last direction is kept, and before any current it is 3. A real
// GivEnergy battery never sends direction 1 (idle) or 0. The other HR19 bits stay as they are.
TEST_F(GivEnergyLvInverter, Hr19DirectionFollowsTheCurrentAndHoldsAtZero) {
  struct Step {
    int16_t current_dA;
    uint16_t hr19;
  };
  const Step steps[] = {{0, 0x00CF}, {1, 0x00CE}, {0, 0x00CE}, {0, 0x00CE}, {-1, 0x00CF}, {0, 0x00CF}};
  GivEnergyLvRs485Inverter inverter;
  uint64_t now_ms = 1000;
  for (const Step& step : steps) {
    SCOPED_TRACE(testing::Message() << "at " << now_ms << " ms");
    datalayer.aggregate.current_dA = step.current_dA;
    inverter.update_values();
    Serial2.tx_buffer.clear();
    poll(inverter, now_ms);
    now_ms += 240;
    ASSERT_EQ(sent().size(), 61u);
    EXPECT_EQ(hr(sent(), 19), step.hr19);
  }
}

TEST_F(GivEnergyLvInverter, UnitsMatchTheWire) {
  datalayer.aggregate.voltage_dV = 562;
  datalayer.aggregate.current_dA = -123;
  datalayer.aggregate.reported_soc = 9700;
  datalayer.aggregate.reported_total_capacity_Wh = 32000;  // two 314 Ah 16S LFP packs
  datalayer.aggregate.reported_remaining_capacity_Wh = 16000;
  const givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  EXPECT_EQ(s.voltage_cV, 5620);
  EXPECT_EQ(s.pack_voltage_mV, 56200);
  EXPECT_EQ(s.current_cA, -1230);
  EXPECT_EQ(s.current_mA, -12300);
  EXPECT_EQ(s.soc_pct, 97);
  EXPECT_EQ(s.block2_soc_pct, 97);
  // The Growatt battery module computes Wh = Ah x measured pack voltage, so converting back
  // uses that same measured voltage (562 dV = 56.2 V), not a fixed nominal one: 32000 Wh * 1000
  // / 562 dV = 56939 cAh.
  EXPECT_EQ(s.capacity_Ah, 569);
  EXPECT_EQ(s.full_capacity_cAh, 56939);
  EXPECT_EQ(s.design_capacity_cAh, 56939);
  EXPECT_EQ(s.remaining_cAh, 28469);

  // Twice that: 1250 Ah at 51.2 V, past 16 bits in 0.01 Ah.
  datalayer.aggregate.voltage_dV = 512;
  datalayer.aggregate.reported_total_capacity_Wh = 64000;
  const givenergy_lv::Snapshot s2 = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  EXPECT_EQ(s2.capacity_Ah, 1250);
  EXPECT_EQ(s2.full_capacity_cAh, 125000u);
}

TEST_F(GivEnergyLvInverter, ReportsTheSerialFromTheSettings) {
  // Someone replacing a real GivEnergy battery keeps its serial, so GivTCP's entities carry over.
  user_selected_givenergy_lv_serial = "DX2319G000";
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  poll(inverter, 1000);
  ASSERT_EQ(sent().size(), 61u);
  // HR5 to HR9, two characters each, as they are.
  const std::string hr5_to_hr9 = Serial2.tx_buffer.substr(3 + 10, 10);
  EXPECT_EQ(hr5_to_hr9, "DX2319G000");
}

TEST_F(GivEnergyLvInverter, AnEmptyOrInvalidSerialSettingReportsTheDefault) {
  // The settings page refuses the invalid ones; a value that got into NVM anyway mustn't reach the
  // wire.
  for (const char* serial : {"", "DX2319G00", "DX2319G0001", "DX2319 000"}) {
    user_selected_givenergy_lv_serial = serial;
    EXPECT_STREQ(GivEnergyLvRs485Inverter::snapshot_from_datalayer().serial, "EM2026G001") << serial;
  }
}

// A 314 Ah 16S LFP pack: 314 Ah rated, 16780 Wh reported, at 95% health, in a 10 to 95% SOC window.
class GivEnergyLvCapacity : public GivEnergyLvInverter {
 protected:
  void SetUp() override {
    GivEnergyLvInverter::SetUp();
    datalayer.battery.info.rated_capacity_cAh = 31400;
    datalayer.aggregate.reported_total_capacity_Wh = 16780;
    datalayer.aggregate.voltage_dV = 534;
    datalayer.battery.status.soh_pptt = 9500;
    datalayer.battery.status.soh_available = true;
    datalayer.battery_settings.min_percentage = 1000;
    datalayer.battery_settings.max_percentage = 9500;
  }
};

TEST_F(GivEnergyLvCapacity, DesignAndCalibratedCapacityStayPutAsTheVoltageMoves) {
  datalayer.battery_settings.soc_scaling_active = true;
  datalayer.battery_settings.min_percentage = 0;
  datalayer.battery_settings.max_percentage = 10000;
  datalayer.battery.status.soh_pptt = 10000;
  givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  EXPECT_EQ(s.design_capacity_cAh, 31400u);
  EXPECT_EQ(s.full_capacity_cAh, 31400u);  // a 0 to 100% window is the same as scaling off
  EXPECT_EQ(s.capacity_Ah, 314);           // 16780 Wh * 1000 / 534 dV
  datalayer.aggregate.voltage_dV = 548;
  s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  EXPECT_EQ(s.design_capacity_cAh, 31400u);
  EXPECT_EQ(s.full_capacity_cAh, 31400u);
  EXPECT_EQ(s.capacity_Ah, 306);  // 16780 Wh * 1000 / 548 dV
}

// The calibrated capacity is the rating times the health (100% with no reading) times the SOC
// window's span while SOC scaling is on, and the remaining capacity is that times the SoC. Neither
// uses the watt-hours (8000 Wh here would give 14981 cAh remaining).
TEST_F(GivEnergyLvCapacity, CalibratedAndRemainingCapacityComeFromTheRatingHealthWindowAndSoc) {
  datalayer.aggregate.reported_remaining_capacity_Wh = 8000;
  struct Case {
    bool scaling;
    bool soh_available;
    uint16_t soh_pptt;
    uint16_t soc;
    uint32_t full_cAh;
    uint32_t remaining_cAh;
  };
  const Case cases[] = {
      {false, true, 9500, 5000, 29830, 14915},    // 31400 * 95%, then * 50%
      {false, true, 10000, 3000, 31400, 9420},    // 31400 * 30%
      {false, true, 10000, 10000, 31400, 31400},  // full: remaining equals calibrated
      {false, true, 10000, 10100, 31400, 31400},  // an SoC over 100% doesn't take remaining past calibrated
      {false, false, 9500, 5000, 31400, 15700},   // no health reading
      {true, true, 9500, 5000, 25355, 12677},     // 31400 * 95% * 85%, then * 50%
      {true, true, 10000, 5000, 26690, 13345},    // 31400 * 85%, then * 50%
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(testing::Message() << "scaling " << c.scaling << " soh_available " << c.soh_available << " soh "
                                    << c.soh_pptt << " soc " << c.soc);
    datalayer.battery_settings.soc_scaling_active = c.scaling;
    datalayer.battery.status.soh_available = c.soh_available;
    datalayer.battery.status.soh_pptt = c.soh_pptt;
    datalayer.aggregate.reported_soc = c.soc;
    const givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
    EXPECT_EQ(s.full_capacity_cAh, c.full_cAh);
    EXPECT_EQ(s.remaining_cAh, c.remaining_cAh);
    EXPECT_EQ(s.design_capacity_cAh, 31400u);
  }
}

// Without a rating, or with more than one pack configured, all three come from the watt-hours.
TEST_F(GivEnergyLvCapacity, WithoutARatingOrWithASecondPackTheCapacitiesComeFromTheWattHours) {
  datalayer.battery_settings.soc_scaling_active = false;
  datalayer.aggregate.reported_soc = 3000;
  datalayer.aggregate.reported_remaining_capacity_Wh = 8000;
  for (bool second_pack : {false, true}) {
    SCOPED_TRACE(second_pack ? "a second pack" : "no rating");
    datalayer.battery.info.rated_capacity_cAh = second_pack ? 31400 : 0;
    datalayer.system.info.configured_batteries = second_pack ? 2 : 1;
    const givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
    EXPECT_EQ(s.design_capacity_cAh, 31423u);  // 16780 Wh * 1000 / 534 dV
    EXPECT_EQ(s.full_capacity_cAh, 31423u);
    EXPECT_EQ(s.remaining_cAh, 14981u);  // 8000 Wh * 1000 / 534 dV
  }
}

TEST_F(GivEnergyLvInverter, SubZeroTemperaturesStayNegative) {
  datalayer.aggregate.temperature_max_dC = -30;
  datalayer.aggregate.temperature_min_dC = -52;
  const givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  EXPECT_EQ(s.temperature_C, -3);
  const int16_t expected[5] = {-30, -52, -52, -30, -41};
  for (int i = 0; i < 5; i++) {
    EXPECT_EQ(s.sensor_temps_dC[i], expected[i]) << "sensor " << i;
  }
  EXPECT_EQ(s.temp_max_dC, -30);
  EXPECT_EQ(s.temp_min_dC, -52);
}

TEST_F(GivEnergyLvInverter, ReportedCellsPassThrough) {
  for (int i = 0; i < 16; i++) {
    datalayer.battery.status.cell_voltages_mV[i] = 3300 + i;
  }
  const givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  EXPECT_EQ(s.cells_mV[0], 3300);
  EXPECT_EQ(s.cells_mV[15], 3315);
  EXPECT_EQ(s.cell_sum_mV, 16 * 3300 + 120);
}

// The G3 drops a cell reading of 3700 mV or more, so those go out one step inside.
TEST_F(GivEnergyLvInverter, CellsAtOrAbove3700mVGoOutAs3699) {
  std::fill(datalayer.battery.status.cell_voltages_mV, datalayer.battery.status.cell_voltages_mV + 16, 3300);
  datalayer.battery.status.cell_voltages_mV[0] = 3700;
  datalayer.battery.status.cell_voltages_mV[1] = 3850;
  datalayer.aggregate.cell_max_voltage_mV = 3850;
  const givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  EXPECT_EQ(s.cells_mV[0], 3699);
  EXPECT_EQ(s.cells_mV[1], 3699);
  EXPECT_EQ(s.cell_max_mV, 3699);
}

TEST_F(GivEnergyLvInverter, MissingCellsAreFilledFromMinAndMax) {
  datalayer.aggregate.cell_max_voltage_mV = 3400;
  datalayer.aggregate.cell_min_voltage_mV = 3300;
  const givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  EXPECT_EQ(s.cells_mV[0], 3400);
  EXPECT_EQ(s.cells_mV[1], 3300);
  for (int i = 2; i < 16; i++) {
    EXPECT_EQ(s.cells_mV[i], 3350) << "cell " << i;
  }
  EXPECT_EQ(s.cell_sum_mV, 3400 + 3300 + 14 * 3350);
}

TEST_F(GivEnergyLvInverter, NoBatteryYetStillGivesInRangeValues) {
  datalayer.aggregate.cell_max_voltage_mV = 0;
  datalayer.aggregate.cell_min_voltage_mV = 0;
  const givenergy_lv::Snapshot s = GivEnergyLvRs485Inverter::snapshot_from_datalayer();
  for (int i = 0; i < 16; i++) {
    EXPECT_GT(s.cells_mV[i], 2200) << "cell " << i;
    EXPECT_LT(s.cells_mV[i], 3700) << "cell " << i;
  }
  EXPECT_EQ(s.cell_count, 16);
}

// ---- Restart request (HR4 = 1) ----
//
// A real GivEnergy BMS resets about 20 s after the inverter writes HR4 = 1, answering polls as
// usual until then, and an HR4 = 0 write cancels it. A G3 sends about ten such writes over 2.4 s.
// The module restarts the emulator after the same delay if the user accepts restarts from the
// inverter, and otherwise raises the declined event. Nothing in the replies changes before that.

namespace {

class GivEnergyLvRestart : public GivEnergyLvInverter {
 protected:
  void SetUp() override {
    GivEnergyLvInverter::SetUp();
    init_events();
    reset_all_events();
    user_selected_accept_inverter_reboot = false;
    datalayer.aggregate.voltage_dV = 520;
    datalayer.aggregate.reported_soc = 5000;
  }
  void TearDown() override {
    user_selected_accept_inverter_reboot = false;
    reset_all_events();
  }

  static std::vector<uint8_t> write(uint8_t device, uint16_t reg, uint16_t value) {
    return with_crc({device, 0x06, static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF),
                     static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value & 0xFF)});
  }

  // Feeds a request and returns whatever goes out after the turnaround. Takes 240 ms, a G3's
  // poll cycle.
  static std::vector<uint8_t> exchange(GivEnergyLvRs485Inverter& inverter, const std::vector<uint8_t>& request) {
    Serial2.tx_buffer.clear();
    feed(request);
    inverter.receive();
    set_millis64(millis64() + 75);
    inverter.receive();
    set_millis64(millis64() + 165);
    return sent();
  }

  // A G3's restart request: ten HR4 = 1 writes over 2.4 s, with the module's 1 s update running.
  static void burst(GivEnergyLvRs485Inverter& inverter, uint8_t device = 1) {
    for (int i = 0; i < 10; i++) {
      exchange(inverter, write(device, 4, 1));
      if (i % 4 == 3) {
        inverter.update_values();
      }
    }
  }

  // Polls and updates once a second for the given number of seconds.
  static void run_s(GivEnergyLvRs485Inverter& inverter, int seconds) {
    for (int s = 0; s < seconds; s++) {
      exchange(inverter, kHrPoll);
      set_millis64(millis64() + 760);
      inverter.update_values();
    }
  }

  // The limits and alarms of a normal mid-charge pack, on the wire.
  static void expect_unchanged(GivEnergyLvRs485Inverter& inverter) {
    const auto reply = exchange(inverter, kHrPoll);
    ASSERT_EQ(reply.size(), 61u);
    EXPECT_EQ(hr(reply, 20), 0u);
    EXPECT_EQ(hr(reply, 25), 9000u);
    EXPECT_EQ(hr(reply, 26), 8000u);
    EXPECT_EQ(hr(reply, 27), 8000u);
    EXPECT_EQ(datalayer.system.status.system_status, ACTIVE);
  }

  static const EVENTS_STRUCT_TYPE& event(EVENTS_ENUM_TYPE e) { return *get_event_pointer(e); }
};

}  // namespace

TEST_F(GivEnergyLvRestart, OtherWritesChangeNothing) {
  user_selected_accept_inverter_reboot = true;
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  for (const auto& w : {write(1, 4, 0), write(1, 4, 2), write(1, 4, 0xFFFF), write(1, 1, 1), write(1, 2, 1),
                        write(1, 3, 1), write(1, 5, 1), write(7, 4, 1)}) {
    exchange(inverter, w);
    inverter.update_values();
  }
  run_s(inverter, 30);
  EXPECT_FALSE(inverter.restart_pending());
  EXPECT_EQ(inverter.restarts_requested(), 0u);
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).state, EVENT_STATE_INACTIVE);
  expect_unchanged(inverter);
}

// Without the user's consent a request raises the declined event once, and again only after a
// minute without one. Nothing else changes.
TEST_F(GivEnergyLvRestart, DeclinedRaisesTheEventOncePerRequestAndChangesNothing) {
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  burst(inverter, 6);  // the pack takes the write addressed to any slot up to 6
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).state, EVENT_STATE_ACTIVE);
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).occurences, 1u);
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).data, 6);
  EXPECT_FALSE(inverter.restart_pending());
  expect_unchanged(inverter);

  run_s(inverter, 30);
  burst(inverter);  // within a minute of the last write: still the same request
  run_s(inverter, 57);
  burst(inverter);
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).occurences, 1u);

  run_s(inverter, 61);
  burst(inverter);
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).occurences, 2u);
  EXPECT_EQ(inverter.restarts_requested(), 0u);
  expect_unchanged(inverter);
}

TEST_F(GivEnergyLvRestart, AcceptedRestartsTwentySecondsAfterTheFirstWrite) {
  user_selected_accept_inverter_reboot = true;
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  const uint64_t first_write_ms = millis64();
  burst(inverter);
  EXPECT_TRUE(inverter.restart_pending());
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).state, EVENT_STATE_INACTIVE);

  // Polls are answered as normal until the restart.
  while (millis64() + 1240 < first_write_ms + 20000) {
    run_s(inverter, 1);
    ASSERT_EQ(inverter.restarts_requested(), 0u) << "restarted " << (millis64() - first_write_ms) << " ms in";
    expect_unchanged(inverter);
  }
  set_millis64(first_write_ms + 19999);
  inverter.update_values();
  EXPECT_EQ(inverter.restarts_requested(), 0u);
  // Twenty seconds after the first write of the burst, not the last.
  set_millis64(first_write_ms + 20000);
  inverter.update_values();
  EXPECT_EQ(inverter.restarts_requested(), 1u);
  EXPECT_FALSE(inverter.restart_pending());

  // The restart takes a few seconds; nothing in the meantime asks for another.
  burst(inverter);
  run_s(inverter, 60);
  EXPECT_EQ(inverter.restarts_requested(), 1u);
}

TEST_F(GivEnergyLvRestart, Hr4ZeroCancelsAPendingRestart) {
  user_selected_accept_inverter_reboot = true;
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  burst(inverter);
  run_s(inverter, 10);
  ASSERT_TRUE(inverter.restart_pending());
  exchange(inverter, write(1, 4, 0));
  EXPECT_FALSE(inverter.restart_pending());
  run_s(inverter, 60);
  EXPECT_EQ(inverter.restarts_requested(), 0u);
  expect_unchanged(inverter);

  // A later request starts afresh.
  const uint64_t first_write_ms = millis64();
  burst(inverter);
  set_millis64(first_write_ms + 19999);
  inverter.update_values();
  EXPECT_EQ(inverter.restarts_requested(), 0u);
  set_millis64(first_write_ms + 20000);
  inverter.update_values();
  EXPECT_EQ(inverter.restarts_requested(), 1u);
}

TEST_F(GivEnergyLvRestart, AWriteToAnySlotUpToSixAsksForIt) {
  user_selected_accept_inverter_reboot = true;
  for (uint8_t device = 0; device <= 6; device++) {
    reset_all_events();
    Serial2.tx_buffer.clear();
    GivEnergyLvRs485Inverter inverter;
    inverter.update_values();
    exchange(inverter, write(device, 4, 1));
    EXPECT_TRUE(inverter.restart_pending()) << "device " << static_cast<int>(device);
  }
}

TEST_F(GivEnergyLvRestart, ActsBeforeTheBatteryHasReported) {
  user_selected_accept_inverter_reboot = true;
  datalayer.battery.status.voltage_dV = 0;
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  const uint64_t first_write_ms = millis64();
  EXPECT_TRUE(exchange(inverter, write(1, 4, 1)).empty()) << "replied before the battery had reported";
  EXPECT_TRUE(inverter.restart_pending());
  set_millis64(first_write_ms + 20000);
  inverter.update_values();
  EXPECT_EQ(inverter.restarts_requested(), 1u);
}

namespace {

// Off grid the restart would pause the battery the house runs on, so with the off grid setting on a
// request is declined even when accepted, and one already waiting is called off when its time is up.
class GivEnergyLvRestartOffGrid : public GivEnergyLvRestart {
 protected:
  void SetUp() override {
    GivEnergyLvRestart::SetUp();
    user_selected_accept_inverter_reboot = true;
  }
  void TearDown() override {
    inverter_off_grid_keep_battery = true;
    handle_inverter_off_grid(false);
    GivEnergyLvRestart::TearDown();
  }
};

}  // namespace

TEST_F(GivEnergyLvRestartOffGrid, DeclinedEvenWhenAccepted) {
  handle_inverter_off_grid(true);
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  burst(inverter, 6);
  EXPECT_FALSE(inverter.restart_pending());
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).state, EVENT_STATE_ACTIVE);
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).data, 6);
  run_s(inverter, 30);
  EXPECT_EQ(inverter.restarts_requested(), 0u);
  expect_unchanged(inverter);
}

TEST_F(GivEnergyLvRestartOffGrid, GoingOffGridCallsOffAPendingRestart) {
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  burst(inverter, 3);
  ASSERT_TRUE(inverter.restart_pending());
  run_s(inverter, 5);

  handle_inverter_off_grid(true);
  run_s(inverter, 30);
  EXPECT_EQ(inverter.restarts_requested(), 0u);
  EXPECT_FALSE(inverter.restart_pending());
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).state, EVENT_STATE_ACTIVE);
  EXPECT_EQ(event(EVENT_INVERTER_REBOOT_DECLINED).data, 3);
  expect_unchanged(inverter);
}

TEST_F(GivEnergyLvRestartOffGrid, SettingOffLetsTheRestartRun) {
  inverter_off_grid_keep_battery = false;
  handle_inverter_off_grid(true);
  GivEnergyLvRs485Inverter inverter;
  inverter.update_values();
  burst(inverter);
  run_s(inverter, 30);
  EXPECT_EQ(inverter.restarts_requested(), 1u);
}
