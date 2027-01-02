#include <gtest/gtest.h>
#include <array>

#include "../../Software/src/battery/BATTERIES.h"
#include "../../Software/src/battery/TESLA-BATTERY.h"
#include "../../Software/src/communication/contactorcontrol/comm_contactorcontrol.h"
#include "../../Software/src/datalayer/battery_aggregate.h"
#include "../../Software/src/datalayer/datalayer.h"
#include "../../Software/src/datalayer/datalayer_extended.h"
#include "../../Software/src/devboard/safety/tesla_lfp_soc100.h"
#include "../../Software/src/devboard/utils/events.h"
#include "../../Software/src/devboard/utils/types.h"

void clear_transmitted_frames();
const std::vector<CAN_frame>& get_transmitted_frames();

// Host tests for the Model 3/Y and newer S/X driver (TeslaBattery).
//
// A test does what the CAN task does. It hands the driver one or more frames,
// then calls update_values(). The checks are on the datalayer fields the
// inverter, the voltage limits, and the event list read after that pass.
// Private members are left alone. Where the firmware truncates a value, the
// expected number is the truncated one.
//
// The pack is a local TeslaBattery. It is not stored in the global battery
// pointer: the test listener deletes that pointer before every test, and
// storing this pack there would free it twice.
//
// SetUp starts a Model 3 with contactor control turned off, so the BMS
// contactor state is what marks the DC bus live. A test that needs an S/X
// pack or a stored chemistry changes that setting and calls setup() again.
//
// Some tests send one frame. Others send the frames a pack would have on
// the bus together, and check the picture one update_values() publishes.
// A scan that has to start with no cell count uses its own pack. The full
// scan publishes that count once per pack.

namespace {

CAN_frame Frame(uint32_t id) {
  CAN_frame frame = {};
  frame.ID = id;
  frame.DLC = 8;
  return frame;
}

// 0x401 brick voltages. Status 0x2A is a full frame of three cells. Status
// 0x02 is the short last frame and carries one cell. The cell count comes
// from these status bytes, so the voltage words stay zero here.
CAN_frame BrickFrame(uint8_t mux, uint8_t flags) {
  CAN_frame frame = Frame(0x401);
  frame.data.u8[0] = mux;
  frame.data.u8[1] = flags;
  return frame;
}

// A full scan plus the second mux-0 frame that publishes the cell count.
void ScanFullFrames(TeslaBattery* pack, uint8_t last_mux) {
  for (uint8_t mux = 0; mux <= last_mux; mux++) {
    pack->handle_incoming_can_frame(BrickFrame(mux, 0x2A));
  }
  pack->handle_incoming_can_frame(BrickFrame(0, 0x2A));
}

// 0x332 mux 1. Max starts at bit 2 (12 bits, 2 mV). Min is the next 12 bits.
CAN_frame CellMinMax(uint16_t max_raw, uint16_t min_raw) {
  CAN_frame frame = Frame(0x332);
  frame.data.u8[0] = (uint8_t)(((max_raw & 0x3F) << 2) | 0x01);
  frame.data.u8[1] = (uint8_t)((max_raw >> 6) & 0x3F);
  frame.data.u8[2] = (uint8_t)(min_raw & 0xFF);
  frame.data.u8[3] = (uint8_t)((min_raw >> 8) & 0x0F);
  return frame;
}

// 0x332 mux 0. 0.5 C per bit, -40 C offset, stored as deci-C.
CAN_frame BrickTemps(uint8_t max_raw, uint8_t min_raw) {
  CAN_frame frame = Frame(0x332);
  frame.data.u8[2] = max_raw;
  frame.data.u8[3] = min_raw;
  // An average inside [min, max] is how the driver tells the firmware layouts apart.
  frame.data.u8[4] = min_raw;
  return frame;
}

// 0x132. Voltage is centivolts. Current is a signed 16-bit word in deciamperes.
CAN_frame HvBus(uint16_t centivolts, uint16_t current_bits) {
  CAN_frame frame = Frame(0x132);
  frame.data.u8[0] = (uint8_t)(centivolts & 0xFF);
  frame.data.u8[1] = (uint8_t)(centivolts >> 8);
  frame.data.u8[2] = (uint8_t)(current_bits & 0xFF);
  frame.data.u8[3] = (uint8_t)(current_bits >> 8);
  return frame;
}

// 0x292 UI SOC, 10 bits from bit 10, in 0.1 percent.
CAN_frame SocUi(uint16_t raw_tenth_percent) {
  CAN_frame frame = Frame(0x292);
  frame.data.u8[1] = (uint8_t)((raw_tenth_percent & 0x3F) << 2);
  frame.data.u8[2] = (uint8_t)((raw_tenth_percent >> 6) & 0x0F);
  return frame;
}

// 0x292 SOC min, UI SOC, brick SOC max and average, 10 bits each from bit 0, in 0.1 percent.
CAN_frame SocFields(uint64_t min, uint64_t ui, uint64_t max, uint64_t ave) {
  const uint64_t raw = min | (ui << 10) | (max << 20) | (ave << 30);
  CAN_frame frame = Frame(0x292);
  for (int i = 0; i < 5; i++) {
    frame.data.u8[i] = (uint8_t)(raw >> (8 * i));
  }
  return frame;
}

// 0x2D2 discharge current limit, 14 bits from bit 48, scale 0.128 A.
CAN_frame DischargeLimit(uint16_t raw) {
  CAN_frame frame = Frame(0x2D2);
  frame.data.u8[6] = (uint8_t)(raw & 0xFF);
  frame.data.u8[7] = (uint8_t)((raw >> 8) & 0x3F);
  return frame;
}

// 0x2D2 carries the charge limit in the preceding 14 bits, scale 0.1 A.
// update_values() does not turn that current into charge power.
CAN_frame CurrentLimits(uint16_t charge_raw, uint16_t discharge_raw) {
  CAN_frame frame = DischargeLimit(discharge_raw);
  frame.data.u8[4] = (uint8_t)(charge_raw & 0xFF);
  frame.data.u8[5] = (uint8_t)((charge_raw >> 8) & 0x3F);
  return frame;
}

// 0x401 with the three cell words filled in. The driver divides each raw
// count by 10 and stores millivolts at mux * 3.
CAN_frame BrickVoltages(uint8_t mux, uint8_t flags, uint16_t cell0, uint16_t cell1, uint16_t cell2) {
  CAN_frame frame = BrickFrame(mux, flags);
  frame.data.u8[2] = (uint8_t)(cell0 & 0xFF);
  frame.data.u8[3] = (uint8_t)(cell0 >> 8);
  frame.data.u8[4] = (uint8_t)(cell1 & 0xFF);
  frame.data.u8[5] = (uint8_t)(cell1 >> 8);
  frame.data.u8[6] = (uint8_t)(cell2 & 0xFF);
  frame.data.u8[7] = (uint8_t)(cell2 >> 8);
  return frame;
}

// 0x320 mux 2. CAC-change is bit 2 of byte 3. SOC-change is bit 4.
// CAC-change is an alert, not an amp-hour reading.
CAN_frame AlertMux2(bool cac_change, bool soc_change) {
  CAN_frame frame = Frame(0x320);
  frame.data.u8[0] = 2;
  frame.data.u8[3] = (uint8_t)((cac_change ? 0x04 : 0) | (soc_change ? 0x10 : 0));
  return frame;
}

// 0x212 BMS_status. Contactor state is the low 3 bits of byte 1.
// Isolation resistance is 10 bits at bit 19, in steps of 10 kOhm. The
// datalayer stores that count times 10, in kOhm. Raw 16 is byte 2 = 128.
CAN_frame BmsStatus(uint8_t contactor_state, uint16_t isolation_raw = 0) {
  CAN_frame frame = Frame(0x212);
  frame.data.u8[1] = (uint8_t)(contactor_state & 0x07);
  frame.data.u8[2] = (uint8_t)((isolation_raw & 0x1F) << 3);
  frame.data.u8[3] = (uint8_t)((isolation_raw >> 5) & 0x1F);
  return frame;
}

// 0x20A HVP_contactorState. HVIL status is the low 4 bits of byte 5.
CAN_frame HvilStatus(uint8_t hvil) {
  CAN_frame frame = Frame(0x20A);
  frame.data.u8[5] = (uint8_t)(hvil & 0x0F);
  return frame;
}

// 0x7AA mux 5. 12 V rail is a 12-bit value in 0.1 V, starting at bit 36.
CAN_frame TwelveVolt(uint16_t raw_tenth_volt) {
  CAN_frame frame = Frame(0x7AA);
  frame.data.u8[0] = 5;
  frame.data.u8[4] = (uint8_t)((raw_tenth_volt & 0x0F) << 4);
  frame.data.u8[5] = (uint8_t)(raw_tenth_volt >> 4);
  return frame;
}

// 0x7AA mux 2. Pack-end voltages. Zero means the contactors are open.
CAN_frame PackEnds(uint16_t negative_raw, uint16_t positive_raw) {
  CAN_frame frame = Frame(0x7AA);
  frame.data.u8[0] = 2;
  frame.data.u8[2] = (uint8_t)(negative_raw & 0xFF);
  frame.data.u8[3] = (uint8_t)(negative_raw >> 8);
  frame.data.u8[4] = (uint8_t)(positive_raw & 0xFF);
  frame.data.u8[5] = (uint8_t)(positive_raw >> 8);
  return frame;
}

void ExpectNca3YLimits() {
  EXPECT_EQ(datalayer.battery.info.max_design_voltage_dV, 4030);
  EXPECT_EQ(datalayer.battery.info.min_design_voltage_dV, 2850);
  EXPECT_EQ(datalayer.battery.info.max_cell_voltage_mV, 4250);
  EXPECT_EQ(datalayer.battery.info.min_cell_voltage_mV, 2950);
  EXPECT_EQ(datalayer.battery.info.max_cell_voltage_deviation_mV, 500);
}

void ExpectLfpLimits() {
  EXPECT_EQ(datalayer.battery.info.max_design_voltage_dV, 3880);
  EXPECT_EQ(datalayer.battery.info.min_design_voltage_dV, 2968);
  EXPECT_EQ(datalayer.battery.info.max_cell_voltage_mV, 3650);
  EXPECT_EQ(datalayer.battery.info.min_cell_voltage_mV, 2800);
  EXPECT_EQ(datalayer.battery.info.max_cell_voltage_deviation_mV, 400);
}

void ExpectSxLimits() {
  EXPECT_EQ(datalayer.battery.info.max_design_voltage_dV, 4600);
  EXPECT_EQ(datalayer.battery.info.min_design_voltage_dV, 2850);
  EXPECT_EQ(datalayer.battery.info.max_cell_voltage_mV, 4250);
  EXPECT_EQ(datalayer.battery.info.min_cell_voltage_mV, 2950);
  EXPECT_EQ(datalayer.battery.info.max_cell_voltage_deviation_mV, 500);
}

// The fixture pack is counted by the first full scan. Later scans that must
// start uncounted get their own object, and this deletes it.
struct LocalPack {
  TeslaBattery* pack;
  LocalPack() : pack(new TeslaBattery()) { pack->setup(); }
  ~LocalPack() { delete pack; }
  LocalPack(const LocalPack&) = delete;
  LocalPack& operator=(const LocalPack&) = delete;
  TeslaBattery* get() const { return pack; }
  TeslaBattery* operator->() const { return pack; }
};

EVENTS_STATE_TYPE EventState(EVENTS_ENUM_TYPE event) {
  return get_event_pointer(event)->state;
}

}  // namespace

// Saves the settings this file changes. setup() reads them and writes the
// pack limits, so a value left behind would leak into the next test file.
class TeslaBatteryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    saved_type_ = user_selected_battery_type;
    saved_chemistry_ = user_selected_battery_chemistry;
    saved_chassis_ = user_selected_tesla_GTW_chassisType;
    saved_pack_energy_ = user_selected_tesla_GTW_packEnergy;
    saved_balancing_ = datalayer.battery_settings.user_requests_balancing;
    saved_contactor_control_ = contactor_control_enabled;

    user_selected_battery_type = BatteryType::TeslaModel3Y;
    user_selected_tesla_GTW_chassisType = 2;  // Model 3
    contactor_control_enabled = false;

    pack_ = new TeslaBattery();
    pack_->setup();
  }

  void TearDown() override {
    delete pack_;
    pack_ = nullptr;

    user_selected_battery_type = saved_type_;
    user_selected_battery_chemistry = saved_chemistry_;
    user_selected_tesla_GTW_chassisType = saved_chassis_;
    user_selected_tesla_GTW_packEnergy = saved_pack_energy_;
    user_selected_tesla_lfp_version = 0;
    datalayer.battery_settings.user_requests_balancing = saved_balancing_;
    contactor_control_enabled = saved_contactor_control_;
  }

  // One frame and one update_values() per second (the update runs at 1 Hz)
  void FeedSeconds(int seconds, const CAN_frame& frame) {
    for (int second = 1; second <= seconds; second++) {
      pack_->handle_incoming_can_frame(frame);
      pack_->update_values();
    }
  }

  TeslaBattery* pack_ = nullptr;

  BatteryType saved_type_ = BatteryType::None;
  battery_chemistry_enum saved_chemistry_ = battery_chemistry_enum::NCA;
  uint16_t saved_chassis_ = 0;
  uint16_t saved_pack_energy_ = 0;
  bool saved_balancing_ = false;
  bool saved_contactor_control_ = false;
};

// ---- Pack snapshot, contactors and faults ----

