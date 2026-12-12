#include "KIA-E-GMP-BATTERY.h"
#include <Arduino.h>
#include "../battery/BATTERIES.h"
#include "../communication/can/comm_can.h"
#include "../datalayer/datalayer.h"
#include "../devboard/utils/common_functions.h"  //For CRC table
#include "../devboard/utils/events.h"
#include "../devboard/utils/logging.h"
#include "../system_settings.h"

// Function to estimate SOC based on cell voltage
uint16_t KiaEGmpBattery::estimateSOCFromCell(uint16_t cellVoltage) {
  if (cellVoltage >= voltage[0]) {
    return SOC[0];
  }
  if (cellVoltage <= voltage[numPoints - 1]) {
    return SOC[numPoints - 1];
  }

  for (int i = 1; i < numPoints; ++i) {
    if (cellVoltage >= voltage[i]) {
      // Cast to float for proper division
      float t = (float)(cellVoltage - voltage[i]) / (float)(voltage[i - 1] - voltage[i]);

      // Calculate interpolated SOC value
      uint16_t socDiff = SOC[i - 1] - SOC[i];
      uint16_t interpolatedValue = SOC[i] + (uint16_t)(t * socDiff);

      return interpolatedValue;
    }
  }
  return 0;  // Default return for safety, should never reach here
}

// Simplified version of the pack-based SOC estimation with compensation
uint16_t KiaEGmpBattery::estimateSOC(uint16_t packVoltage, uint16_t cellCount, int16_t currentAmps) {
  // If cell count is still the default 192 but we haven't confirmed it yet
  if (!set_voltage_limits && cellCount == 192) {
    // Fall back to BMS-reported SOC while cell count is uncertain
    return (SOC_BMS * 10);
  }

  if (cellCount == 0)
    return 0;

  // Convert pack voltage (decivolts) to millivolts
  uint32_t packVoltageMv = packVoltage * 100;

  // Apply internal resistance compensation
  // Current is in deciamps (-150 = -15.0A, 150 = 15.0A)
  // Resistance is in milliohms
  int32_t voltageDrop = (currentAmps * PACK_INTERNAL_RESISTANCE_MOHM) / 10;

  // Compensate the pack voltage (add the voltage drop)
  uint32_t compensatedPackVoltageMv = packVoltageMv + voltageDrop;

  // Calculate average cell voltage in millivolts
  uint16_t avgCellVoltage = compensatedPackVoltageMv / cellCount;

  // Use the cell voltage lookup table to estimate SOC
  return estimateSOCFromCell(avgCellVoltage);
}

// Fix: Change parameter types to uint16_t to match SOC values
uint16_t KiaEGmpBattery::selectSOC(uint16_t SOC_low, uint16_t SOC_high) {
  if (SOC_low == 0 || SOC_high == 0) {
    return 0;  // If either value is 0, return 0
  }
  if (SOC_low == 10000 || SOC_high == 10000) {
    return 10000;  // If either value is 100%, return 100%
  }
  return (SOC_low < SOC_high) ? SOC_low : SOC_high;  // Otherwise, return the lowest value
}

// void KiaEGmpBattery::set_cell_voltages(uint8_t reading, uint8_t cellNumber) {
//   if ((reading * 20) > 2600) {
//     datalayer.battery.status.cell_voltages_mV[cellNumber] = (reading * 20);
//   }
// }

// Sets a cell voltage that's already expressed in mV (e.g. from 0x215),
// as opposed to set_cell_voltages() which takes an 8-bit reading and applies *20.
void KiaEGmpBattery::set_cell_voltage_mv(uint16_t voltage_mV, uint8_t cellNumber) {
  if (cellNumber >= MAX_AMOUNT_CELLS) {
    return;
  }
  datalayer.battery.status.cell_voltages_mV[cellNumber] = voltage_mV;
  cellVoltageRxMillis[cellNumber] = millis();
  cellVoltageReceived[cellNumber] = voltage_mV > 0;
  cellVoltageFrameSeen = true;
}

