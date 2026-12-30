#include <gtest/gtest.h>

#include "../../Software/src/battery/PYLON-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"

#include "Arduino.h"

// Pin the current-limit -> power-limit conversion in the Pylon/Dyness driver.

namespace {

// Little-endian 16-bit word into bytes[index], bytes[index+1].
void put_le16(CAN_frame& frame, uint8_t index, uint16_t value) {
  frame.data.u8[index] = value & 0xFF;
  frame.data.u8[index + 1] = (value >> 8) & 0xFF;
}

// 0x4210:
// voltage_dV @0
// current word (dA + 30000) @2
// temp word (dC + 1000) @4
// SOC @6
// SOH @7
CAN_frame pylon_4210(uint16_t voltage_dV, int16_t current_dA, uint8_t soc, uint8_t soh) {
  CAN_frame frame = {};
  frame.ext_ID = true;
  frame.DLC = 8;
  frame.ID = 0x4210;
  put_le16(frame, 0, voltage_dV);
  put_le16(frame, 2, static_cast<uint16_t>(current_dA + 30000));
  put_le16(frame, 4, static_cast<uint16_t>(1000));  // 0.0 degC
  frame.data.u8[6] = soc;
  frame.data.u8[7] = soh;
  return frame;
}

// 0x4220:
// charge cutoff @0
// discharge cutoff @2
// max charge current (dA + 30000) @4
// max discharge current (dA + 30000) @6
CAN_frame pylon_4220(int16_t max_charge_current_dA, int16_t max_discharge_current_dA) {
  CAN_frame frame = {};
  frame.ext_ID = true;
  frame.DLC = 8;
  frame.ID = 0x4220;
  put_le16(frame, 0, 4088);  // charge cutoff voltage, unused by these assertions
  put_le16(frame, 2, 2968);  // discharge cutoff voltage, unused
  put_le16(frame, 4, static_cast<uint16_t>(max_charge_current_dA + 30000));
  put_le16(frame, 6, static_cast<uint16_t>(max_discharge_current_dA + 30000));
  return frame;
}

// Feeds voltage + the given current limits through the real decode path and publishes to datalayer.
void decode_limits(PylonBattery* battery, uint16_t voltage_dV, int16_t max_charge_current_dA,
                   int16_t max_discharge_current_dA) {
  battery->handle_incoming_can_frame(pylon_4210(voltage_dV, 0, 50, 100));
  battery->handle_incoming_can_frame(pylon_4220(max_charge_current_dA, max_discharge_current_dA));
  battery->update_values();
}

}  // namespace

// 0.1 A limit on a 360 V pack: 1 dA * 3600 dV / 100 = 36 W
TEST(PylonBatteryTests, SubOneAmpLimitDoesNotTruncateToZero) {
  auto battery = new PylonBattery();
  decode_limits(battery, 3600, 1, 1);

  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 36u);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 36u);

  delete battery;
}

// A fractional-amp mid-range limit must keep the 0.5 A: 155 dA * 3600 dV / 100 = 5580 W
TEST(PylonBatteryTests, FractionalAmpLimitIsNotDiscarded) {
  auto battery = new PylonBattery();
  decode_limits(battery, 3600, 155, 155);

  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 5580u);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 5580u);

  delete battery;
}

namespace {

// 0x7320 (system equipment info):
// total cell count @0 (LE16)
// modules in series @2
// cells per module @3
// voltage level [V] @4 (LE16)
// capacity [Ah] @6 (LE16)
CAN_frame pylon_7320(uint16_t cells, uint8_t modules, uint8_t cells_per_module, uint16_t voltage_level_V,
                     uint16_t capacity_Ah) {
  CAN_frame frame = {};
  frame.ext_ID = true;
  frame.DLC = 8;
  frame.ID = 0x7320;
  put_le16(frame, 0, cells);
  frame.data.u8[2] = modules;
  frame.data.u8[3] = cells_per_module;
  put_le16(frame, 4, voltage_level_V);
  put_le16(frame, 6, capacity_Ah);
  return frame;
}

// 0x18FF9A6E (Dyness): byte0 = 0x03, remaining capacity @3 (LE16, *10 Wh), total capacity @5 (LE16, *10 Wh)
CAN_frame dyness_9a6e(uint16_t remaining_10Wh, uint16_t total_10Wh) {
  CAN_frame frame = {};
  frame.ext_ID = true;
  frame.DLC = 8;
  frame.ID = 0x18FF9A6E;
  frame.data.u8[0] = 0x03;
  frame.data.u8[3] = remaining_10Wh & 0xFF;
  frame.data.u8[4] = (remaining_10Wh >> 8) & 0xFF;
  frame.data.u8[5] = total_10Wh & 0xFF;
  frame.data.u8[6] = (total_10Wh >> 8) & 0xFF;
  return frame;
}

}  // namespace