// The inverter stops at max_design_voltage_dV and min_design_voltage_dV.
// On a Model 3 or Model Y, more than 101 cells selects LFP. Chassis 0 is
// Model S and chassis 1 is Model X: a 108-cell scan still publishes the
// count, and the 460 V window stays. Chassis 3 is Model Y and does select
// LFP. A stored LFP chemistry stays LFP through a 96-cell scan. The 96-cell
// NCA pack is the snapshot below.
//
// The 106-cell pack is the short last frame alone, mux 35. Two mux-0 frames
// and nothing else publish 3 cells, which is too small to leave NCA.
TEST_F(TeslaBatteryTest, CellCountAndChassisSelectTheVoltageWindow) {
  ScanFullFrames(pack_, 35);
  pack_->update_values();

  EXPECT_EQ(datalayer.battery.info.number_of_cells, 108);
  EXPECT_EQ(datalayer.battery.info.chemistry, battery_chemistry_enum::LFP);
  ExpectLfpLimits();

  {
    datalayer.battery.info.chemistry = battery_chemistry_enum::NCA;
    LocalPack partial;
    partial->handle_incoming_can_frame(BrickFrame(35, 0x02));
    partial->update_values();

    EXPECT_EQ(datalayer.battery.info.number_of_cells, 106);
    EXPECT_EQ(datalayer.battery.info.chemistry, battery_chemistry_enum::LFP);
    ExpectLfpLimits();
  }

  {
    datalayer.battery.info.chemistry = battery_chemistry_enum::NCA;
    LocalPack three_cells;
    three_cells->handle_incoming_can_frame(BrickFrame(0, 0x2A));
    three_cells->handle_incoming_can_frame(BrickFrame(0, 0x2A));
    three_cells->update_values();

    EXPECT_EQ(datalayer.battery.info.number_of_cells, 3);
    EXPECT_EQ(datalayer.battery.info.chemistry, battery_chemistry_enum::NCA);
    ExpectNca3YLimits();
  }

  {
    datalayer.battery.info.chemistry = battery_chemistry_enum::NCA;
    user_selected_battery_type = BatteryType::TeslaModelSX;
    user_selected_tesla_GTW_chassisType = 0;
    LocalPack model_s;
    ScanFullFrames(model_s.get(), 35);
    model_s->update_values();

    EXPECT_EQ(datalayer.battery.info.number_of_cells, 108);
    EXPECT_EQ(datalayer.battery.info.chemistry, battery_chemistry_enum::NCA);
    ExpectSxLimits();
  }

  {
    datalayer.battery.info.chemistry = battery_chemistry_enum::NCA;
    user_selected_battery_type = BatteryType::TeslaModelSX;
    user_selected_tesla_GTW_chassisType = 1;
    LocalPack model_x;
    ScanFullFrames(model_x.get(), 35);
    model_x->update_values();

    EXPECT_EQ(datalayer.battery.info.number_of_cells, 108);
    EXPECT_EQ(datalayer.battery.info.chemistry, battery_chemistry_enum::NCA);
    ExpectSxLimits();
  }

  {
    datalayer.battery.info.chemistry = battery_chemistry_enum::NCA;
    user_selected_battery_type = BatteryType::TeslaModel3Y;
    user_selected_tesla_GTW_chassisType = 3;
    LocalPack model_y;
    ScanFullFrames(model_y.get(), 35);
    model_y->update_values();

    EXPECT_EQ(datalayer.battery.info.number_of_cells, 108);
    EXPECT_EQ(datalayer.battery.info.chemistry, battery_chemistry_enum::LFP);
    ExpectLfpLimits();
  }

  {
    user_selected_battery_chemistry = battery_chemistry_enum::LFP;
    datalayer.battery.info.chemistry = battery_chemistry_enum::LFP;
    user_selected_battery_type = BatteryType::TeslaModel3Y;
    user_selected_tesla_GTW_chassisType = 2;
    LocalPack stored_lfp;
    ExpectLfpLimits();

    ScanFullFrames(stored_lfp.get(), 31);
    stored_lfp->update_values();

    EXPECT_EQ(datalayer.battery.info.number_of_cells, 96);
    EXPECT_EQ(datalayer.battery.info.chemistry, battery_chemistry_enum::LFP);
    ExpectLfpLimits();
  }
}

// The LFP version the user has chosen decides, not the number of cells that has been counted
TEST_F(TeslaBatteryTest, LfpVersionsWithFewerCellsHaveALowerPackVoltageLimit) {
  const struct {
    uint8_t cells;
    uint16_t max_dV;
  } versions[] = {{0, 3880}, {108, 3880}, {106, 3808}, {105, 3772}, {0, 3880}};  // The last one does not exist
  for (uint16_t version = 0; version < 5; version++) {
    user_selected_tesla_lfp_version = version;
    user_selected_battery_chemistry = datalayer.battery.info.chemistry = battery_chemistry_enum::LFP;
    LocalPack pack;
    EXPECT_EQ(tesla_lfp_cells(), versions[version].cells);
    EXPECT_EQ(datalayer.battery.info.max_design_voltage_dV, versions[version].max_dV) << "At the start, " << version;
    ScanFullFrames(pack.get(), 34);
    pack->update_values();
    EXPECT_EQ(datalayer.battery.info.max_design_voltage_dV, versions[version].max_dV) << version;

    user_selected_battery_chemistry = battery_chemistry_enum::NCA;  // LFP only found by the number of cells
    EXPECT_EQ(tesla_lfp_cells(), 0);
    pack->update_values();
    ExpectLfpLimits();
  }
}

// Known LFP versions: full power until 3450 mV, then linear to the float charge power at 3600 mV, whatever the SOC
TEST_F(TeslaBatteryTest, ChargePowerFollowsTheHighestLfpCell) {
  const struct {
    uint16_t cell_mV;
    uint32_t full_W, float_W, expected_W;
  } steps[] = {{3380, 8000, 500, 8000},  {3450, 8000, 500, 8000}, {3500, 8000, 500, 5500}, {3550, 8000, 500, 3000},
               {3600, 8000, 500, 500},   {3700, 8000, 500, 500},  {3640, 8000, 0, 400},  // Never 0 W
               {3640, 300, 500, 300},    {3640, 0, 500, 0},                              // Never more than before
               {3525, 200000, 0, 100200}};                                               // Several packs
  user_selected_battery_chemistry = battery_chemistry_enum::LFP;
  for (const auto& step : steps) {
    datalayer.battery.status.cell_max_voltage_mV = step.cell_mV;
    user_selected_tesla_lfp_version = 3;
    EXPECT_EQ(pack_->max_charge_taper_start_percent(), 95);
    EXPECT_EQ(pack_->cell_voltage_taper_W(step.full_W, step.float_W), step.expected_W) << step.cell_mV;
    datalayer.battery_settings.user_requests_balancing = true;  // It has its own charge power
    EXPECT_EQ(pack_->cell_voltage_taper_W(step.full_W, step.float_W), step.full_W);
    datalayer.battery_settings.user_requests_balancing = false;
    user_selected_tesla_lfp_version = 0;
    EXPECT_EQ(pack_->max_charge_taper_start_percent(), 85);
    EXPECT_EQ(pack_->cell_voltage_taper_W(step.full_W, step.float_W), step.full_W);
  }
}

// State 4 is CLOSED, state 1 is OPEN, state 5 is WELDED. With contactor
// control off, the bus is live only while the BMS says closed. State 5
// latches the welded-contactor event, and the following OPEN leaves that
// latch up. With contactor control on, the board owns dc_bus_live: a BMS
// CLOSED frame leaves a dead bus dead, and a BMS OPEN frame leaves a live
// bus live. Welded still latches on that path, and the bus stays as the
// board left it. clear_event does not drop a latch, so that last pass
// starts from a clear event list.
//
// setup() lets the inverter close this pack. The flag starts false.
// Isolation is on this same frame, 10 kOhm per bit. Raw 0 publishes 0 kOhm
// and still marks the reading available. Raw 16 publishes 160 kOhm.
TEST_F(TeslaBatteryTest, ContactorStatePublishesTheDcBusAndAWeldLatch) {
  datalayer.system.status.battery_allows_contactor_closing = false;
  pack_->setup();
  EXPECT_TRUE(datalayer.system.status.battery_allows_contactor_closing);

  pack_->handle_incoming_can_frame(BmsStatus(1));
  pack_->update_values();
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);
  EXPECT_TRUE(datalayer.battery.status.insulation_resistance_available);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 0);

  pack_->handle_incoming_can_frame(BmsStatus(4, 16));
  pack_->update_values();
  EXPECT_TRUE(datalayer.system.status.dc_bus_live);
  EXPECT_EQ(datalayer.battery.status.insulation_resistance_kOhm, 160);

  pack_->handle_incoming_can_frame(BmsStatus(5));
  pack_->update_values();
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);
  EXPECT_EQ(EventState(EVENT_CONTACTOR_WELDED), EVENT_STATE_ACTIVE_LATCHED);

  pack_->handle_incoming_can_frame(BmsStatus(1));
  pack_->update_values();
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);
  EXPECT_EQ(EventState(EVENT_CONTACTOR_WELDED), EVENT_STATE_ACTIVE_LATCHED);

  contactor_control_enabled = true;
  datalayer.system.status.dc_bus_live = false;
  pack_->handle_incoming_can_frame(BmsStatus(4));
  pack_->update_values();
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);

  datalayer.system.status.dc_bus_live = true;
  pack_->handle_incoming_can_frame(BmsStatus(1));
  pack_->update_values();
  EXPECT_TRUE(datalayer.system.status.dc_bus_live);

  reset_all_events();
  datalayer.system.status.dc_bus_live = true;
  pack_->handle_incoming_can_frame(BmsStatus(5));
  pack_->update_values();
  EXPECT_TRUE(datalayer.system.status.dc_bus_live);
  EXPECT_EQ(EventState(EVENT_CONTACTOR_WELDED), EVENT_STATE_ACTIVE_LATCHED);
}

// 0x212 with the contactor state (1 open, 3 closing, 4 closed) and the BMS state (1 drive, 4 isolation check, 6 fault), and
// 0x20A with the two contactors (1 open, 2 precharge, 4 pulled in, 6 economized)
TEST_F(TeslaBatteryTest, MainPageIsGreenOnlyWithClosedContactors) {
  emulator_pause_request_ON = false;  // Of other tests, as the events
  reset_all_events();
  datalayer.system.status.inverter_allows_contactor_closing = true;
  auto feed = [this](int seconds, uint8_t contactors, uint8_t bms, uint8_t positive, uint8_t negative) {
    for (int i = 0; i < seconds; i++) {
      CAN_frame status = BmsStatus(contactors);
      status.data.u8[4] = bms;
      pack_->handle_incoming_can_frame(status);
      CAN_frame both = Frame(0x20A);
      both.data.u8[0] = (uint8_t)(positive << 3 | negative);
      pack_->handle_incoming_can_frame(both);
      pack_->handle_incoming_can_frame(SocFields(300, 303, 306, 303));  // Else there is an event for the missing SOC
      pack_->update_values();
    }
  };
  const EMULATOR_STATUS green = EMULATOR_STATUS::STATUS_OK, yellow = EMULATOR_STATUS::STATUS_WARNING,
                        red = EMULATOR_STATUS::STATUS_ERROR;
  const struct {
    int seconds;
    uint8_t contactors, bms, positive, negative;
    pack_contactors_enum state;
    EMULATOR_STATUS colour;
    int events;
  } steps[] = {
      // A normal closing: one contactor at a time for the isolation check, then precharge
      {21, 1, 4, 1, 6, PACK_CONTACTORS_CLOSING, yellow, 0},
      {10, 1, 4, 1, 1, PACK_CONTACTORS_CLOSING, yellow, 0},
      {21, 1, 4, 6, 1, PACK_CONTACTORS_CLOSING, yellow, 0},
      {2, 3, 0, 2, 1, PACK_CONTACTORS_CLOSING, yellow, 0},
      {1, 4, 1, 6, 6, PACK_CONTACTORS_CLOSED, green, 0},
      {1, 4, 1, 6, 1, PACK_CONTACTORS_CLOSING, yellow, 0},  // One closed contactor is not enough
      {1, 4, 1, 1, 4, PACK_CONTACTORS_CLOSING, yellow, 0},
      {1, 4, 1, 0, 0, PACK_CONTACTORS_CLOSED, green, 0},  // Without 0x20A the BMS decides alone
      // Stuck in the isolation check, then the BMS gives up, and later it closes after all
      {119, 1, 4, 6, 1, PACK_CONTACTORS_CLOSING, yellow, 0},
      {1, 1, 4, 6, 1, PACK_CONTACTORS_NOT_CLOSED, red, 1},
      {300, 1, 6, 1, 1, PACK_CONTACTORS_NOT_CLOSED, red, 1},
      {1, 4, 1, 6, 6, PACK_CONTACTORS_CLOSED, green, 1},
      // The BMS may still be in FAULT from before when the closing starts
      {9, 1, 6, 1, 1, PACK_CONTACTORS_CLOSING, yellow, 1},
      {1, 1, 6, 1, 1, PACK_CONTACTORS_NOT_CLOSED, red, 2},
  };
  for (const auto& step : steps) {
    feed(step.seconds, step.contactors, step.bms, step.positive, step.negative);
    const int row = &step - steps;
    EXPECT_EQ(datalayer.battery.status.pack_contactors, step.state) << row;
    EXPECT_EQ(get_emulator_status(), step.colour) << row;
    EXPECT_EQ(get_event_pointer(EVENT_CONTACTORS_NOT_CLOSED)->occurences, step.events) << row;
    EXPECT_EQ(EventState(EVENT_CONTACTORS_NOT_CLOSED) == EVENT_STATE_ACTIVE, step.colour == red) << row;
  }
  EXPECT_EQ(datalayer.system.status.system_status, ACTIVE)
      << "Only shown. In FAULT the emulator would open the contactors";

  // BMS_a151 comes just before the FAULT, when the isolation check has failed
  auto event_has = [](const char* text) {
    return std::string(get_event_message_string(EVENT_CONTACTORS_NOT_CLOSED).c_str()).find(text) != std::string::npos;
  };
  EXPECT_FALSE(event_has("BMS_a151"));
  CAN_frame alerts = Frame(0x320);
  alerts.data.u8[0] = 2;
  alerts.data.u8[4] = 0x04;
  pack_->handle_incoming_can_frame(alerts);
  feed(1, 4, 1, 6, 6);
  feed(10, 1, 6, 1, 1);
  EXPECT_TRUE(event_has("its isolation check failed (BMS_a151)"));
  set_event(EVENT_CONTACTORS_NOT_CLOSED, 6, 2);
  EXPECT_EQ(std::string(get_event_message_string(EVENT_CONTACTORS_NOT_CLOSED_BAT2).c_str()).find("a151"),
            std::string::npos);  // The second pack has its own reason
  clear_event(EVENT_CONTACTORS_NOT_CLOSED, 2);

  // Opened on purpose, or the inverter does not allow closing: no time limit
  datalayer.system.info.equipment_stop_active = true;
  feed(300, 1, 0, 1, 1);
  EXPECT_EQ(datalayer.battery.status.pack_contactors, PACK_CONTACTORS_OPEN);
  EXPECT_EQ(get_emulator_status(), yellow);
  EXPECT_NE(EventState(EVENT_CONTACTORS_NOT_CLOSED), EVENT_STATE_ACTIVE);
  datalayer.system.info.equipment_stop_active = false;
  feed(119, 1, 4, 1, 6);
  EXPECT_EQ(datalayer.battery.status.pack_contactors, PACK_CONTACTORS_CLOSING) << "A new closing gets its full time";

  // The worst pack decides
  feed(1, 4, 1, 6, 6);
  EXPECT_EQ(get_emulator_status(), green);
  datalayer.battery2.status.pack_contactors = PACK_CONTACTORS_NOT_CLOSED;
  EXPECT_EQ(get_emulator_status(), red);
  datalayer.battery2.status.pack_contactors = PACK_CONTACTORS_NOT_MONITORED;
}