void KiaEGmpBattery::handle_0x215_cell_voltages(const CAN_frame& rx_frame) {
  if (rx_frame.DLC < 7) {
    return;
  }
  const uint8_t mux = rx_frame.data.u8[3];
  if (mux != 0x01) {
    return;  // mux 0x02 carries a different, non-voltage signal - still unconfirmed, excluded
  }

  // byte[4] is the 1-based starting cell number for THIS frame's batch of 13 cells.
  // It rolls forward by 13 each frame as the BMS cycles through the whole pack -
  // do not hardcode this to 0.
  const uint8_t start_cell_1based = rx_frame.data.u8[4];
  if (start_cell_1based == 0) {
    return;  // defensive: avoid underflow below
  }
  const uint8_t base_cell = start_cell_1based - 1;  // convert to 0-based array index

  const uint8_t max_values = (rx_frame.DLC - 5) / 2;
  for (uint8_t i = 0; i < max_values; i++) {
    const uint8_t offset = 5 + (i * 2);
    if (offset + 1 >= rx_frame.DLC) {
      break;
    }
    const uint16_t mv = (static_cast<uint16_t>(rx_frame.data.u8[offset + 1]) << 8) | rx_frame.data.u8[offset];
    const uint16_t cellNumber = base_cell + i;
    if (cellNumber >= MAX_AMOUNT_CELLS) {
      break;
    }
    set_cell_voltage_mv(mv, static_cast<uint8_t>(cellNumber));
  }
}

// void KiaEGmpBattery::process_cell_voltage_group(const uint8_t* data, uint8_t baseCell) {
//   for (int i = 0; i < 32; i++) {
//     set_cell_voltages(data[4 + i], baseCell + i);
//   }
// }

void KiaEGmpBattery::set_voltage_minmax_limits() {

  uint8_t valid_cell_count = 0;
  for (int i = 0; i < MAX_AMOUNT_CELLS; ++i) {
    if (datalayer.battery.status.cell_voltages_mV[i] > 0) {
      ++valid_cell_count;
    }
  }
  if (valid_cell_count == 144) {
    datalayer.battery.info.number_of_cells = valid_cell_count;
    datalayer.battery.info.max_design_voltage_dV = 6048;
    datalayer.battery.info.min_design_voltage_dV = 4320;
  } else if (valid_cell_count == 180) {
    datalayer.battery.info.number_of_cells = valid_cell_count;
    datalayer.battery.info.max_design_voltage_dV = 7560;
    datalayer.battery.info.min_design_voltage_dV = 5400;
  } else if (valid_cell_count == 192) {
    datalayer.battery.info.number_of_cells = valid_cell_count;
    datalayer.battery.info.max_design_voltage_dV = 8064;
    datalayer.battery.info.min_design_voltage_dV = 5760;
  } else {
    // We are still starting up? Not all cells available.
    set_voltage_limits = false;
  }
}

uint8_t KiaEGmpBattery::calculateCRC(CAN_frame rx_frame, uint8_t length, uint8_t initial_value) {
  uint8_t crc = initial_value;
  for (uint8_t j = 1; j < length; j++) {  //start at 1, since 0 is the CRC
    crc = crc8_table_SAE_J1850_ZER0[(crc ^ static_cast<uint8_t>(rx_frame.data.u8[j])) % 256];
  }
  return crc;
}

uint16_t KiaEGmpBattery::calculate_transmit_checksum(const CAN_frame& frame) {
  uint16_t crc = 0;
  for (uint8_t index = 2; index < frame.DLC; index++) {
    crc ^= static_cast<uint16_t>(frame.data.u8[index]) << 8;
    for (uint8_t bit = 0; bit < 8; bit++) {
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
    }
  }

  for (uint8_t value : {static_cast<uint8_t>(frame.ID), static_cast<uint8_t>(0)}) {
    crc ^= static_cast<uint16_t>(value) << 8;
    for (uint8_t bit = 0; bit < 8; bit++) {
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
    }
  }

  return crc ^ transmit_checksum_xor(frame.ID);
}

uint16_t KiaEGmpBattery::transmit_checksum_xor(uint16_t can_id) const {
  switch (can_id) {
    case 0x10A:
    case 0x120:
    case 0x19A:
      return 0x8F7A;
    case 0x2B5:
    case 0x2C0:
    case 0x2D5:
    case 0x2E0:
    case 0x2E5:
    case 0x2EA:
      return 0xBF19;
    case 0x306:
      return 0xADAC;
    case 0x308:
      return 0x1768;
    case 0x30A:
    case 0x320:
    case 0x33A:
    case 0x350:
    case 0x3B5:
      return 0xAF38;
    default:
      return 0x9F5B;
  }
}