// Battery without 0x18FF9A6E: nominal capacity from 0x7320 (130 Ah * 358 V = 46540 Wh).
// The 358 V voltage level does not fit in 8 bits and must not be truncated.
TEST(PylonBatteryTests, CapacityFallsBackToNominalFrom7320) {
  auto battery = new PylonBattery();
  battery->handle_incoming_can_frame(pylon_4210(3661, 0, 50, 100));
  battery->handle_incoming_can_frame(pylon_7320(112, 7, 16, 358, 130));
  battery->update_values();

  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 46540u);

  delete battery;
}

// Battery that sends both: real capacity from 0x18FF9A6E has priority over the 0x7320 nominal value,
// regardless of the order the frames arrive in.
TEST(PylonBatteryTests, DynessCapacityHasPriorityOver7320) {
  auto battery = new PylonBattery();
  battery->handle_incoming_can_frame(pylon_7320(16, 1, 16, 51, 100));
  battery->handle_incoming_can_frame(dyness_9a6e(256, 512));
  battery->handle_incoming_can_frame(pylon_7320(16, 1, 16, 51, 100));
  battery->update_values();

  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 5120u);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 2560u);

  delete battery;
}

// Dyness capacity above 65535 Wh must not overflow (7000 * 10 Wh = 70000 Wh).
TEST(PylonBatteryTests, DynessCapacityAbove65kWhDoesNotOverflow) {
  auto battery = new PylonBattery();
  battery->handle_incoming_can_frame(dyness_9a6e(7000, 7000));
  battery->update_values();

  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 70000u);
  EXPECT_EQ(datalayer.battery.status.remaining_capacity_Wh, 70000u);

  delete battery;
}

// --- Kontaktorsteuerung ueber die PCS-Befehle 0x8200 / 0x8210 ------------------
const std::vector<CAN_frame>& get_transmitted_frames();
void clear_transmitted_frames();

namespace {
CAN_frame find_tx(uint32_t id) {
  for (const CAN_frame& f : get_transmitted_frames()) {
    if (f.ID == id) {
      return f;
    }
  }
  ADD_FAILURE() << "frame id " << id << " was not transmitted";
  return CAN_frame{};
}
}  // namespace

// "Open Contactors" / equipment stop -> send the pack to sleep (0x8200 = 0x55),
// and request neither charge nor discharge.
TEST(PylonBatteryTests, EquipmentStopSleepsPackAndOpensContactor) {
  clear_transmitted_frames();
  datalayer.system.info.equipment_stop_active = true;
  auto battery = new PylonBattery();

  battery->transmit_can(INTERVAL_1_S);

  EXPECT_EQ(find_tx(0x8200).data.u8[0], 0x55);
  EXPECT_EQ(find_tx(0x8210).data.u8[0], 0x00);
  EXPECT_EQ(find_tx(0x8210).data.u8[1], 0x00);

  delete battery;
  datalayer.system.info.equipment_stop_active = false;
}

// Running and inverter ready -> stay awake and request closing in BOTH directions.
// The discharge byte used to be hardcoded to 0x00; it must now follow the request.
TEST(PylonBatteryTests, InverterReadyRequestsCloseBothDirections) {
  clear_transmitted_frames();
  datalayer.system.info.equipment_stop_active = false;
  datalayer.system.status.inverter_allows_contactor_closing = true;
  auto battery = new PylonBattery();

  battery->transmit_can(INTERVAL_1_S);

  EXPECT_EQ(find_tx(0x8200).data.u8[0], 0xAA);
  EXPECT_EQ(find_tx(0x8210).data.u8[0], 0xAA);
  EXPECT_EQ(find_tx(0x8210).data.u8[1], 0xAA);

  delete battery;
}