// Contactors switched by the emulator itself: only the events decide, as before
TEST_F(TeslaBatteryTest, PackContactorsAreNotMonitoredWithContactorControl) {
  contactor_control_enabled = true;
  pack_->handle_incoming_can_frame(BmsStatus(1));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.pack_contactors, PACK_CONTACTORS_NOT_MONITORED);
}

// Still-alive, an opened HVIL, the pyro window, and the 12 V rail. 0x001 is
// not a frame this driver counts, so the timer stays at zero until a pack
// frame arrives. HVIL status 3 means a high-voltage cable was opened while
// the pack was in use. Any other status clears that fault.
//
// The pyro window is 5 dV through 50 dV, including both ends. 40 raw is 4 dV
// and stays clear. 50 raw is 5 dV and raises. 500 raw is 50 dV and stays
// raised. 510 raw is 51 dV and clears, and so does a normal pack voltage.
//
// A 12 V reading of 0 is skipped. It does not raise the low-rail event, and
// it does not clear one that is already up. 116 raw is 11.6 V and raises
// while both pack ends are 0. 117 raw is 11.7 V, which is not under the
// limit, so it clears. A non-zero pack end clears the event even while the
// rail is still 11.6 V.
TEST_F(TeslaBatteryTest, PackFaultsPublishTheEventList) {
  datalayer.battery.status.CAN_battery_still_alive = 0;
  pack_->handle_incoming_can_frame(Frame(0x001));
  EXPECT_EQ(datalayer.battery.status.CAN_battery_still_alive, 0);

  pack_->handle_incoming_can_frame(HvBus(37030, 0));
  EXPECT_EQ(datalayer.battery.status.CAN_battery_still_alive, CAN_STILL_ALIVE);

  pack_->handle_incoming_can_frame(HvilStatus(3));
  pack_->update_values();
  EXPECT_EQ(EventState(EVENT_INTERNAL_OPEN_FAULT), EVENT_STATE_ACTIVE);

  pack_->handle_incoming_can_frame(HvilStatus(0));
  pack_->update_values();
  EXPECT_EQ(EventState(EVENT_INTERNAL_OPEN_FAULT), EVENT_STATE_INACTIVE);

  pack_->handle_incoming_can_frame(HvBus(40, 0));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.voltage_dV, 4);
  EXPECT_EQ(EventState(EVENT_BATTERY_FUSE), EVENT_STATE_INACTIVE);

  pack_->handle_incoming_can_frame(HvBus(50, 0));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.voltage_dV, 5);
  EXPECT_EQ(EventState(EVENT_BATTERY_FUSE), EVENT_STATE_ACTIVE);

  pack_->handle_incoming_can_frame(HvBus(500, 0));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.voltage_dV, 50);
  EXPECT_EQ(EventState(EVENT_BATTERY_FUSE), EVENT_STATE_ACTIVE);

  pack_->handle_incoming_can_frame(HvBus(510, 0));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.voltage_dV, 51);
  EXPECT_EQ(EventState(EVENT_BATTERY_FUSE), EVENT_STATE_INACTIVE);

  pack_->handle_incoming_can_frame(HvBus(37030, 0));
  pack_->update_values();
  EXPECT_EQ(EventState(EVENT_BATTERY_FUSE), EVENT_STATE_INACTIVE);

  pack_->handle_incoming_can_frame(PackEnds(0, 0));
  pack_->handle_incoming_can_frame(TwelveVolt(0));
  pack_->update_values();
  EXPECT_EQ(EventState(EVENT_12V_LOW), EVENT_STATE_INACTIVE);

  pack_->handle_incoming_can_frame(TwelveVolt(116));
  pack_->update_values();
  EXPECT_EQ(EventState(EVENT_12V_LOW), EVENT_STATE_ACTIVE);

  pack_->handle_incoming_can_frame(TwelveVolt(0));
  pack_->update_values();
  EXPECT_EQ(EventState(EVENT_12V_LOW), EVENT_STATE_ACTIVE);

  pack_->handle_incoming_can_frame(TwelveVolt(117));
  pack_->update_values();
  EXPECT_EQ(EventState(EVENT_12V_LOW), EVENT_STATE_INACTIVE);

  pack_->handle_incoming_can_frame(TwelveVolt(116));
  pack_->update_values();
  EXPECT_EQ(EventState(EVENT_12V_LOW), EVENT_STATE_ACTIVE);

  pack_->handle_incoming_can_frame(PackEnds(1, 0));
  pack_->update_values();
  EXPECT_EQ(EventState(EVENT_12V_LOW), EVENT_STATE_INACTIVE);
}

// The frames a Model 3 pack has on the bus, published in one pass. 37030
// centivolts is 3703 dV. The current word is signed: 0xFFD4 is -44 dA, and
// 225 stays a positive charge. 80.0% UI SOC is 8000, above the byte boundary
// at 50%. 12.3% is checked when balancing restores the CAN SOC. Pack energy
// 1 is 74 kWh, so 80.0% is 59200 Wh. Cell min/max use the 2 mV step, and the
// temperature frame that follows them has to leave those cells in place.
// Discharge power is whole amps times whole volts: 430 raw truncates to 55 A
// and 3703 dV / 10 drops the 0.3 V. The override starts high enough to show
// that product. The next pass lowers it, and 20350 W publishes as 5000 W.
// Charge power is the user setting. A 1000 A charge limit on the same frame
// does not change it, and before that setting is raised the charge power
// stays 0. Switching the gateway setting to 100 kWh moves the remaining
// energy and leaves the measurements and the cap in place.
TEST_F(TeslaBatteryTest, Model3YSnapshotPublishesTheInverterPicture) {
  user_selected_tesla_GTW_packEnergy = 1;
  pack_->setup();
  datalayer.battery.status.override_discharge_power_W = 1000000;

  ScanFullFrames(pack_, 31);
  pack_->handle_incoming_can_frame(HvBus(37030, 0xFFD4));
  pack_->handle_incoming_can_frame(SocUi(800));
  pack_->handle_incoming_can_frame(CellMinMax(2001, 1801));
  pack_->handle_incoming_can_frame(BrickTemps(101, 80));
  pack_->handle_incoming_can_frame(CurrentLimits(10000, 430));
  pack_->update_values();

  EXPECT_EQ(datalayer.battery.status.voltage_dV, 3703);
  EXPECT_EQ(datalayer.battery.status.current_dA, -44);
  EXPECT_EQ(datalayer.battery.status.real_soc, 8000);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9900);
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 74000u);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 59200u);
  EXPECT_EQ(datalayer.battery.status.cell_max_voltage_mV, 4002);
  EXPECT_EQ(datalayer.battery.status.cell_min_voltage_mV, 3602);
  EXPECT_EQ(datalayer.battery.status.temperature_max_dC, 105);
  EXPECT_EQ(datalayer.battery.status.temperature_min_dC, 0);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 55u * 370u);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.battery.info.number_of_cells, 96);
  EXPECT_EQ(datalayer.battery.info.chemistry, battery_chemistry_enum::NCA);
  ExpectNca3YLimits();
  EXPECT_EQ(datalayer.battery.status.CAN_battery_still_alive, CAN_STILL_ALIVE);

  pack_->handle_incoming_can_frame(HvBus(37030, 225));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.voltage_dV, 3703);
  EXPECT_EQ(datalayer.battery.status.current_dA, 225);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 55u * 370u);

  datalayer.battery.status.override_discharge_power_W = 5000;
  datalayer.battery.status.override_charge_power_W = 4000;
  pack_->handle_incoming_can_frame(CurrentLimits(10000, 430));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 5000u);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 4000u);

  user_selected_tesla_GTW_packEnergy = 3;
  pack_->setup();
  pack_->update_values();

  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 100000u);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 80000u);
  EXPECT_EQ(datalayer.battery.status.real_soc, 8000);
  EXPECT_EQ(datalayer.battery.status.voltage_dV, 3703);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 5000u);
  ExpectNca3YLimits();
}

// A full 0x401 frame stores three cells at mux * 3. 37025 raw is 3702 mV.
// The short last frame stores only its first cell, and the cells already
// stored stay where they are.
TEST_F(TeslaBatteryTest, BrickVoltagesLandInTheCellArray) {
  pack_->handle_incoming_can_frame(BrickVoltages(1, 0x2A, 37025, 36009, 35001));
  pack_->handle_incoming_can_frame(BrickVoltages(4, 0x02, 11111, 22222, 33333));
  pack_->update_values();

  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[2], 0);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[3], 3702);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[4], 3600);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[5], 3500);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[6], 0);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[12], 1111);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[13], 0);
  EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[14], 0);
}

// What the Cellmonitor gets. 0x712 has three sensors per page, frames from EV-CANlogs tesla-model3-battery-only.log
TEST_F(TeslaBatteryTest, CellmonitorShowsSensorsAndModules) {
  auto feed = [this](std::initializer_list<uint8_t> bytes) {
    CAN_frame frame = Frame(0x712);
    std::copy(bytes.begin(), bytes.end(), frame.data.u8);
    pack_->handle_incoming_can_frame(frame);
  };
  auto json = [this] {
    return std::string(pack_->cellmonitor_json().c_str());
  };
  EXPECT_EQ(json(), "");
  feed({0x00, 0x2A, 0x48, 0x03, 0x02, 0x03, 0x66, 0x03});
  feed({0x01, 0x2A, 0xA2, 0x03, 0x98, 0x03, 0x52, 0x03});
  feed({0x02, 0x0A, 0x16, 0x03, 0x48, 0x03, 0x00, 0x00});  // The third one is not fitted
  feed({0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
  EXPECT_EQ(json(), ",\"s\":[840,770,870,930,920,850,790,840]");
  // Not from a log: -5.20 C, then a bad and a bypassed sensor
  feed({0x00, 0x02 | (0x01 << 2) | (0x03 << 4), 0xF8, 0xFD, 0x10, 0x27, 0x10, 0x27});
  EXPECT_EQ(json(), ",\"s\":[-520,null,null,930,920,850,790,840]");

  // The modules of a Model 3/Y LFP pack
  datalayer.battery.info.number_of_cells = 108;
  EXPECT_EQ(json().find("\"m\""), std::string::npos) << "Not LFP";
  datalayer.battery.info.chemistry = battery_chemistry_enum::LFP;
  EXPECT_EQ(json().find(",\"m\":[26,28,28,26],\"o\":\"Top: rear end"), 0u);
  datalayer.battery.info.number_of_cells = 106;
  EXPECT_EQ(json().find(",\"m\":[25,28,28,25]"), 0u);
}

// ---- Alerts, balancing and the CAC decode ----

// BMS_a145 raises a latched SOC-recalibration event. BMS_a143 on the same
// mux is only an alert bit: SOH stays at the 99% default, which is how
// this driver says it has no SOH estimate. A later frame with both bits
// clear drops the matrix bits. clear_event only clears an active event, so
// the latched recalibration stays up.
TEST_F(TeslaBatteryTest, SocChangeAlertIsLatchedAndCacChangeIsOnlyAnAlert) {
  pack_->handle_incoming_can_frame(AlertMux2(true, false));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9900);
  EXPECT_TRUE(datalayer_extended.tesla.BMS_alertMatrixActive[72]);
  EXPECT_FALSE(datalayer_extended.tesla.BMS_alertMatrixActive[74]);
  EXPECT_EQ(EventState(EVENT_BATTERY_SOC_RECALIBRATION), EVENT_STATE_INACTIVE);

  pack_->handle_incoming_can_frame(AlertMux2(true, true));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9900);
  EXPECT_TRUE(datalayer_extended.tesla.BMS_alertMatrixActive[72]);
  EXPECT_TRUE(datalayer_extended.tesla.BMS_alertMatrixActive[74]);
  EXPECT_EQ(EventState(EVENT_BATTERY_SOC_RECALIBRATION), EVENT_STATE_ACTIVE_LATCHED);

  pack_->handle_incoming_can_frame(AlertMux2(false, false));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9900);
  EXPECT_FALSE(datalayer_extended.tesla.BMS_alertMatrixActive[72]);
  EXPECT_FALSE(datalayer_extended.tesla.BMS_alertMatrixActive[74]);
  EXPECT_EQ(EventState(EVENT_BATTERY_SOC_RECALIBRATION), EVENT_STATE_ACTIVE_LATCHED);
}