void KiaEGmpBattery::request_startup_sequence() {
  startupSequenceRequested = true;
  startupSequenceComplete = false;
}

uint8_t KiaEGmpBattery::find_transmit_counter_index(uint16_t can_id) {
  for (uint8_t i = 0; i < transmit_counter_id_count; i++) {
    if (transmit_counter_ids[i] == can_id) {
      return i;
    }
  }
  return invalid_transmit_counter_index;
}

CAN_frame KiaEGmpBattery::build_startup_message(uint8_t message_index) {
  CAN_frame frame = {};
  frame.FD = true;
  frame.ext_ID = false;
  frame.DLC = 32;
  frame.ID = startup_trigger_ids[message_index];

  for (uint8_t index = 0; index < work_message_count; index++) {
    if (work_messages[index].ID == frame.ID) {
      frame = work_messages[index];
      break;
    }
  }

  const uint8_t counter_index = find_transmit_counter_index(frame.ID);
  if (counter_index != invalid_transmit_counter_index) {
    uint8_t next_counter = 0;
    if (last_transmit_counter_valid[counter_index]) {
      next_counter = static_cast<uint8_t>(last_transmit_counter[counter_index] + 1u);
    }
    last_transmit_counter_valid[counter_index] = true;
    last_transmit_counter[counter_index] = next_counter;
    frame.data.u8[2] = next_counter;
  }

  frame.data.u8[0] = 0;
  frame.data.u8[1] = 0;
  return frame;
}

void KiaEGmpBattery::apply_dc_link_voltage(CAN_frame& frame) {
  // batteryVoltage is 0.1 V/LSB internally.
  // Default to 806 V until a valid live pack voltage is available.
  uint16_t live_pack_voltage_V = 806;

  if (batteryVoltage > 0) {
    live_pack_voltage_V = static_cast<uint16_t>((batteryVoltage + 5) / 10);
  }

  switch (frame.ID) {
    case 0x10A:
    case 0x120:
      // DC-link voltage: 1 V/bit, little-endian
      frame.data.u8[16] = static_cast<uint8_t>(live_pack_voltage_V & 0xFF);
      frame.data.u8[17] = static_cast<uint8_t>((live_pack_voltage_V >> 8) & 0xFF);
      break;

    case 0x3B5:
      // DC-link voltage: 1 V/bit, little-endian
      frame.data.u8[15] = static_cast<uint8_t>(live_pack_voltage_V & 0xFF);
      frame.data.u8[16] = static_cast<uint8_t>((live_pack_voltage_V >> 8) & 0xFF);
      break;

    default:
      break;
  }
}

void KiaEGmpBattery::transmit_startup_message(uint8_t message_index) {
  CAN_frame frame = build_startup_message(message_index);
  const uint8_t counter_index = find_transmit_counter_index(frame.ID);
  if (counter_index != invalid_transmit_counter_index) {
    last_transmit_counter_valid[counter_index] = true;
    last_transmit_counter[counter_index] = frame.data.u8[2];
  }
  apply_dc_link_voltage(frame);
  uint16_t checksum = calculate_transmit_checksum(frame);
  frame.data.u8[0] = static_cast<uint8_t>(checksum);
  frame.data.u8[1] = static_cast<uint8_t>(checksum >> 8);
  transmit_can_frame(&frame);
}

bool KiaEGmpBattery::has_transmit_counter(uint16_t can_id) const {
  return find_transmit_counter_index(can_id) != invalid_transmit_counter_index;
}