// Inverter not ready yet (boot-gate / precharge) -> keep the pack awake but do not
// request contactor closing, so the BMS stays disconnected until the inverter is ready.
TEST(PylonBatteryTests, InverterNotReadyKeepsContactorOpenButAwake) {
  clear_transmitted_frames();
  datalayer.system.info.equipment_stop_active = false;
  datalayer.system.status.inverter_allows_contactor_closing = false;
  auto battery = new PylonBattery();

  battery->transmit_can(INTERVAL_1_S);

  EXPECT_EQ(find_tx(0x8200).data.u8[0], 0xAA);
  EXPECT_EQ(find_tx(0x8210).data.u8[0], 0x00);
  EXPECT_EQ(find_tx(0x8210).data.u8[1], 0x00);

  delete battery;
  datalayer.system.status.inverter_allows_contactor_closing = true;
}

// In a FAULT state the pack must NOT be asked to close, even if the inverter allows it
// (matches the gate used by the other CAN battery drivers).
TEST(PylonBatteryTests, FaultStateBlocksContactorClose) {
  clear_transmitted_frames();
  datalayer.system.info.equipment_stop_active = false;
  datalayer.system.status.inverter_allows_contactor_closing = true;
  datalayer.system.status.system_status = FAULT;
  auto battery = new PylonBattery();

  battery->transmit_can(INTERVAL_1_S);

  EXPECT_EQ(find_tx(0x8200).data.u8[0], 0xAA);
  EXPECT_EQ(find_tx(0x8210).data.u8[0], 0x00);
  EXPECT_EQ(find_tx(0x8210).data.u8[1], 0x00);

  delete battery;
  datalayer.system.status.system_status = ACTIVE;
}

namespace {
CAN_frame dyness_identity() {
  CAN_frame frame{};
  frame.ext_ID = true;
  frame.DLC = 8;
  frame.ID = 0x42F0;
  memcpy(frame.data.u8, "DynessHV", 8);
  return frame;
}

CAN_frame dyness_cell_frame(uint16_t first_cell, uint16_t voltage) {
  CAN_frame frame{};
  frame.ext_ID = true;
  frame.DLC = 8;
  frame.ID = 0x5000 + (first_cell / 4) * 0x10;
  for (uint8_t i = 0; i < 4; i++) {
    put_le16(frame, i * 2, voltage + i);
  }
  return frame;
}

std::vector<CAN_frame> dyness_requests() {
  std::vector<CAN_frame> requests;
  for (const CAN_frame& frame : get_transmitted_frames()) {
    if (frame.ID == 0x18FF9701 || frame.ID == 0x18FF9702 || frame.ID == 0x18FF9801 || frame.ID == 0x18FF9802) {
      requests.push_back(frame);
    }
  }
  return requests;
}
}  // namespace

TEST(PylonBatteryTests, DynessRequestsRequireExactIdentityAndRepeatEvery30Seconds) {
  PylonBattery battery;
  constexpr uint32_t expected_ids[] = {0x18FF9701, 0x18FF9702, 0x18FF9801, 0x18FF9802};

  CAN_frame identity = dyness_identity();
  identity.DLC = 7;
  battery.handle_incoming_can_frame(identity);
  clear_transmitted_frames();
  battery.transmit_can(1000);
  EXPECT_TRUE(dyness_requests().empty());

  identity = dyness_identity();
  identity.data.u8[7] = 'X';
  battery.handle_incoming_can_frame(identity);
  clear_transmitted_frames();
  battery.transmit_can(2000);
  EXPECT_TRUE(dyness_requests().empty());

  battery.handle_incoming_can_frame(dyness_identity());
  for (unsigned long second = 3; second <= 63; second++) {
    clear_transmitted_frames();
    battery.transmit_can(second * 1000);
    const auto requests = dyness_requests();
    const bool sending = (second >= 30 && second <= 33) || (second >= 60 && second <= 63);
    ASSERT_EQ(requests.size(), sending ? 1u : 0u) << "second " << second;
    if (sending) {
      const auto& request = requests.front();
      EXPECT_EQ(request.ID, expected_ids[(second % 30)]);
      EXPECT_TRUE(request.ext_ID);
      EXPECT_FALSE(request.FD);
      EXPECT_EQ(request.DLC, 1);
      EXPECT_EQ(request.data.u8[0], 0);
    }
  }
}