// A balancing request is the pass that may step outside the chemistry
// window. SOC becomes 99%, the max voltage limits and the charge power come
// from the balancing settings, and the minimum limits stay. Clearing the
// request publishes the CAN SOC, the NCA window, and the user charge power.
//
// That override sits inside the Model 3/Y chassis check. Model X is chassis
// 1, the last chassis below it, so a request there leaves the CAN SOC, the
// 460 V window, and the user charge power in place.
TEST_F(TeslaBatteryTest, BalancingRequestReplacesTheSafetyWindow) {
  pack_->handle_incoming_can_frame(SocUi(123));
  datalayer.battery.status.override_charge_power_W = 4000;
  datalayer.battery_settings.balancing_max_pack_voltage_dV = 4100;
  datalayer.battery_settings.balancing_max_cell_voltage_mV = 4300;
  datalayer.battery_settings.balancing_max_deviation_cell_voltage_mV = 600;
  datalayer.battery_settings.balancing_float_power_W = 1500;
  datalayer.battery_settings.user_requests_balancing = true;
  pack_->update_values();

  EXPECT_EQ(datalayer.battery.status.real_soc, 9900);
  EXPECT_EQ(datalayer.battery.info.max_design_voltage_dV, 4100);
  EXPECT_EQ(datalayer.battery.info.max_cell_voltage_mV, 4300);
  EXPECT_EQ(datalayer.battery.info.max_cell_voltage_deviation_mV, 600);
  EXPECT_EQ(datalayer.battery.info.min_design_voltage_dV, 2850);
  EXPECT_EQ(datalayer.battery.info.min_cell_voltage_mV, 2950);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 1500u);

  datalayer.battery_settings.user_requests_balancing = false;
  pack_->update_values();

  EXPECT_EQ(datalayer.battery.status.real_soc, 1230);
  ExpectNca3YLimits();
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 4000u);

  user_selected_battery_type = BatteryType::TeslaModelSX;
  user_selected_tesla_GTW_chassisType = 1;
  pack_->setup();
  pack_->handle_incoming_can_frame(SocUi(800));
  datalayer.battery.status.override_charge_power_W = 4000;
  datalayer.battery_settings.balancing_max_pack_voltage_dV = 4100;
  datalayer.battery_settings.balancing_max_cell_voltage_mV = 4300;
  datalayer.battery_settings.balancing_max_deviation_cell_voltage_mV = 600;
  datalayer.battery_settings.balancing_float_power_W = 1500;
  datalayer.battery_settings.user_requests_balancing = true;
  pack_->update_values();

  EXPECT_EQ(datalayer.battery.status.real_soc, 8000);
  ExpectSxLimits();
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 4000u);
}

// The detail page prints battery_manufactureDate, which update_values() only sets from a UDS reply: give it a pointer
static std::string DetailPage(TeslaBattery& pack) {
  static char manufacture_date[] = "";
  datalayer_extended.tesla.battery_manufactureDate = manufacture_date;
  return pack.get_status_renderer().get_status_html().str();
}

// The block "Calculated values" at the top of the detail page: the rows between its header and the header of the raw
// rows (empty when the page has no such block)
static std::string CalculatedValues(const std::string& page) {
  const std::string start = "<h3>Calculated values</h3>";
  const size_t end = page.find("<h3>Raw values</h3>");
  if (page.compare(0, start.size(), start) != 0 || end == std::string::npos) {
    return std::string();
  }
  return page.substr(start.size(), end - start.size());
}

// 0x3B2 mux 0 is the pack CAC (0.1 Ah): each frame fits only one of the 2022 and 2024.8.9+ layouts. Other mux pages are
// ignored.
TEST_F(TeslaBatteryTest, CacFrameIsDecodedInTheLayoutThatFits) {
  const struct {
    uint8_t bytes[8];
    uint8_t layout;
    uint16_t other[3];  // what the same frame gives in the other layout: avg, min, max
  } frames[] = {{{0x00, 0x72, 0x51, 0x2D, 0x0A, 0xDC, 0x05, 0x33}, 1, {4466, 2605, 4189}},
                {{0x00, 0xC8, 0x05, 0xAA, 0x45, 0xC1, 0x5D, 0x66}, 2, {5920, 5440, 7617}}};
  for (const auto& f : frames) {
    memset(&datalayer_extended.tesla, 0, sizeof(datalayer_extended.tesla));  // a pack on newer firmware is a fresh one
    CAN_frame frame = Frame(0x3B2);
    memcpy(frame.data.u8, f.bytes, 8);
    pack_->handle_incoming_can_frame(frame);

    EXPECT_TRUE(datalayer_extended.tesla.cac_valid);
    EXPECT_EQ(datalayer_extended.tesla.cac_layout, f.layout);
    EXPECT_EQ(datalayer_extended.tesla.cac_avg_x10, 1480);
    EXPECT_EQ(datalayer_extended.tesla.cac_min_x10, 1450);
    EXPECT_EQ(datalayer_extended.tesla.cac_max_x10, 1500);
    EXPECT_EQ(datalayer_extended.tesla.cac_min_brick_id, 11);
    EXPECT_EQ(datalayer_extended.tesla.cac_max_brick_id, 52);
    // The detail page has the raw values of both layouts, brick IDs only where the value is
    const int fit = f.layout - 1, other = 2 - f.layout;
    EXPECT_EQ(datalayer_extended.tesla.cac_raw_avg_x10[fit], 1480);
    EXPECT_EQ(datalayer_extended.tesla.cac_raw_min_x10[fit], 1450);
    EXPECT_EQ(datalayer_extended.tesla.cac_raw_max_x10[fit], 1500);
    EXPECT_EQ(datalayer_extended.tesla.cac_raw_min_brick_id[fit], 11);
    EXPECT_EQ(datalayer_extended.tesla.cac_raw_max_brick_id[fit], 52);
    EXPECT_EQ(datalayer_extended.tesla.cac_raw_avg_x10[other], f.other[0]);
    EXPECT_EQ(datalayer_extended.tesla.cac_raw_min_x10[other], f.other[1]);
    EXPECT_EQ(datalayer_extended.tesla.cac_raw_max_x10[other], f.other[2]);
    const std::string page = DetailPage(*pack_);
    const std::string fit_layout = f.layout == 1 ? "A" : "B";
    EXPECT_NE(page.find("<h4>CAC Average (0x3B2 layout " + fit_layout +
                        "): 148.0 Ah</h4>"
                        "<h4>CAC Min (0x3B2 layout " +
                        fit_layout +
                        "): 145.0 Ah (brick 11)</h4>"
                        "<h4>CAC Max (0x3B2 layout " +
                        fit_layout + "): 150.0 Ah (brick 52)</h4>"),
              std::string::npos);
    // The calculated values have the imbalance (5.0 Ah, 3 % of the average) right below the CAC row, the raw rows not
    EXPECT_NE(CalculatedValues(page).find(
                  "<h4>CAC: 145.0 Ah (brick 11) - 150.0 Ah (brick 52)</h4><h4>CAC Imbalance: 5.0 Ah (3%)</h4>"),
              std::string::npos);
    EXPECT_EQ(page.find("CAC Imbalance", page.find("<h3>Raw values</h3>")), std::string::npos);
  }

  memset(&datalayer_extended.tesla, 0, sizeof(datalayer_extended.tesla));
  CAN_frame other_page = Frame(0x3B2);
  other_page.data.u8[0] = 27;
  pack_->handle_incoming_can_frame(other_page);
  EXPECT_FALSE(datalayer_extended.tesla.cac_valid);
  EXPECT_EQ(datalayer_extended.tesla.cac_raw_avg_x10[0], 0);
}

// ---- Detail page rows and the SOH estimate ----

// Detail page CAC rows are raw: N/A until a frame was seen and for all ones (819.1 Ah), but implausible values (min >
// max, 3.4 Ah) are shown as received and do not reach the calculated values. Layout B needs mux bit 6 = 0 (7 bit mux).
TEST_F(TeslaBatteryTest, DetailPageCacRowsAreRawAndNAWhenNotSeen) {
  memset(&datalayer_extended.tesla, 0, sizeof(datalayer_extended.tesla));
  auto page = [&]() {
    return DetailPage(*pack_);
  };
  auto cac_frame = [](const std::array<uint8_t, 8>& bytes) {
    CAN_frame f = Frame(0x3B2);
    memcpy(f.data.u8, bytes.data(), 8);
    return f;
  };
  for (const char* layout : {"A", "B"}) {
    for (const char* what : {"Average", "Min", "Max"}) {
      EXPECT_NE(page().find(std::string("<h4>CAC ") + what + " (0x3B2 layout " + layout + "): N/A</h4>"),
                std::string::npos);
    }
  }
  EXPECT_EQ(page().find("not received yet"), std::string::npos);

  // All ones in both layouts (mux 0, other bits set)
  CAN_frame frame = Frame(0x3B2);
  memset(frame.data.u8, 0xFF, 8);
  frame.data.u8[0] = 0x00;
  pack_->handle_incoming_can_frame(frame);
  EXPECT_EQ(datalayer_extended.tesla.cac_raw_avg_x10[1], 0x1FFF);
  EXPECT_NE(page().find("<h4>CAC Average (0x3B2 layout B): N/A</h4>"), std::string::npos);
  EXPECT_NE(page().find("<h4>CAC Max (0x3B2 layout A): N/A</h4>"), std::string::npos);
  EXPECT_FALSE(datalayer_extended.tesla.cac_valid);

  // Implausible: layout A min 3.4 Ah, avg 148.0 Ah, max 150.0 Ah. Shown raw, not valid for the calculated values
  frame = cac_frame({0x00, 0x72, 0x11, 0x01, 0x0A, 0xDC, 0x05, 0x33});
  pack_->handle_incoming_can_frame(frame);
  EXPECT_FALSE(datalayer_extended.tesla.cac_valid);
  EXPECT_NE(page().find("<h4>CAC Min (0x3B2 layout A): 3.4 Ah (brick 11)</h4>"), std::string::npos);

  // Mux 0 with bit 6 set is only layout A, layout B keeps what it had
  memset(&datalayer_extended.tesla, 0, sizeof(datalayer_extended.tesla));
  frame = cac_frame({0x40, 0x72, 0x51, 0x2D, 0x0A, 0xDC, 0x05, 0x33});
  pack_->handle_incoming_can_frame(frame);
  EXPECT_NE(datalayer_extended.tesla.cac_raw_avg_x10[0], 0);
  EXPECT_EQ(datalayer_extended.tesla.cac_raw_avg_x10[1], 0);
}

// Frame with the given payload (DLC 8)
static CAN_frame FrameWith(uint32_t id, std::initializer_list<uint8_t> bytes) {
  CAN_frame f = Frame(id);
  int i = 0;
  for (uint8_t b : bytes) {
    f.data.u8[i++] = b;
  }
  return f;
}

// 0x352 mux 0 and mux 1 pages with the nominal full pack energy and the nominal energy remaining (0 = none) in 0.02
// kWh counts
static void FeedNominalFullPackEnergy(TeslaBattery& pack, uint16_t counts_002kwh, uint16_t remaining_002kwh = 0) {
  pack.handle_incoming_can_frame(
      FrameWith(0x352, {0x00, 0x00, (uint8_t)(counts_002kwh & 0xFF), (uint8_t)(counts_002kwh >> 8),
                        (uint8_t)(remaining_002kwh & 0xFF), (uint8_t)(remaining_002kwh >> 8)}));
  pack.handle_incoming_can_frame(FrameWith(0x352, {0x01}));
}

// 0x292 beginning of life energy and 0x392 mux 1 energy when new, both 0.1 kWh in bits 40-49
static CAN_frame Frame292(uint16_t x10) {
  return FrameWith(0x292, {0, 0, 0, 0, 0, (uint8_t)(x10 & 0xFF), (uint8_t)((x10 >> 8) & 0x03)});
}
static CAN_frame Frame392Mux1(uint16_t x10) {
  return FrameWith(0x392, {0x01, 0, 0, 0, 0, (uint8_t)(x10 & 0xFF), (uint8_t)((x10 >> 8) & 0x03)});
}

static bool CalculatedContains(TeslaBattery& pack, const char* text) {
  return CalculatedValues(DetailPage(pack)).find(text) != std::string::npos;
}

static bool DetailPageContains(TeslaBattery& pack, const char* text) {
  return DetailPage(pack).find(text) != std::string::npos;
}

// 3034 counts of 0.02 kWh is 60.68 kWh. A beginning of life below 38 kWh (0x292 sends 0.1 kWh) is ignored: 99 %.
TEST_F(TeslaBatteryTest, SohEstimateIsUnknownWhenNoPlausibleBeginningOfLife) {
  pack_->update_values();  // nothing received yet: the 99 % default, estimate not known
  EXPECT_FALSE(datalayer_extended.tesla.soh_estimate_known);
  EXPECT_FALSE(datalayer.battery.status.soh_available);  // the pages say unknown, 9900 is sent as on master
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9900);

  FeedNominalFullPackEnergy(*pack_, 3034);
  pack_->handle_incoming_can_frame(Frame292(1));
  pack_->handle_incoming_can_frame(Frame292(379));
  pack_->handle_incoming_can_frame(Frame392Mux1(379));
  pack_->update_values();

  EXPECT_EQ(datalayer_extended.tesla.battery_beginning_of_life, 0);
  EXPECT_TRUE(CalculatedContains(*pack_, "Calculated SOH: unknown (99% passed to inverter)"));
  EXPECT_FALSE(datalayer_extended.tesla.soh_estimate_known);
  EXPECT_FALSE(datalayer.battery.status.soh_available);  // the pages say unknown, 9900 is sent as on master
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9900);
  // The calculated values have no capacity when new: N/A, not the GTW setting. The raw rows show what each frame sent,
  // even an implausible value
  EXPECT_TRUE(CalculatedContains(*pack_, "<h4>Total capacity when new: N/A</h4>"));
  EXPECT_TRUE(DetailPageContains(*pack_,
                                 "<h4>Total Capacity When New (0x392 mux 1): 37.9 kWh</h4>"
                                 "<h4>Total Capacity When New (0x292): 37.9 kWh</h4>"));
}