void KiaEGmpBattery::transmit_message(uint16_t can_id, uint32_t message_count) {
  uint8_t selected_message = 0;
  bool found_message = false;
  for (uint8_t index = 0; index < work_message_count; index++) {
    if (work_messages[index].ID == can_id) {
      selected_message = index;
      found_message = true;
      if (can_id == 0x30A && (message_count & 1) != 0) {
        continue;
      }
      break;
    }
  }

  if (can_id == 0x30A && (message_count & 1) != 0) {
    for (uint8_t index = selected_message + 1; index < work_message_count; index++) {
      if (work_messages[index].ID == can_id) {
        selected_message = index;
        break;
      }
    }
  }

  if (!found_message) {
    return;
  }

  CAN_frame frame = work_messages[selected_message];
  const uint8_t counter_index = find_transmit_counter_index(frame.ID);
  if (counter_index != invalid_transmit_counter_index) {
    uint8_t next_counter = frame.data.u8[2];
    if (last_transmit_counter_valid[counter_index]) {
      next_counter = static_cast<uint8_t>(last_transmit_counter[counter_index] + 1u);
    } else {
      next_counter = static_cast<uint8_t>(frame.data.u8[2]);
      last_transmit_counter_valid[counter_index] = true;
    }
    last_transmit_counter[counter_index] = next_counter;
    frame.data.u8[2] = next_counter;
  }
  apply_dc_link_voltage(frame);
  uint16_t checksum = calculate_transmit_checksum(frame);
  frame.data.u8[0] = static_cast<uint8_t>(checksum);
  frame.data.u8[1] = static_cast<uint8_t>(checksum >> 8);
  transmit_can_frame(&frame);
}

void KiaEGmpBattery::update_values() {

  if (user_selected_use_estimated_SOC) {
    // Use the simplified pack-based SOC estimation with proper compensation
    datalayer.battery.status.real_soc =
        estimateSOC(batteryVoltage, datalayer.battery.info.number_of_cells, batteryAmps);
  } else {
    datalayer.battery.status.real_soc = (SOC_Display * 10);  //increase SOC range from 0-100.0 -> 100.00
    // datalayer.battery.status.real_soc = (SOC_BMS * 10);  //increase SOC range from 0-100.0 -> 100.00
  }

  datalayer.battery.status.soh_pptt = (batterySOH * 10);  //Increase decimals from 100.0% -> 100.00%

  datalayer.battery.status.voltage_dV = batteryVoltage;  //value is *10 (3700 = 370.0)

  datalayer.battery.status.current_dA = -batteryAmps;  //value is *10 (150 = 15.0)

  datalayer.battery.status.remaining_capacity_Wh = static_cast<uint32_t>(
      (static_cast<double>(datalayer.battery.status.real_soc) / 10000) * datalayer.battery.info.total_capacity_Wh);

  //datalayer.battery.status.max_charge_power_W = (uint16_t)allowedChargePower * 10;  //From kW*100 to Watts
  //The allowed charge power is not available. We use user set value for now
  datalayer.battery.status.max_charge_power_W = datalayer.battery.status.override_charge_power_W;

  //datalayer.battery.status.max_discharge_power_W = (uint16_t)allowedDischargePower * 10;  //From kW*100 to Watts
  //The allowed discharge power is not available. We use user set value for now
  datalayer.battery.status.max_discharge_power_W = datalayer.battery.status.override_discharge_power_W;

  datalayer.battery.status.temperature_min_dC = (int8_t)temperatureMin * 10;  //Increase decimals, 17C -> 17.0C

  datalayer.battery.status.temperature_max_dC = (int8_t)temperatureMax * 10;  //Increase decimals, 18C -> 18.0C

  uint16_t actual_min_mV = UINT16_MAX;
  uint16_t actual_max_mV = 0;
  uint8_t valid_cell_count = 0;
  bool cell_voltages_fresh = cellVoltageFrameSeen;
  const unsigned long now = millis();

  for (int i = 0; i < MAX_AMOUNT_CELLS; ++i) {
    uint16_t v = datalayer.battery.status.cell_voltages_mV[i];
    if (cellVoltageReceived[i] && v > 0) {
      ++valid_cell_count;
      if (now - cellVoltageRxMillis[i] > CELL_VOLTAGE_STALE_MS) {
        cell_voltages_fresh = false;
      }
      if (v < actual_min_mV) {
        actual_min_mV = v;
      }
      if (v > actual_max_mV) {
        actual_max_mV = v;
      }
    }
  }

  const bool cellVoltagesWithinLimits =
      (valid_cell_count == 144 || valid_cell_count == 180 || valid_cell_count == 192) && cell_voltages_fresh &&
      actual_min_mV > MIN_CELL_VOLTAGE_MV && actual_max_mV < MAX_CELL_VOLTAGE_MV;
  datalayer.system.status.battery_allows_contactor_closing =
      cellVoltagesWithinLimits && !manualContactorOpenRequested.load();

  if (valid_cell_count > 0) {
    datalayer.battery.status.cell_max_voltage_mV = actual_max_mV;
    datalayer.battery.status.cell_min_voltage_mV = actual_min_mV;
  } else {
    // No cell data populated yet - fall back to the coarser UDS-reported values
    datalayer.battery.status.cell_max_voltage_mV = CellVoltMax_mV;
    datalayer.battery.status.cell_min_voltage_mV = CellVoltMin_mV;
  }

  if ((millis64() > INTERVAL_60_S) && !set_voltage_limits) {  // millis64: plain millis() wraps after 49.7 days
    set_voltage_limits = true;
    set_voltage_minmax_limits();  // Count cells, and set voltage limits accordingly
  }

  if (waterleakageSensor == 0) {
    set_event(EVENT_WATER_INGRESS, 0, battery_index);
  }

  if (leadAcidBatteryVoltage < 110) {
    set_event(EVENT_12V_LOW, leadAcidBatteryVoltage, battery_index);
  }

  update_contactor_events();
}