TEST(PylonBatteryTests, DifferentManufacturerStopsDynessRequests) {
  PylonBattery battery;
  battery.handle_incoming_can_frame(dyness_identity());
  battery.transmit_can(30000);
  CAN_frame identity = dyness_identity();
  identity.data.u8[0] = 'X';
  battery.handle_incoming_can_frame(identity);
  clear_transmitted_frames();
  battery.transmit_can(31000);
  EXPECT_TRUE(dyness_requests().empty());
}

TEST(PylonBatteryTests, DynessRequestSequencesAreIndependentPerBattery) {
  DATALAYER_BATTERY_TYPE second_datalayer{};
  bool closing_allowed = false;
  PylonBattery first;
  PylonBattery second(&second_datalayer, &closing_allowed, CAN_NATIVE);
  first.handle_incoming_can_frame(dyness_identity());
  second.handle_incoming_can_frame(dyness_identity());

  clear_transmitted_frames();
  first.transmit_can(30000);
  second.transmit_can(30000);
  const auto requests = dyness_requests();
  ASSERT_EQ(requests.size(), 2u);
  EXPECT_EQ(requests[0].ID, 0x18FF9701u);
  EXPECT_EQ(requests[1].ID, 0x18FF9701u);
}

TEST(PylonBatteryTests, DynessModuleCountDeterminesCellFrameBounds) {
  for (uint8_t modules : {3, 7, 12, 13, 15}) {
    DATALAYER_BATTERY_TYPE pack{};
    bool closing_allowed = false;
    PylonBattery battery(&pack, &closing_allowed, CAN_NATIVE);
    const uint16_t cells = modules * 16;

    // Equipment information may arrive before the manufacturer identifier.
    battery.handle_incoming_can_frame(pylon_7320(1, modules, 16, 358, 100));
    battery.handle_incoming_can_frame(dyness_identity());
    EXPECT_EQ(pack.info.number_of_cells, cells);

    battery.handle_incoming_can_frame(dyness_cell_frame(cells - 4, 3300));
    EXPECT_EQ(pack.status.cell_voltages_mV[cells - 4], 3300);
    EXPECT_EQ(pack.status.cell_voltages_mV[cells - 1], 3303);

    if (cells < MAX_AMOUNT_CELLS) {
      battery.handle_incoming_can_frame(dyness_cell_frame(cells, 3400));
      EXPECT_EQ(pack.status.cell_voltages_mV[cells], 0);
    }
    battery.update_values();
    EXPECT_EQ(pack.info.number_of_cells, cells);
  }
}

TEST(PylonBatteryTests, DynessConfigurationChangeClearsOldCellReadings) {
  DATALAYER_BATTERY_TYPE pack{};
  bool closing_allowed = false;
  PylonBattery battery(&pack, &closing_allowed, CAN_NATIVE);
  battery.handle_incoming_can_frame(dyness_identity());
  battery.handle_incoming_can_frame(pylon_7320(1, 15, 16, 358, 100));
  battery.handle_incoming_can_frame(dyness_cell_frame(236, 3300));
  ASSERT_EQ(pack.status.cell_voltages_mV[239], 3303);

  battery.handle_incoming_can_frame(pylon_7320(1, 7, 16, 358, 100));
  EXPECT_EQ(pack.info.number_of_cells, 112);
  EXPECT_EQ(pack.status.cell_voltages_mV[239], 0);
  battery.handle_incoming_can_frame(dyness_cell_frame(236, 3400));
  EXPECT_EQ(pack.status.cell_voltages_mV[239], 0);
}

TEST(PylonBatteryTests, OtherEquipmentFramesDoNotOverrideDynessStackCount) {
  DATALAYER_BATTERY_TYPE pack{};
  bool closing_allowed = false;
  PylonBattery battery(&pack, &closing_allowed, CAN_NATIVE);
  battery.handle_incoming_can_frame(dyness_identity());
  battery.handle_incoming_can_frame(pylon_7320(1, 15, 16, 358, 100));

  CAN_frame other = pylon_7320(1, 3, 16, 100, 100);
  other.ID = 0x7321;
  battery.handle_incoming_can_frame(other);
  other.ID = 0x19B50000;
  other.data.u8[7] = 48;
  battery.handle_incoming_can_frame(other);
  battery.update_values();
  EXPECT_EQ(pack.info.number_of_cells, 240);
}