// The detail page shows N/A for a capacity when new that was not received yet or is 1023
TEST_F(TeslaBatteryTest, DetailPageCapacityWhenNewIsNAUntilReceived) {
  pack_->update_values();
  EXPECT_TRUE(DetailPageContains(*pack_,
                                 "<h4>Total Capacity When New (0x392 mux 1): N/A</h4>"
                                 "<h4>Total Capacity When New (0x292): N/A</h4>"));
  pack_->handle_incoming_can_frame(Frame292(1023));
  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  pack_->update_values();
  EXPECT_TRUE(DetailPageContains(*pack_,
                                 "<h4>Total Capacity When New (0x392 mux 1): 82.1 kWh</h4>"
                                 "<h4>Total Capacity When New (0x292): N/A</h4>"));
}

// ---- SOC, the SOC unavailable event and the hold ----

// 1023 is not available in the 0x292 SOC fields. The pack SOC is the UI SOC, the last SOC is held while it is not
// available (SOC min is not used, no jump from 27.1 to 30.0 %).
// The calculated values do not show the brick SOC when max is not available or min is above max. The detail page shows the
// live raw values: N/A for 1023 and until the frame is received, an implausible value as it is.
TEST_F(TeslaBatteryTest, SocFieldsIgnoreNotAvailableValues) {
  pack_->update_values();  // nothing received yet
  EXPECT_TRUE(DetailPageContains(*pack_, "<h4>Battery SOC UI: N/A</h4>"));
  EXPECT_TRUE(DetailPageContains(*pack_,
                                 "<h4>Brick SOC Ave (0x292): N/A</h4><h4>Brick SOC Max (0x292): N/A</h4>"
                                 "<h4>Brick SOC Min (0x292): N/A</h4>"));

  pack_->handle_incoming_can_frame(SocFields(300, 271, 306, 303));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 2710);
  EXPECT_EQ(datalayer_extended.tesla.battery_soc_max, 306u);
  EXPECT_TRUE(DetailPageContains(*pack_, "<h4>Battery SOC UI: 27.1%</h4>"));
  EXPECT_TRUE(DetailPageContains(*pack_,
                                 "<h4>Brick SOC Ave (0x292): 30.3%</h4><h4>Brick SOC Max (0x292): 30.6%</h4>"
                                 "<h4>Brick SOC Min (0x292): 30.0%</h4>"));
  const auto cell_rows = [&]() {
    return CalculatedValues(DetailPage(*pack_));
  };
  EXPECT_NE(cell_rows().find("<h4>Brick SOC: 30.0% - 30.6% (Ave 30.3%)</h4><h4>Brick SOC Imbalance: 0.6%</h4>"),
            std::string::npos);

  for (int second = 0; second < 5; second++) {  // a 5 s burst
    pack_->handle_incoming_can_frame(SocFields(300, 1023, 306, 1023));
    pack_->update_values();
    EXPECT_EQ(datalayer.battery.status.real_soc, 2710);                       // held
    EXPECT_TRUE(DetailPageContains(*pack_, "<h4>Battery SOC UI: N/A</h4>"));  // live on the detail page
    EXPECT_TRUE(DetailPageContains(*pack_, "<h4>Brick SOC Ave (0x292): N/A</h4>"));
  }
  EXPECT_NE(cell_rows().find("<h4>Brick SOC: 30.0% - 30.6%</h4><h4>Brick SOC Imbalance: 0.6%</h4>"), std::string::npos);

  pack_->handle_incoming_can_frame(SocFields(1023, 1023, 1023, 1023));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 2710);
  EXPECT_EQ(datalayer_extended.tesla.battery_soc_min, 1023u);  // raw
  EXPECT_EQ(datalayer_extended.tesla.battery_soc_max, 1023u);
  EXPECT_TRUE(DetailPageContains(*pack_, "<h4>Brick SOC Max (0x292): N/A</h4>"));
  EXPECT_TRUE(cell_rows().find("Brick SOC") == std::string::npos);

  pack_->handle_incoming_can_frame(SocFields(310, 281, 306, 303));  // min above max
  pack_->update_values();
  EXPECT_EQ(datalayer_extended.tesla.battery_soc_max, 306u);  // raw, only the calculated values ignore it
  EXPECT_TRUE(DetailPageContains(*pack_, "<h4>Brick SOC Max (0x292): 30.6%</h4><h4>Brick SOC Min (0x292): 31.0%</h4>"));
  EXPECT_TRUE(cell_rows().find("Brick SOC") == std::string::npos);
  EXPECT_EQ(datalayer.battery.status.real_soc, 2810);
}

// Before a valid UI SOC was ever seen SOC min is the initial SOC (0 would zero the discharge limit), a valid UI SOC
// replaces it for good.
TEST_F(TeslaBatteryTest, SocMinIsOnlyTheInitialSocBeforeAValidUiSoc) {
  pack_->handle_incoming_can_frame(SocFields(300, 1023, 306, 303));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 3000);

  pack_->handle_incoming_can_frame(SocFields(300, 271, 306, 303));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 2710);

  pack_->handle_incoming_can_frame(SocFields(300, 1023, 306, 303));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 2710);
}

// 30 s without a valid UI SOC raise EVENT_SOC_UNAVAILABLE (a WARNING), the SOC is still the last one. A valid UI SOC
// clears it.
TEST_F(TeslaBatteryTest, SocUnavailableEventAfter30SecondsAndClearedByAValidSoc) {
  init_events();  // Event levels are only assigned here; ctest runs each test in its own process
  clear_event(EVENT_SOC_UNAVAILABLE);
  pack_->handle_incoming_can_frame(SocFields(300, 271, 306, 303));
  pack_->update_values();

  FeedSeconds(29, SocFields(300, 1023, 306, 303));
  EXPECT_NE(get_event_pointer(EVENT_SOC_UNAVAILABLE)->state, EVENT_STATE_ACTIVE);  // 29 s

  pack_->handle_incoming_can_frame(SocFields(300, 1023, 306, 303));
  pack_->update_values();
  EXPECT_EQ(get_event_pointer(EVENT_SOC_UNAVAILABLE)->state, EVENT_STATE_ACTIVE);  // 30 s
  EXPECT_EQ(get_event_pointer(EVENT_SOC_UNAVAILABLE)->data, 30);
  EXPECT_EQ(get_event_pointer(EVENT_SOC_UNAVAILABLE)->level, EVENT_LEVEL_WARNING);
  EXPECT_EQ(datalayer.battery.status.real_soc, 2710);

  pack_->handle_incoming_can_frame(SocFields(300, 271, 306, 303));
  pack_->update_values();
  EXPECT_EQ(get_event_pointer(EVENT_SOC_UNAVAILABLE)->state, EVENT_STATE_INACTIVE);
}

// The held SOC is stale after 30 minutes without a valid UI SOC: it is cleared (real SOC 0, remaining 0, safety then
// stops the discharge), the warning event stays, and a valid UI SOC brings it back. The update runs once a second.
TEST_F(TeslaBatteryTest, HeldSocIsClearedAfter30Minutes) {
  init_events();
  clear_event(EVENT_SOC_UNAVAILABLE);
  pack_->handle_incoming_can_frame(SocFields(300, 271, 306, 303));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 2710);
  EXPECT_GT(datalayer.battery.status.remaining_capacity_Wh, 0u);

  FeedSeconds(1799, SocFields(300, 1023, 306, 303));
  EXPECT_EQ(datalayer.battery.status.real_soc, 2710);  // 29 min 59 s: still held
  EXPECT_EQ(get_event_pointer(EVENT_SOC_UNAVAILABLE)->state, EVENT_STATE_ACTIVE);

  pack_->handle_incoming_can_frame(SocFields(300, 1023, 306, 303));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 0);  // 30 min: cleared
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 0u);
  EXPECT_EQ(get_event_pointer(EVENT_SOC_UNAVAILABLE)->state, EVENT_STATE_ACTIVE);
  // The brick SOC min does not bring a SOC back, the detail page stays raw
  EXPECT_TRUE(DetailPageContains(*pack_, "<h4>Battery SOC UI: N/A</h4>"));

  pack_->handle_incoming_can_frame(SocFields(300, 1023, 306, 303));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 0);

  pack_->handle_incoming_can_frame(SocFields(300, 275, 306, 303));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 2750);
  EXPECT_GT(datalayer.battery.status.remaining_capacity_Wh, 0u);
  EXPECT_EQ(get_event_pointer(EVENT_SOC_UNAVAILABLE)->state, EVENT_STATE_INACTIVE);
}

// The initial SOC from the brick min (no valid UI SOC seen yet) is live, so it does not age: it is not cleared while the
// pack keeps sending it, the warning event stays. When it stops too, the last SOC is held for 30 minutes.
TEST_F(TeslaBatteryTest, InitialSocFromTheBrickMinIsNotClearedWhileItIsSent) {
  init_events();
  clear_event(EVENT_SOC_UNAVAILABLE);
  FeedSeconds(1801, SocFields(300, 1023, 306, 303));
  EXPECT_EQ(datalayer.battery.status.real_soc, 3000);
  EXPECT_EQ(get_event_pointer(EVENT_SOC_UNAVAILABLE)->state, EVENT_STATE_ACTIVE);

  FeedSeconds(1799, SocFields(1023, 1023, 306, 303));
  EXPECT_EQ(datalayer.battery.status.real_soc, 3000);  // 29 min 59 s: still held
  pack_->handle_incoming_can_frame(SocFields(1023, 1023, 306, 303));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.real_soc, 0);  // 30 min: cleared
}

// The plausible energy window is 38.0 to 150.0 kWh: 38.0 / 150.0 = 25.3 %, so a garbage value cannot give an SOH below
// the 25 % ERROR limit.
TEST_F(TeslaBatteryTest, PlausibleEnergyWindowIs38To150Kwh) {
  EXPECT_FALSE(TeslaBattery::energy_x10_plausible(379));
  EXPECT_TRUE(TeslaBattery::energy_x10_plausible(380));
  // The lowest SOH the window allows (pptt) is above the EVENT_SOH_LOW limit
  EXPECT_GT(TeslaBattery::EnergyMin_x10 * 10000 / TeslaBattery::EnergyMax_x10, 2500);
  EXPECT_TRUE(TeslaBattery::energy_x10_plausible(1500));
  EXPECT_FALSE(TeslaBattery::energy_x10_plausible(1501));
  EXPECT_FALSE(TeslaBattery::energy_x10_plausible_10bit(1023));
}

// ---- 0x352 / 0x292 / 0x392 energy frames and the SOH estimate ----

// A plausible 0x292 value is the reference on legacy firmware (380 is the lower limit, 1023 is not available).
TEST_F(TeslaBatteryTest, SohEstimateUses0x292OnLegacyFirmware) {
  FeedNominalFullPackEnergy(*pack_, 3034);
  pack_->handle_incoming_can_frame(Frame292(1000));  // 100.0 kWh
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 6070);
  EXPECT_TRUE(datalayer_extended.tesla.soh_estimate_known);
  EXPECT_TRUE(datalayer.battery.status.soh_available);
  EXPECT_TRUE(CalculatedContains(*pack_, "kWh / 100.0 kWh)"));
  EXPECT_TRUE(CalculatedContains(
      *pack_, "<h4>Total capacity when new: 100.0 kWh</h4><h4>Current total capacity: 60.7 kWh</h4>"));
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 60700u);
  // The raw rows have the 0x292 value, no source
  EXPECT_TRUE(DetailPageContains(*pack_, "<h4>Total Capacity When New (0x292): 100.0 kWh</h4>"));
  EXPECT_FALSE(DetailPageContains(*pack_, "source"));

  pack_->handle_incoming_can_frame(Frame292(380));
  pack_->update_values();
  EXPECT_EQ(datalayer_extended.tesla.battery_beginning_of_life, 380);
  pack_->handle_incoming_can_frame(Frame292(1023));
  pack_->update_values();
  EXPECT_EQ(datalayer_extended.tesla.battery_beginning_of_life, 380);
  pack_->handle_incoming_can_frame(Frame392Mux1(1023));  // not available in the 0x392 field too
  pack_->update_values();
  EXPECT_EQ(datalayer_extended.tesla.battery_beginning_of_life, 380);
  // the detail page shows what was received: 1023 is N/A
  EXPECT_TRUE(DetailPageContains(*pack_,
                                 "<h4>Total Capacity When New (0x392 mux 1): N/A</h4>"
                                 "<h4>Total Capacity When New (0x292): N/A</h4>"));
}

// 0x392 mux 1 (new firmware) wins over 0x292 whatever the arrival order, and a later 0x292 does not overwrite it
TEST_F(TeslaBatteryTest, Reference0x392BeatsLegacy0x292InBothArrivalOrders) {
  FeedNominalFullPackEnergy(*pack_, 3034);
  pack_->handle_incoming_can_frame(Frame292(1000));
  pack_->handle_incoming_can_frame(Frame392Mux1(900));
  pack_->handle_incoming_can_frame(Frame292(1000));
  pack_->update_values();
  EXPECT_EQ(datalayer_extended.tesla.battery_beginning_of_life, 900);
  EXPECT_TRUE(CalculatedContains(*pack_, "kWh / 90.0 kWh)"));
  // the detail page shows both frames
  EXPECT_TRUE(DetailPageContains(*pack_,
                                 "<h4>Total Capacity When New (0x392 mux 1): 90.0 kWh</h4>"
                                 "<h4>Total Capacity When New (0x292): 100.0 kWh</h4>"));

  // Same with 0x392 first, on a fresh pack
  delete pack_;
  memset(&datalayer_extended.tesla, 0, sizeof(datalayer_extended.tesla));
  pack_ = new TeslaBattery();
  pack_->setup();
  FeedNominalFullPackEnergy(*pack_, 3034);
  pack_->handle_incoming_can_frame(Frame392Mux1(900));
  pack_->handle_incoming_can_frame(Frame292(1000));
  pack_->update_values();
  EXPECT_EQ(datalayer_extended.tesla.battery_beginning_of_life, 900);
}