template <typename T>
inline String& operator<<(String& str, const T& value) {
  str += value;
  return str;
}
String KiaEGmpBattery::get_uds_info_html() {
  String content;
  content.reserve(1600);

  const char* contactor_status = "Unknown (no 0x21A data)";
  const bool contactor_status_fresh =
      contactorStatus21AValid && (millis() - contactorStatus21ALastRxMillis <= CELL_VOLTAGE_STALE_MS);
  if (contactor_status_fresh) {
    switch (contactorStatus21A) {
      case CONTACTOR_STATUS_OPEN:
        contactor_status = "Open";
        break;
      case CONTACTOR_STATUS_PRECHARGE:
        contactor_status = "Precharge";
        break;
      case CONTACTOR_STATUS_ACTIVE:
        contactor_status = "Closed/active";
        break;
      case CONTACTOR_STATUS_CLOSED:
        contactor_status = "Closed";
        break;
      default:
        contactor_status = "Unknown";
        break;
    }
  }

  // clang-format off
  content << "<h3>BATTERY_MGMT</h3>"
              "<h4>Cells: " << String(datalayer.battery.info.number_of_cells) << "</h4>"
              "<h4>SOC (BMS): " << String(SOC_BMS) << "</h4>"
              "<h4>SOC (Display): " << String(SOC_Display) << "</h4>"
              "<h4>SOH: " << String(batterySOH / 10.0f, 1) << "%</h4>"
              "<h4>Allowed charge power: " << String(allowedChargePower / 100.0f, 2) << " kW</h4>"
              "<h4>Allowed discharge power: " << String(allowedDischargePower / 100.0f, 2) << " kW</h4>"
              "<h4>12V voltage: " << String(leadAcidBatteryVoltage / 10.0f, 1) << "</h4>"
              "<h4>Inverter voltage: " << String(inverterVoltage) << " V</h4>"
              "<h4>Waterleakage: " << String(waterleakageSensor) << "</h4>"
              "<h4>Temperature, water inlet: " << String(temperature_water_inlet) << " &deg;C</h4>"
              "<h4>Temperature, heater: " << String(heatertemp) << " &deg;C</h4>"
              "<h4>Temp min: " << String(temperatureMin) << " &deg;C</h4>"
              "<h4>Temp max: " << String(temperatureMax) << " &deg;C</h4>"
              "<h4>Cell max voltage: " << String(CellVoltMax_mV) << " mV</h4>"
              "<h4>Cell min voltage: " << String(CellVoltMin_mV) << " mV</h4>"
              "<h4>Highest cell: no " << String(CellVmaxNo) << "</h4>"
              "<h4>Lowest cell: no " << String(CellVminNo) << "</h4>"
              "<h4>Batterymanagement mode: " << String(batteryManagementMode) << "</h4>"
              "<h4>Cumulative Charge Energy: " << String(cumulativeChargeEnergy) << " Wh</h4>"
              "<h4>Cumulative Discharge Energy: " << String(cumulativeDischargeEnergy) << " Wh</h4>"
              "<h4>Operation Time: " << String(opTime) << " s</h4>"
              "<h4>BMS ignition: " << String(BMS_ign) << "</h4>"
              "<h4>BMS Main Relay: " << String(batteryRelay) << "</h4>";
  content << "<h4>Contactor status (0x21A byte 4): " << contactor_status;
  if (contactor_status_fresh) {
    content << " (0x";
    if (contactorStatus21A < 0x10) {
      content << "0";
    }
    content << String(contactorStatus21A, HEX) << ")";
  }
  content << "</h4>";
  return content;
}



bool KiaEGmpBattery::contactor_close_traffic_allowed() const {
  const bool knownContactorStatus =
      contactorStatus21A == CONTACTOR_STATUS_OPEN || contactorStatus21A == CONTACTOR_STATUS_PRECHARGE ||
      contactorStatus21A == CONTACTOR_STATUS_ACTIVE || contactorStatus21A == CONTACTOR_STATUS_CLOSED;
  return datalayer.system.status.battery_allows_contactor_closing && pack_may_close_contactors() &&
         datalayer.system.status.system_status != FAULT && knownContactorStatus && contactorStatus21AValid &&
         millis() - contactorStatus21ALastRxMillis <= CELL_VOLTAGE_STALE_MS;
}

void KiaEGmpBattery::update_contactor_events() {
  if (!contactorStatus21AValid ||
      millis() - contactorStatus21ALastRxMillis > CELL_VOLTAGE_STALE_MS) {
    clear_event(EVENT_CONTACTOR_OPEN, battery_index);
    report_pack_contactor_state(PACK_CONTACTORS_OPEN, false);  // No fresh 0x21A: don't claim the pack is closed
    return;
  }

  // Report the 0x21A contactor status (not used for dc_bus_live)
  if (contactorStatus21A == CONTACTOR_STATUS_CLOSED || contactorStatus21A == CONTACTOR_STATUS_ACTIVE) {
    report_pack_contactor_state(PACK_CONTACTORS_CLOSED, false);
  } else if (contactorStatus21A == CONTACTOR_STATUS_PRECHARGE) {
    report_pack_contactor_state(PACK_CONTACTORS_CLOSING, false);
  } else {
    report_pack_contactor_state(PACK_CONTACTORS_OPEN, false);
  }

  if (contactorStatus21A == CONTACTOR_STATUS_OPEN && contactor_close_traffic_allowed()) {
    set_event(EVENT_CONTACTOR_OPEN, 0, battery_index);
  } else {
    clear_event(EVENT_CONTACTOR_OPEN, battery_index);
  }

  if (contactorStatus21A == CONTACTOR_STATUS_CLOSED || contactorStatus21A == CONTACTOR_STATUS_ACTIVE) {
    automaticResetAttempted.store(false);
  }
}

void KiaEGmpBattery::request_open_contactors() {
  manualContactorOpenRequested.store(true);
  datalayer.system.status.battery_allows_contactor_closing = false;
  clear_event(EVENT_CONTACTOR_OPEN, battery_index);
  logging.println("EGMP: open requested");
}

void KiaEGmpBattery::request_close_contactors() {
  manualContactorOpenRequested.store(false);
  automaticResetAttempted.store(false);
  logging.println("EGMP: close requested; waiting for safe cells");
}

void KiaEGmpBattery::reset_BMS() {
  if (!request_uds_soft_reset()) {
    logging.println("UDS soft reset request could not be queued");
  }
}


void KiaEGmpBattery::handle_incoming_can_frame(CAN_frame rx_frame) {

  // UDS frames (0x7EC PID/DTC replies) are handled by the superclass.
  if (handle_incoming_uds_can_frame(rx_frame)) {
    return;
  }

  startedUp = true;
  switch (rx_frame.ID) {
    case 0x055:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x150:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x1F5:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x215:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      handle_0x215_cell_voltages(rx_frame);
      break;
    case 0x21A:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      if (rx_frame.DLC >= 5) {
        contactorStatus21A = rx_frame.data.u8[4];
        contactorStatus21AValid = true;
        contactorStatus21ALastRxMillis = millis();
      }
      break;
    case 0x235:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x245:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x25A:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x275:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x2FA:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x325:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x330:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x335:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x360:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x365:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x3BA:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x3F5:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x7EC:
      //Handled in UDS Superclass
      break;
    default:
      break;
  }
}