// Real frame from a 2021 pack: 01 11 A4 67 10 35 03 00 -> 0x335 = 821 = 82.1 kWh
TEST_F(TeslaBatteryTest, SohEstimateUsesPackEnergyWhenNewFromPackConfigFrame) {
  FeedNominalFullPackEnergy(*pack_, 3034);
  pack_->handle_incoming_can_frame(Frame292(1));  // bogus 0.1 kWh, as seen on the same pack
  pack_->handle_incoming_can_frame(FrameWith(0x392, {0x01, 0x11, 0xA4, 0x67, 0x10, 0x35, 0x03, 0x00}));
  pack_->update_values();

  EXPECT_EQ(datalayer_extended.tesla.battery_beginning_of_life, 821);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 7393);
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 60700u);
  EXPECT_TRUE(CalculatedContains(*pack_, "<h4>Total capacity when new: 82.1 kWh</h4>"));
  EXPECT_TRUE(DetailPageContains(*pack_,
                                 "<h4>Total Capacity When New (0x392 mux 1): 82.1 kWh</h4>"
                                 "<h4>Total Capacity When New (0x292): 0.1 kWh</h4>"));
}

// The calculated values show N/A until the 0x332 mux 0 thermistor min/max (20.0, 23.5 degC) is received.
TEST_F(TeslaBatteryTest, TemperatureSeenAfterThermistorFrame) {
  pack_->update_values();
  EXPECT_FALSE(datalayer_extended.tesla.temperature_seen);
  EXPECT_TRUE(CalculatedContains(*pack_, "<h4>Temperature min/max: N/A</h4>"));

  pack_->handle_incoming_can_frame(FrameWith(0x332, {0x04, 0x03, 0x7F, 0x78, 0x7B, 0x00}));
  pack_->update_values();

  EXPECT_TRUE(datalayer_extended.tesla.temperature_seen);
  EXPECT_EQ(datalayer.battery.status.temperature_min_dC, 200);
  EXPECT_EQ(datalayer.battery.status.temperature_max_dC, 235);
  EXPECT_TRUE(CalculatedContains(*pack_, "<h4>Temperature min/max: 20.0 &deg;C / 23.5 &deg;C</h4>"));
}

// Pre-2021 0x352 has no mux: 11 bit fields in 0.1 kWh at bit 0, 11, 22, 33 and 44, buffer at bit 55 (8 bits), fully
// charged at bit 63. The driver takes a frame as no mux format when the two low bits of byte 0 are 2 or 3 and no mux 0
// or 1 frame was seen. The frame is a real one from a 72.1 kWh pack at 27.1 % (ScanMyTesla: full 72.1, remaining 19.6,
// buffer 6.0), with byte 0 0xD2 (72.2 kWh) as 0xD1 has the mux bits 01. The values go to the web page (the nominal
// energy remaining also to the remaining capacity, see the tests below).
TEST_F(TeslaBatteryTest, NoMuxEnergyStatusReachesTheExtendedData) {
  pack_->handle_incoming_can_frame(FrameWith(0x352, {0xD2, 0x22, 0x46, 0x30, 0x82, 0x01, 0x00, 0x9E}));
  pack_->update_values();
  EXPECT_FALSE(datalayer_extended.tesla.BMS352_mux);
  EXPECT_EQ(datalayer_extended.tesla.battery_nominal_full_pack_energy, 722);
  EXPECT_EQ(datalayer_extended.tesla.battery_nominal_energy_remaining, 196);
  EXPECT_EQ(datalayer_extended.tesla.battery_ideal_energy_remaining, 193);
  EXPECT_EQ(datalayer_extended.tesla.battery_energy_to_charge_complete, 0);
  EXPECT_EQ(datalayer_extended.tesla.battery_energy_buffer, 60);
  EXPECT_TRUE(datalayer_extended.tesla.battery_fully_charged);  // bit 63 is set in byte 7 (0x9E)

  // Bit 63 clear (byte 7 0x1E, as the real frame)
  pack_->handle_incoming_can_frame(FrameWith(0x352, {0xD2, 0x22, 0x46, 0x30, 0x82, 0x01, 0x00, 0x1E}));
  pack_->update_values();
  EXPECT_FALSE(datalayer_extended.tesla.battery_fully_charged);

  // All bits set: every field at its limit
  pack_->handle_incoming_can_frame(FrameWith(0x352, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}));
  pack_->update_values();
  EXPECT_EQ(datalayer_extended.tesla.battery_nominal_full_pack_energy, 2047);
  EXPECT_EQ(datalayer_extended.tesla.battery_energy_to_charge_complete, 2047);
  EXPECT_EQ(datalayer_extended.tesla.battery_energy_buffer, 255);
  EXPECT_TRUE(datalayer_extended.tesla.battery_fully_charged);
}

// 0x352 mux 1: the fully charged flag is bit 15, bit 7 of byte 1. Bit 8, bit 0 of byte 1, is not the flag.
TEST_F(TeslaBatteryTest, FullyChargedIsBit15OfTheMux1Frame) {
  pack_->handle_incoming_can_frame(FrameWith(0x352, {0x01, 0x80, 0x12, 0x01, 0x16, 0x0A, 0x00, 0x00}));
  pack_->update_values();
  EXPECT_TRUE(datalayer_extended.tesla.battery_fully_charged);

  pack_->handle_incoming_can_frame(FrameWith(0x352, {0x01, 0x01, 0x12, 0x01, 0x16, 0x0A, 0x00, 0x00}));
  pack_->update_values();
  EXPECT_FALSE(datalayer_extended.tesla.battery_fully_charged);
}

// Up to 101 % is shown as 100 %. More than that is not credible (wrong reference or a BMS estimate in motion): Unknown.
TEST_F(TeslaBatteryTest, SohEstimateAbove100PercentIsClampedUpTo101ThenUnknown) {
  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  FeedNominalFullPackEnergy(*pack_, 4140);  // 82.8 kWh against 82.1 kWh = 100.85 %
  pack_->update_values();
  EXPECT_TRUE(datalayer_extended.tesla.soh_estimate_known);
  EXPECT_TRUE(datalayer.battery.status.soh_available);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 10000);

  FeedNominalFullPackEnergy(*pack_, 4500);  // 90 kWh against 82.1 kWh
  pack_->update_values();
  EXPECT_FALSE(datalayer_extended.tesla.soh_estimate_known);
  EXPECT_FALSE(datalayer.battery.status.soh_available);  // the pages say unknown, 9900 is sent as on master
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9900);
}

// Real frame of an LFP pack from 2022: 0x492 [7] 95 03 ff 2f 28 00 00 = 91.7 %, with 61.0 kWh now and 60.5 kWh when new
TEST_F(TeslaBatteryTest, SohOfTheBmsWinsOverTheEstimate) {
  auto feed = [this](uint16_t soh_x10, uint8_t dlc) {
    CAN_frame frame = FrameWith(0x492, {(uint8_t)soh_x10, (uint8_t)(soh_x10 >> 8), 0xFF, 0x2F, 0x28, 0x00, 0x00, 0x00});
    frame.DLC = dlc;
    pack_->handle_incoming_can_frame(frame);
    pack_->update_values();
  };
  FeedNominalFullPackEnergy(*pack_, 3050, 1000);  // 61.0 kWh full, 20.0 kWh remaining
  pack_->handle_incoming_can_frame(Frame292(605));
  feed(917, 8);  // Not this frame
  for (uint16_t not_available : {0, 299, 1011, 1023}) {
    feed(not_available, 7);
    EXPECT_EQ(datalayer.battery.status.soh_pptt, 10000) << not_available;  // The estimate, 100.8 %
    EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 61000u);
  }

  for (uint16_t raw : {917, 1023}) {  // The last value stays
    feed(raw, 7);
    EXPECT_EQ(datalayer.battery.status.soh_pptt, 9170) << raw;
  }
  // Remaining / total must stay the SOC of the BMS: 20.0 / 61.0 kWh
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 55478u);  // 60.5 kWh x 91.7 %
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 18189u);
  EXPECT_TRUE(CalculatedContains(*pack_, "<h4>SOH: 91.7% (from the BMS)</h4>"));
  EXPECT_TRUE(CalculatedContains(*pack_, "<h4>Current total capacity: 55.5 kWh (when new x SOH)</h4>"));
}

// A nominal full energy outside 38.0 to 150.0 kWh (a garbage frame) is not an energy: the SOH is unknown (99 % to the
// inverter), not a tiny valid SOH.
TEST_F(TeslaBatteryTest, SohEstimateIsUnknownForAnImplausibleNominalFullEnergy) {
  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  struct Step {
    uint16_t counts_002kwh;
    bool known;
    uint16_t soh_pptt;
  };
  const Step steps[] = {{100, false, 9900},   // 2.0 kWh would be 2.4 % of 82.1 kWh
                        {1895, false, 9900},  // 37.9 kWh
                        {1900, true, 4628}};  // 38.0 kWh is the lowest accepted energy, 38.0 / 82.1
  for (const Step& step : steps) {
    FeedNominalFullPackEnergy(*pack_, step.counts_002kwh);
    pack_->update_values();
    EXPECT_EQ(datalayer_extended.tesla.soh_estimate_known, step.known) << step.counts_002kwh;
    EXPECT_EQ(datalayer.battery.status.soh_available, step.known) << step.counts_002kwh;
    EXPECT_EQ(datalayer.battery.status.soh_pptt, step.soh_pptt) << step.counts_002kwh;
  }

  DATALAYER_BATTERY_STATUS_TYPE status = {};
  EXPECT_FALSE(TeslaBattery::apply_soh_estimate(status, 1501, 1500));  // 150.1 kWh, 100.07 % would be credible
  EXPECT_FALSE(status.soh_available);
  EXPECT_EQ(status.soh_pptt, 9900);
  EXPECT_FALSE(TeslaBattery::apply_soh_estimate(status, 65916, 8210));  // does not wrap to 38.0 kWh as a 16 bit value
  EXPECT_FALSE(status.soh_available);
  EXPECT_EQ(status.soh_pptt, 9900);
}

// A lone mux 0 frame does not make 0x352 muxed (pre-2021 packs: bits 0-1 are energy bits): the 0.1 kWh scale is used.
TEST_F(TeslaBatteryTest, Nominal352ScaleNeedsBothMuxPagesBeforeUsingTheFineScale) {
  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  pack_->handle_incoming_can_frame(FrameWith(0x352, {0xF3, 0x02}));  // 0x2F3 = 755 -> 75.5 kWh, low bits read as mux 3
  pack_->update_values();
  EXPECT_TRUE(datalayer_extended.tesla.soh_estimate_known);
  EXPECT_TRUE(datalayer.battery.status.soh_available);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9196);  // 75.5 / 82.1
}

// ---- Capacity and remaining capacity ----

// Total is the nominal full energy (3053 counts of 0.02 kWh = 61.1 kWh) when plausible, else the capacity when new (0x392
// mux 1 or legacy 0x292), else the GTW setting. Remaining is SOC x nominal full energy when plausible, else SOC x total.
TEST_F(TeslaBatteryTest, CapacityFollowsTheReferenceAndTheNominalFullEnergy) {
  user_selected_tesla_GTW_packEnergy = 1;
  pack_->setup();
  FeedNominalFullPackEnergy(*pack_, 3053);
  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  pack_->handle_incoming_can_frame(SocUi(800));
  pack_->update_values();

  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 61100u);
  EXPECT_EQ(datalayer.battery.status.real_soc, 8000);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 48880u);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 7442);  // 61.1 / 82.1
  EXPECT_TRUE(datalayer_extended.tesla.soh_estimate_known);
  EXPECT_TRUE(datalayer.battery.status.soh_available);

  // A new pack without a plausible reference or nominal energy
  delete pack_;
  pack_ = new TeslaBattery();
  pack_->setup();
  pack_->handle_incoming_can_frame(SocUi(800));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 74000u);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 59200u);

  FeedNominalFullPackEnergy(*pack_, 3053);
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 61100u);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 48880u);

  // The last plausible energy is held for 30 s, then it is unknown (see NominalFullEnergyIsHeldDuringABurst...)
  FeedNominalFullPackEnergy(*pack_, 1000);  // 20 kWh, below 38 kWh
  for (int second = 1; second < 30; second++) {
    pack_->update_values();
    EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 61100u) << second;
  }
  pack_->update_values();  // 30 s
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 74000u);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 59200u);

  FeedNominalFullPackEnergy(*pack_, 7600);  // 152 kWh, above 150 kWh
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 59200u);

  FeedNominalFullPackEnergy(*pack_, 65535);  // far above 150 kWh
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 59200u);

  // A reference without a nominal energy gives total and remaining; 29.9 kWh is not plausible; legacy 0x292 counts too.
  pack_->handle_incoming_can_frame(Frame392Mux1(299));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 74000u);

  pack_->handle_incoming_can_frame(Frame292(821));
  pack_->handle_incoming_can_frame(SocUi(800));  // 0x292 also carries the SOC, Frame292 sends it as 0
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 82100u);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 65680u);
}

// An aged pack (82.1 kWh when new, 74.0 kWh nominal full, 43.6 kWh remaining, 59 % SOC). The total is the current
// full energy, the same basis as the remaining energy. The SOH still uses the capacity when new (74.0 / 82.1).
// Newer S/X packs use this same update_values().
TEST_F(TeslaBatteryTest, TotalCapacityIsTheNominalFullEnergyOfAnAgedPack) {
  user_selected_tesla_GTW_packEnergy = 1;
  pack_->setup();
  FeedNominalFullPackEnergy(*pack_, 3700, 2180);
  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  pack_->handle_incoming_can_frame(SocUi(590));
  pack_->update_values();

  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 74000u);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 43600u);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9013);
  EXPECT_EQ(datalayer_extended.tesla.battery_beginning_of_life, 821);
}