uint16_t KiaEGmpBattery::handle_pid(uint16_t pid, uint32_t value, const uint8_t* data, uint16_t length) {
  // Called by the UDS superclass for every successful PID response. `value` is
  // the big-endian PID value (up to 4 bytes), `data` points at the raw value
  // bytes (without the SID/DID header). Return 0 to continue the scan list.
  switch (pid) {
      case POLL_GROUP_1: //59 bytes
      // Frame 10 (ef fb e7)
      //data[0-2] We are not sure what these are.

      // Frame 21 (ef 56 00 00 00 00 00) data3-9
      SOC_BMS = data[4] * 5; //56
      allowedChargePower = ((data[5] << 8) + data[6]); //00 00 (apparently not working)
      allowedDischargePower = ((data[7] << 8) + data[8]); //00 00 (apparently not working)

      //Frame 22 (00 3c 1a cd 17 16 16) data10-16
      batteryAmps = (data[10] << 8) + data[11];
      batteryVoltage = (data[12] << 8) + data[13];
      temperatureMax = data[14];
      temperatureMin = data[15];
      //temperatureAvg = data[16]; Not required
      
      // Frame 23 (16 15 15 15 00 7f b3) data17-23
      temperature_water_inlet = data[22];
      CellVoltMax_mV = (data[23] * 20);
    
      // Frame 24 (b8 b2 37 00 00 77 00) data24-30
      CellVmaxNo = data[24];
      CellVoltMin_mV = (data[25] * 20);
      CellVminNo = data[26];
      leadAcidBatteryVoltage = data[29];
      // Frame 25 (01 ec a6 00 01 e9 af) data31-37
      cumulativeChargeEnergy = data[31] << 16 | data[32] << 8 | data[33];
      cumulativeDischargeEnergy = data[35] << 16 | data[36] << 8 | data[37];

      //Frame 26 (00 01 74 0f 00 01 66) data38-44
      cumulativeChargeEnergy2 = data[39] << 16 | data[40] << 8 | data[41];
      cumulativeDischargeEnergy2 = data[43] << 16 | data[44] << 8 | data[45]; //Flow over

      //Frame 27 (a8 01 03 f3 0f 00 02) data45-51
      opTime = data[46] << 24 | data[47] << 16 | data[48] << 8 | data[49];
      BMS_ign = data[50];
      inverterVoltage = ((data[51] << 8) + data[52]); //Flow over
      batteryRelay = data[51] & 0x01;
      //Frame 28 (c9 00 00 00 00 0b b8) data52-58
      break;
case POLL_GROUP_2: //Cellvoltages (Cell 1-32)
    // process_cell_voltage_group(data, 0);
    break;
case POLL_GROUP_3: //Cellvoltages (Cell 33-64)
    // process_cell_voltage_group(data, 32);
    break;
case POLL_GROUP_4: //Cellvoltages (Cell 65-96)
    // process_cell_voltage_group(data, 64);
    break;
case POLL_GROUP_A: //Cellvoltages (Cell 97-128)
    // process_cell_voltage_group(data, 96);
    break;
case POLL_GROUP_B: //Cellvoltages (Cell 129-160)
    // process_cell_voltage_group(data, 128);
    break;
case POLL_GROUP_C: //Cellvoltages (Cell 161-192)
    // process_cell_voltage_group(data, 160);
    break;
case POLL_GROUP_5:
//Frame 0 (10 2e 62 01 05 ff fb 74) //data0-2
//Frame21 0f 01 2c 01 01 2c 15 //data3-9
//Frame22 15 15 15 15 15 15 6c //data10-16
//Frame23 34 6c 34 00 00 64 1e //data17-23
heatertemp = data[23];
//Frame24 00 03 e8 39 38 c6 00 //data24-30
    batterySOH = (data[25] << 8) | data[26];
    //amountOfCells = data[29];
//Frame25 53 00 00 00 00 00 00 //data31-37
SOC_Display = data[31] * 5;
//Frame26 00 15 15 15 16 aa aa //data38-44
break;
case POLL_GROUP_6:
batteryManagementMode = data[14];
break;
    default:  //Unknown pid
      break;
  }
  return 0;  //Continue scanning the PID list in order
}