// With the 5-82 % SOC window the scaled remaining energy is below the real one, and it is the scaled total x the
// scaled SOC, which is what an inverter that derives its SOC from the two energies sees.
TEST_F(TeslaBatteryTest, ScaledRemainingCapacityOfAnAgedPackIsBelowTheRealRemainingCapacity) {
  user_selected_tesla_GTW_packEnergy = 1;
  pack_->setup();
  FeedNominalFullPackEnergy(*pack_, 3700, 2180);
  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  pack_->handle_incoming_can_frame(SocUi(590));
  pack_->update_values();

  datalayer.system.info.configured_batteries = 1;
  datalayer.battery_settings.soc_scaling_active = true;
  datalayer.battery_settings.min_percentage = 500;
  datalayer.battery_settings.max_percentage = 8200;
  scale_pack_values(datalayer.battery);

  EXPECT_EQ(datalayer.battery.status.reported_soc, 7012);
  EXPECT_EQ(datalayer.battery.info.reported_total_capacity_Wh, 56980u);  // 74.0 kWh x 77 %
  EXPECT_EQ(datalayer.battery.status.reported_remaining_capacity_Wh, 39954u);
  EXPECT_LE(datalayer.battery.status.reported_remaining_capacity_Wh, datalayer.battery.status.remaining_capacity_Wh);
  EXPECT_NEAR(datalayer.battery.status.reported_remaining_capacity_Wh * 10000.0 /
                  datalayer.battery.info.reported_total_capacity_Wh,
              datalayer.battery.status.reported_soc, 1.0);
  datalayer.battery_settings.soc_scaling_active = false;
}

// The calculated values always have the two capacity rows: the capacity when new the pack reports (N/A without one, not
// the GTW setting) and the current capacity, the nominal full pack energy (held for 30 s).
TEST_F(TeslaBatteryTest, CalculatedValuesAlwaysHaveTheTwoCapacityRows) {
  memset(&datalayer_extended.tesla, 0, sizeof(datalayer_extended.tesla));
  EXPECT_TRUE(CalculatedContains(*pack_, "<h4>Total capacity when new: N/A</h4><h4>Current total capacity: N/A</h4>"));

  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  pack_->update_values();
  EXPECT_TRUE(
      CalculatedContains(*pack_, "<h4>Total capacity when new: 82.1 kWh</h4><h4>Current total capacity: N/A</h4>"));

  FeedNominalFullPackEnergy(*pack_, 3053);
  pack_->update_values();
  EXPECT_TRUE(CalculatedContains(
      *pack_, "<h4>Total capacity when new: 82.1 kWh</h4><h4>Current total capacity: 61.1 kWh</h4>"));

  // The held value is in the calculated values, the raw rows show the received one
  FeedNominalFullPackEnergy(*pack_, 65535);
  pack_->update_values();
  EXPECT_TRUE(CalculatedContains(*pack_, "<h4>Current total capacity: 61.1 kWh</h4>"));
}

// The two nominal energy remaining rows of the detail page
static std::string NominalRemainingRows(const char* no_mux, const char* mux0) {
  return std::string("<h4>Nominal Energy Remaining (0x352 no mux): ") + no_mux +
         "</h4><h4>Nominal Energy Remaining (0x352 mux 0): " + mux0 + "</h4>";
}

// Detail page, nominal energy remaining of 0x352: both variants are always listed, N/A until received and for SNA
// (all ones). The other variant stays N/A.
TEST_F(TeslaBatteryTest, DetailPageShowsNominalEnergyRemainingOfTheMuxedFormat) {
  pack_->update_values();
  EXPECT_TRUE(DetailPageContains(*pack_, NominalRemainingRows("N/A", "N/A").c_str()));

  pack_->handle_incoming_can_frame(FrameWith(0x352, {0x00, 0x80, 0xDA, 0x0B, 0x21, 0x0A, 0x16, 0x0A}));
  pack_->handle_incoming_can_frame(FrameWith(0x352, {0x01, 0x80, 0x12, 0x01, 0x16, 0x0A, 0x00, 0x00}));
  pack_->update_values();
  EXPECT_TRUE(datalayer_extended.tesla.BMS352_mux);
  EXPECT_TRUE(DetailPageContains(*pack_, NominalRemainingRows("N/A", "51.86 kWh").c_str()));  // 0x0A21 x 0.02

  pack_->handle_incoming_can_frame(FrameWith(0x352, {0x00, 0x80, 0xDA, 0x0B, 0xFF, 0xFF, 0x16, 0x0A}));
  pack_->update_values();
  EXPECT_TRUE(DetailPageContains(*pack_, "Nominal Energy Remaining (0x352 mux 0): N/A</h4>"));
}

TEST_F(TeslaBatteryTest, DetailPageShowsNominalEnergyRemainingOfThePre2021Format) {
  pack_->update_values();
  EXPECT_TRUE(DetailPageContains(*pack_, NominalRemainingRows("N/A", "N/A").c_str()));

  pack_->handle_incoming_can_frame(FrameWith(0x352, {0xD2, 0x22, 0x46, 0x30, 0x82, 0x01, 0x00, 0x1E}));
  pack_->update_values();
  EXPECT_FALSE(datalayer_extended.tesla.BMS352_mux);
  EXPECT_TRUE(DetailPageContains(*pack_, NominalRemainingRows("19.6 kWh", "N/A").c_str()));

  pack_->handle_incoming_can_frame(FrameWith(0x352, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F}));
  pack_->update_values();
  EXPECT_TRUE(DetailPageContains(*pack_, "Nominal Energy Remaining (0x352 no mux): N/A</h4>"));
}

// A genuine 0 from the pack is shown as 0, N/A is only for "not received yet" and SNA.
TEST_F(TeslaBatteryTest, DetailPageShowsAGenuineZeroAsZero) {
  pack_->handle_incoming_can_frame(FrameWith(0x352, {0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));  // no mux
  pack_->handle_incoming_can_frame(Frame292(0));
  pack_->handle_incoming_can_frame(Frame392Mux1(0));
  CAN_frame cac = Frame(0x3B2);
  memset(cac.data.u8, 0, 8);
  pack_->handle_incoming_can_frame(cac);
  pack_->update_values();
  EXPECT_TRUE(DetailPageContains(*pack_,
                                 "<h4>Nominal Energy Remaining (0x352 no mux): 0.0 kWh</h4>"
                                 "<h4>Nominal Energy Remaining (0x352 mux 0): N/A</h4>"
                                 "<h4>Total Capacity When New (0x392 mux 1): 0.0 kWh</h4>"
                                 "<h4>Total Capacity When New (0x292): 0.0 kWh</h4>"));
  EXPECT_TRUE(
      DetailPageContains(*pack_,
                         "<h4>CAC Average (0x3B2 layout A): 0.0 Ah</h4><h4>CAC Min (0x3B2 layout A): 0.0 Ah (brick "
                         "1)</h4><h4>CAC Max (0x3B2 layout A): 0.0 Ah (brick 1)</h4>"));

  pack_->handle_incoming_can_frame(FrameWith(0x352, {0x00, 0x80, 0xDA, 0x0B, 0x00, 0x00, 0x16, 0x0A}));  // mux 0
  pack_->update_values();
  EXPECT_TRUE(DetailPageContains(*pack_, "<h4>Nominal Energy Remaining (0x352 mux 0): 0.00 kWh</h4>"));
}

// Real frames of an LFP pack from 2022 with newer firmware: 0x212 has other data at the old place of the isolation
TEST_F(TeslaBatteryTest, IsolationComesFrom0x32AWhenThePackSendsIt) {
  const auto& status = datalayer.battery.status;
  pack_->handle_incoming_can_frame(FrameWith(0x212, {0x79, 0x44, 0x27, 0x00, 0x81, 0xFF, 0x77, 0x31}));
  EXPECT_EQ(status.insulation_resistance_kOhm, 40);
  CAN_frame isolation = FrameWith(0x32A, {0x04, 0xF9, 0xFF, 0x0F, 0xA7});
  pack_->handle_incoming_can_frame(isolation);  // 8 bytes: another message, not from the battery
  EXPECT_EQ(status.insulation_resistance_kOhm, 40);
  isolation.DLC = 5;
  pack_->handle_incoming_can_frame(isolation);
  pack_->handle_incoming_can_frame(FrameWith(0x212, {0x79, 0x44, 0x27, 0x00, 0x81, 0xFF, 0x77, 0x31}));
  EXPECT_EQ(status.insulation_resistance_kOhm, 9960);
  EXPECT_NE(DetailPage(*pack_).find("Isolation Resistance: 9960 kOhm<"), std::string::npos);
  isolation.data.u8[0] = 0xD2;  // 1023 = not available
  isolation.data.u8[1] = 0xFF;
  pack_->handle_incoming_can_frame(isolation);
  EXPECT_FALSE(status.insulation_resistance_available);
  EXPECT_NE(DetailPage(*pack_).find("Isolation Resistance: N/A<"), std::string::npos);
}

// Page 0 gives every cell 176.5 Ah, page 65 says that this is a model value
TEST_F(TeslaBatteryTest, TellsWhenTheCacIsNotMeasured) {
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x00, 0xE5, 0x06, 0xE5, 0x06, 0x50, 0x6E, 0x00}));
  EXPECT_TRUE(CalculatedContains(*pack_, "CAC Imbalance: 0.0 Ah (0%)"));
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x41, 0x00, 0xE5, 0x06, 0x50, 0x6E, 0xE5, 0x26}));
  EXPECT_TRUE(CalculatedContains(*pack_, " (model, the cells are not measured)</h4>"));
  EXPECT_FALSE(CalculatedContains(*pack_, "CAC Imbalance"));
}

// Frames of a pack with software of about 2022, bleeding with closed contactors (openinverter forum, 4 May 2023). Its page
// 37 is empty although it bleeds, so there is no bleed time to show
TEST_F(TeslaBatteryTest, DetailPageTellsTheBleedingOfOlderSoftwareWithoutATime) {
  datalayer_extended.tesla.cac_layout = 0;  // Can be left over from another test
  auto rows = [&] {
    pack_->update_values();
    const std::string page = DetailPage(*pack_);
    const size_t start = page.find("<h4>Bleed");
    return start == std::string::npos ? "" : page.substr(start, page.find("<h4>Isolation Resistance") - start);
  };
  EXPECT_EQ(rows(), "");  // Not heard from yet
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0xC0, 0xFE, 0xB9, 0x3F, 0x5D, 0xFF, 0x07, 0x52}));
  EXPECT_EQ(datalayer_extended.tesla.cac_layout, 1);
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x24, 0x82, 0x03, 0x21, 0x03, 0x2F, 0x1B, 0x00}));
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x25, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));
  pack_->handle_incoming_can_frame(FrameWith(0x372, {0x03, 0x01, 0x07, 0x00, 0x00, 0x04, 0x00, 0x00}));
  EXPECT_EQ(rows(), "<h4>Bleeding cells now: Yes</h4>");
  pack_->handle_incoming_can_frame(FrameWith(0x372, {0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00}));
  EXPECT_EQ(rows(), "<h4>Bleeding cells now: No</h4>");
  for (int second = 0; second < 10; second++) {
    pack_->update_values();
  }
  EXPECT_EQ(rows(), "");  // No news any more

  // Newer software tells both
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x00, 0xE5, 0x06, 0xE5, 0x06, 0x50, 0x6E, 0x00}));
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x25, 0x00, 0x00, 0x1D, 0x08, 0x80, 0x9A, 0x0C}));
  pack_->handle_incoming_can_frame(FrameWith(0x372, {0x03, 0x11, 0x0B, 0x50, 0x00, 0x00, 0x00, 0x00}));
  EXPECT_EQ(rows(), "<h4>Bleeding cells now: Yes</h4><h4>Bleed time needed: 0 h 34 min</h4>");
}

// The main values are open, the rest is behind "Show all values", the faults come after it
TEST_F(TeslaBatteryTest, DetailPageShowsTheMainValuesFirst) {
  datalayer.battery.status.balancing_time_s = 17319;
  user_selected_battery_type = BatteryType::TeslaModel3Y;
  user_selected_battery_chemistry = battery_chemistry_enum::LFP;
  user_selected_tesla_lfp_version = 1;
  user_selected_tesla_lfp_balancing_soc100 = true;
  const std::string page = DetailPage(*pack_);
  size_t at = 0;
  for (const char* text : {"Calculated values", "Bleed time needed: 4 h 48 min",
                           "Last balanced: ", "Last balance check: ", "Isolation Resistance", "12 V Supply",
                           "Positive Contactor", "<details>", "BMS State", "</details>", "Active Faults"}) {
    const size_t next = page.find(text, at);
    EXPECT_NE(next, std::string::npos) << text;
    at = next;
  }
  user_selected_tesla_lfp_balancing_soc100 = false;
}

// "Balancing at full charge": frames of an LFP pack from 2022 on 25 Dec 2026
TEST_F(TeslaBatteryTest, ReadsTheBalancingStateAndTheBleedTime) {
  const auto& status = datalayer.battery.status;
  auto update = [&](int seconds) {
    while (seconds--) {
      pack_->update_values();
    }
  };
  datalayer_extended.tesla.cac_layout = 0;  // Can be left over from another test
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x25, 0x00, 0x00, 0x1D, 0x08, 0x80, 0x9A, 0x0C}));
  pack_->handle_incoming_can_frame(FrameWith(0x372, {0x04, 0x11, 0x0B, 0x50, 0x00, 0x00, 0x00, 0x00}));
  update(1);
  EXPECT_EQ(status.balancing_time_s, -1);  // Page numbers are only known for the 2024.8.9+ layout, page 0 tells it
  EXPECT_EQ(status.balancing_status, BALANCING_STATUS_UNKNOWN);  // Another page
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x00, 0xE5, 0x06, 0xE5, 0x06, 0x50, 0x6E, 0x00}));
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x25, 0x00, 0x00, 0x1D, 0x08, 0x80, 0x9A, 0x0C}));
  pack_->handle_incoming_can_frame(FrameWith(0x372, {0x03, 0x11, 0x0B, 0x50, 0x00, 0x00, 0x00, 0x00}));
  update(10);
  EXPECT_EQ(status.balancing_time_s, 2077);
  EXPECT_EQ(status.balancing_status, BALANCING_STATUS_ACTIVE);
  update(1);  // No news
  EXPECT_EQ(status.balancing_status, BALANCING_STATUS_UNKNOWN);
  pack_->handle_incoming_can_frame(FrameWith(0x372, {0x03, 0x10, 0x07, 0x58, 0x00, 0x00, 0x00, 0x00}));
  update(1);
  EXPECT_EQ(status.balancing_status, BALANCING_STATUS_READY);
  update(110);
  EXPECT_EQ(status.balancing_time_s, -1);

  // Page 36 tells it too, when 0x372 is missing or has an unknown state
  const CAN_frame bleeding = FrameWith(0x3B2, {0x24, 0x0F, 0x00, 0x0E, 0x00, 0x98, 0x1D, 0x7D});
  pack_->handle_incoming_can_frame(bleeding);
  update(120);
  EXPECT_EQ(status.balancing_status, BALANCING_STATUS_ACTIVE);
  update(1);
  EXPECT_EQ(status.balancing_status, BALANCING_STATUS_UNKNOWN);
  pack_->handle_incoming_can_frame(bleeding);
  pack_->handle_incoming_can_frame(FrameWith(0x372, {0x03, 0x15, 0x0B, 0x50, 0x00, 0x00, 0x00, 0x00}));
  update(1);
  EXPECT_EQ(status.balancing_status, BALANCING_STATUS_ACTIVE);
  pack_->handle_incoming_can_frame(FrameWith(0x372, {0x03, 0x10, 0x07, 0x58, 0x00, 0x00, 0x00, 0x00}));
  update(1);
  EXPECT_EQ(status.balancing_status, BALANCING_STATUS_READY);
  pack_->handle_incoming_can_frame(FrameWith(0x3B2, {0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7D}));
  update(20);
  EXPECT_EQ(status.balancing_status, BALANCING_STATUS_READY);
}