void KiaEGmpBattery::transmit_can(unsigned long currentMillis) {
  if (startedUp) {
    const bool closeTrafficAllowed = contactor_close_traffic_allowed();
    if (!closeTrafficAllowed) {
      // No distinct EGMP open frame is known; dropping this stream relies on
      // the BMS watchdog to open the contactors.
      startupSequenceActive = false;
      startupSequenceComplete = false;
      startupMessageIndex = 0;
      transmitScheduleStarted = false;
      transmit10msCount = 0;
      lastTransmitMillis = currentMillis;
    } else {
      if (startupSequenceRequested || (!startupSequenceComplete && !startupSequenceActive)) {
        startupSequenceRequested = false;
        startupSequenceActive = true;
        startupMessageIndex = 0;
        startupStartMillis = currentMillis;
        transmitScheduleStarted = false;
        transmit10msCount = 0;
      }

      if (startupSequenceActive) {
        while (startupMessageIndex < startup_trigger_count &&
               currentMillis - startupStartMillis >= startup_trigger_delays[startupMessageIndex]) {
          transmit_startup_message(startupMessageIndex);
          startupMessageIndex++;
        }

        if (startupMessageIndex >= startup_trigger_count) {
          startupSequenceActive = false;
          startupSequenceComplete = true;
          lastTransmitMillis = currentMillis;
          transmitScheduleStarted = true;
        }
      }

      if (!startupSequenceActive) {
        if (!transmitScheduleStarted) {
          lastTransmitMillis = currentMillis;
          transmitScheduleStarted = true;
        }

        while (currentMillis - lastTransmitMillis >= 10) {
          lastTransmitMillis += 10;
          transmit_message(0x10A, transmit10msCount);
          transmit_message(0x120, transmit10msCount);
          transmit_message(0x19A, transmit10msCount);

          if ((transmit10msCount % 10) == 0) {
            transmit_message(0x2B5, transmit10msCount / 10);
            transmit_message(0x2E0, transmit10msCount / 10);
            transmit_message(0x33A, transmit10msCount / 10);
            transmit_message(0x350, transmit10msCount / 10);
            transmit_message(0x2E5, transmit10msCount / 10);
            transmit_message(0x30A, transmit10msCount / 10);
            transmit_message(0x320, transmit10msCount / 10);
          }

          if ((transmit10msCount % 20) == 0) {
            transmit_message(0x2C0, transmit10msCount / 20);
            transmit_message(0x2D5, transmit10msCount / 20);
            transmit_message(0x2EA, transmit10msCount / 20);
            transmit_message(0x306, transmit10msCount / 20);
            transmit_message(0x308, transmit10msCount / 20);
            transmit_message(0x3B5, transmit10msCount / 20);
          }

          transmit10msCount++;
        }
      }
    }

    if (contactorStatus21A == CONTACTOR_STATUS_OPEN && closeTrafficAllowed && !automaticResetAttempted.load() &&
        request_uds_soft_reset()) {
      automaticResetAttempted.store(true);
      logging.println("EGMP: automatic soft reset queued");
    }

    // UDS PID polling and DTC handling
    transmit_uds_can(currentMillis);
  }
}

void KiaEGmpBattery::setup(void) {  // Performs one time setup at startup
  strncpy(datalayer.system.info.battery_protocol, Name, 63);
  datalayer.system.info.battery_protocol[63] = '\0';
  datalayer.system.status.battery_allows_contactor_closing = false;
  datalayer.battery.info.number_of_cells = 192;  // TODO: will vary depending on battery
  datalayer.battery.info.max_design_voltage_dV = MAX_PACK_VOLTAGE_DV;
  datalayer.battery.info.min_design_voltage_dV = MIN_PACK_VOLTAGE_DV;
  datalayer.battery.info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_MV;
  datalayer.battery.info.min_cell_voltage_mV = MIN_CELL_VOLTAGE_MV;
  datalayer.battery.info.max_cell_voltage_deviation_mV = MAX_CELL_DEVIATION_MV;
    // UDS: send requests to 0x7E4, accept replies from the BMS on 0x7EC. Also passing true to isFD
  setup_uds(0x7E4, 0x7EC, true);
  static const uint16_t pid_scan_list[] = {
      POLL_GROUP_1,
      // POLL_GROUP_2,
      // POLL_GROUP_3,
      // POLL_GROUP_4,
      POLL_GROUP_5,
      POLL_GROUP_6,
      POLL_GROUP_7,
      POLL_GROUP_8,
      // POLL_GROUP_A,
      // POLL_GROUP_B,
      // POLL_GROUP_C,
  };
  set_pid_scan_list(pid_scan_list, sizeof(pid_scan_list) / sizeof(pid_scan_list[0]));
}