// 0x333 tells the BMS its charge limit: the SOC max setting, or 100 % for "Balancing at full charge"
TEST_F(TeslaBatteryTest, BalancingAtFullChargeAllowsTheFullCharge) {
  datalayer.battery_settings.max_percentage = 8000;
  user_selected_battery_type = BatteryType::TeslaModel3Y;
  user_selected_battery_chemistry = battery_chemistry_enum::LFP;
  struct {
    bool on;
    uint16_t version, limit_x10;
  } const all[] = {{true, 1, 1000}, {true, 0, 800}, {false, 1, 800}};
  for (const auto& one : all) {
    user_selected_tesla_lfp_balancing_soc100 = one.on;
    user_selected_tesla_lfp_version = one.version;
    pack_->update_values();
    int limit_x10 = -1;
    for (uint32_t ms = 1000; ms < 2000; ms += 10) {
      clear_transmitted_frames();
      pack_->transmit_can(ms);
      for (const CAN_frame& frame : get_transmitted_frames()) {
        limit_x10 = frame.ID == 0x333 ? (frame.data.u8[2] | frame.data.u8[3] << 8) & 0x3FF : limit_x10;
      }
    }
    EXPECT_EQ(limit_x10, one.limit_x10);
  }
}

// Values and times of 23 Dec: during the self test (state 12) the highest cell read 3720 mV instead of 3608
TEST_F(TeslaBatteryTest, CellVoltagesOfTheBmsSelfTestAreIgnored) {
  auto highest_at = [&](uint32_t ms, uint16_t max_mV) {
    set_millis64(5000000 + ms);
    pack_->handle_incoming_can_frame(CellMinMax(max_mV / 2, 3568 / 2));
    const uint8_t low = (max_mV * 10) & 0xFF, high = (max_mV * 10) >> 8;
    pack_->handle_incoming_can_frame(FrameWith(0x401, {0, 0x2A, low, high, low, high, low, high}));
    pack_->update_values();
    EXPECT_EQ(datalayer.battery.status.cell_voltages_mV[0], datalayer.battery.status.cell_max_voltage_mV);
    return datalayer.battery.status.cell_max_voltage_mV;
  };
  auto state_at = [&](uint32_t ms, uint8_t state) {
    set_millis64(5000000 + ms);
    pack_->handle_incoming_can_frame(FrameWith(0x372, {0x03, state}));
  };
  EXPECT_EQ(highest_at(810, 3610), 3610);
  state_at(1000, 12);
  EXPECT_EQ(highest_at(1810, 3720), 3610);
  state_at(2000, 12);
  state_at(3000, 0);
  EXPECT_EQ(highest_at(3520, 3698), 3610);
  EXPECT_EQ(highest_at(5810, 3608), 3608);
  for (uint32_t s = 20; s < 40; s++) {  // A state that never ends must not hide a real voltage
    state_at(s * 1000, 12);
    EXPECT_EQ(highest_at(s * 1000, 3700), s <= 30 ? 3608 : 3700) << s;
  }
}

// The remaining capacity is the pack's nominal energy remaining (49.34 kWh, 2467 counts of 0.02 kWh) when plausible,
// not SOC x nominal full energy (80 % of 61.1 kWh = 48.88 kWh).
TEST_F(TeslaBatteryTest, RemainingCapacityIsTheNominalEnergyRemainingOfTheMuxedFormat) {
  user_selected_tesla_GTW_packEnergy = 1;
  pack_->setup();
  FeedNominalFullPackEnergy(*pack_, 3053, 2467);
  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  pack_->handle_incoming_can_frame(SocUi(800));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 49340u);
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 61100u);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 7442);
}

// Not plausible: not received, SNA (0xFFFF), above the nominal full energy plus 0.1 kWh (61.1 + 0.1 kWh = 3060
// counts), and 0. Each falls back to SOC x nominal full (48.88 kWh). Without a plausible nominal full energy it is
// SOC x total (74 kWh GTW setting, 59.2 kWh).
TEST_F(TeslaBatteryTest, ImplausibleNominalEnergyRemainingFallsBackToTheSocOfTheFullEnergy) {
  auto remaining_with = [&](uint16_t full_counts, uint16_t remaining_counts) {
    delete pack_;
    pack_ = new TeslaBattery();
    user_selected_tesla_GTW_packEnergy = 1;
    pack_->setup();
    FeedNominalFullPackEnergy(*pack_, full_counts, remaining_counts);
    pack_->handle_incoming_can_frame(SocUi(800));
    pack_->update_values();
    return datalayer.battery.status.remaining_capacity_Wh;
  };
  EXPECT_EQ(remaining_with(3053, 2467), 49340u);
  EXPECT_EQ(remaining_with(3053, 3060), 61100u);  // full + 0.1 kWh is plausible, but clamped to the total
  EXPECT_EQ(remaining_with(3053, 3061), 48880u);
  EXPECT_EQ(remaining_with(3053, 65535), 48880u);  // SNA
  EXPECT_EQ(remaining_with(3053, 0), 48880u);      // none
  EXPECT_EQ(remaining_with(1000, 2467), 59200u);   // no plausible nominal full energy: SOC x total
  EXPECT_EQ(remaining_with(0, 2467), 59200u);
}

// The last plausible nominal energy remaining is held for 30 s like the nominal full energy, then the fallback
TEST_F(TeslaBatteryTest, NominalEnergyRemainingIsHeldFor30SecondsThenTheFallback) {
  user_selected_tesla_GTW_packEnergy = 1;
  pack_->setup();
  FeedNominalFullPackEnergy(*pack_, 3053, 2467);
  pack_->handle_incoming_can_frame(SocUi(800));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 49340u);

  FeedNominalFullPackEnergy(*pack_, 3053, 65535);  // not available, the full energy stays
  for (int second = 1; second <= 29; second++) {
    pack_->update_values();
    EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 49340u) << second;
  }
  pack_->update_values();                                             // 30 s
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 48880u);  // SOC x nominal full

  FeedNominalFullPackEnergy(*pack_, 3053, 2467);  // back
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 49340u);

  // The nominal full energy gone for 30 s: the remaining capacity is SOC x total at once, not held a second time
  FeedNominalFullPackEnergy(*pack_, 65535, 2467);
  for (int second = 1; second <= 29; second++) {
    pack_->update_values();
    EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 49340u) << second;
  }
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 59200u);
}

// Pre-2021 0x352 (no mux), 0.1 kWh: the real frame (72.2 kWh full, 19.6 kWh remaining) at 27.1 % is 19.6 kWh, not
// SOC x full (19.566 kWh). SNA (0x7FF) and a value above 72.2 + 0.1 kWh fall back to SOC x full.
TEST_F(TeslaBatteryTest, RemainingCapacityIsTheNominalEnergyRemainingOfThePre2021Format) {
  auto remaining_with = [&](uint64_t remaining_x10) {
    delete pack_;
    pack_ = new TeslaBattery();
    pack_->setup();
    const uint64_t raw = 722 | (remaining_x10 << 11);  // bit 0: full, bit 11: remaining
    pack_->handle_incoming_can_frame(
        FrameWith(0x352, {(uint8_t)raw, (uint8_t)(raw >> 8), (uint8_t)(raw >> 16), (uint8_t)(raw >> 24)}));
    pack_->handle_incoming_can_frame(SocUi(271));
    pack_->update_values();
    EXPECT_FALSE(datalayer_extended.tesla.BMS352_mux);
    return datalayer.battery.status.remaining_capacity_Wh;
  };
  EXPECT_EQ(remaining_with(196), 19600u);
  EXPECT_EQ(remaining_with(723), 72200u);  // full + 0.1 kWh is plausible, but not above the total (0.1 kWh: 72.2)
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 72200u);
  EXPECT_EQ(remaining_with(724), 19566u);
  EXPECT_EQ(remaining_with(0x7FF), 19566u);
  EXPECT_EQ(remaining_with(0), 19566u);

  remaining_with(196);  // held for 30 s when it is not available, then SOC x full
  pack_->handle_incoming_can_frame(FrameWith(0x352, {0xD2, 0x22, 0xFF, 0xFF}));  // remaining 0x7FF
  for (int second = 1; second <= 29; second++) {
    pack_->update_values();
    EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 19600u) << second;
  }
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 19566u);
}

// The nominal full pack energy is not always available: the last plausible value is held for 30 s (SOH and remaining Wh
// stay), then it is unknown (SOH 99 %, remaining Wh from the capacity when new). A plausible value ends it at once.
TEST_F(TeslaBatteryTest, NominalFullEnergyIsHeldDuringABurstAndUnknownAfter30Seconds) {
  user_selected_tesla_GTW_packEnergy = 1;
  pack_->setup();
  FeedNominalFullPackEnergy(*pack_, 3053);  // 61.1 kWh
  pack_->handle_incoming_can_frame(Frame392Mux1(821));
  pack_->handle_incoming_can_frame(SocUi(800));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 7442);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 48880u);

  FeedNominalFullPackEnergy(*pack_, 65535);  // not available
  for (int second = 1; second <= 29; second++) {
    pack_->update_values();
    EXPECT_EQ(datalayer.battery.status.soh_pptt, 7442) << second;
    EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 48880u) << second;
    EXPECT_TRUE(datalayer_extended.tesla.soh_estimate_known) << second;
    EXPECT_EQ(datalayer_extended.tesla.nominal_full_held_x10, 611) << second;  // the calculated value is held
  }
  EXPECT_EQ(datalayer_extended.tesla.battery_nominal_full_pack_energy_m0, 65535);  // the detail page is not
  pack_->update_values();                                                          // 30 s
  EXPECT_EQ(datalayer_extended.tesla.nominal_full_held_x10, 0);
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 9900);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 65680u);  // 80 % of 82.1 kWh
  EXPECT_FALSE(datalayer_extended.tesla.soh_estimate_known);
  EXPECT_FALSE(datalayer.battery.status.soh_available);

  FeedNominalFullPackEnergy(*pack_, 3053);  // back
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.soh_pptt, 7442);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 48880u);

  // A shorter burst does not add up: the counter restarts with every plausible value
  for (int burst = 0; burst < 3; burst++) {
    FeedNominalFullPackEnergy(*pack_, 65535);
    for (int second = 0; second < 20; second++) {
      pack_->update_values();
    }
    FeedNominalFullPackEnergy(*pack_, 3053);
    pack_->update_values();
    EXPECT_EQ(datalayer.battery.status.soh_pptt, 7442);
  }
}

// String tables are indexed by raw CAN values; past the end must read "UNKNOWN", not off the table.
TEST_F(TeslaBatteryTest, HtmlStringLookupsStayInsideTheTable) {
  EXPECT_STREQ(getContactorText(5), "CLOSED");
  EXPECT_STREQ(getContactorText(13), "UNKNOWN");
  EXPECT_STREQ(getContactorText(-1), "UNKNOWN");
  EXPECT_STREQ(getContactorState(7), "WELDED");
  EXPECT_STREQ(getContactorState(12), "UNKNOWN");

  DATALAYER_INFO_TESLA& t = datalayer_extended.tesla;
  memset(&t, 0, sizeof(t));
  t.BMS_state = 0x0F;  // 4-bit field, table has 10
  EXPECT_NE(DetailPage(*pack_).find("<h4>BMS State: UNKNOWN</h4>"), std::string::npos);
  memset(&t, 0, sizeof(t));
}

// 0x132 pack current SNA is 0x8000. Before any valid current, current_dA stays 0 instead of -3276.8 A.
TEST_F(TeslaBatteryTest, CurrentSnaBeforeFirstValidCurrentIsIgnored) {
  pack_->handle_incoming_can_frame(HvBus(33890, 0x8000));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.current_dA, 0);
}

TEST_F(TeslaBatteryTest, ValidCurrentUpdatesCurrent) {
  pack_->handle_incoming_can_frame(HvBus(33890, 0xFFF5));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.current_dA, -11);
}

// SNA after a valid current keeps the last valid current until a valid one returns.
TEST_F(TeslaBatteryTest, CurrentSnaAfterValidCurrentKeepsLastValue) {
  pack_->handle_incoming_can_frame(HvBus(33890, 225));
  pack_->update_values();
  ASSERT_EQ(datalayer.battery.status.current_dA, 225);

  pack_->handle_incoming_can_frame(HvBus(33890, 0x8000));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.current_dA, 225);

  pack_->handle_incoming_can_frame(HvBus(33890, 0xFFD4));
  pack_->update_values();
  EXPECT_EQ(datalayer.battery.status.current_dA, -44);
}
