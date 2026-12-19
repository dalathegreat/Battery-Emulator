#include "FORD-MACH-E-BATTERY.h"
#include <Arduino.h>
#include "../battery/BATTERIES.h"
#include "../datalayer/datalayer.h"
#include "../devboard/utils/events.h"
#include "../devboard/utils/logging.h"

// Parses a reassembled UDS ReadDTCInformation reply out of dtc_buffer: a 3-byte header
// (59 02 <statusAvailabilityMask>) followed by 4 bytes per DTC, being a 3-byte code plus one status
// byte. Only the raw codes are stored here; the web renderer formats them into the 5-character
// Ford strings (P33D7, U1000) and looks their descriptions up in ford_machE_dtc.json.
void FordMachEBattery::parseDTCResponse() {
  const uint16_t DTC_HEADER_LEN = 3;

  dtc_read_in_progress = false;
  dtc_rx_active = false;
  datalayer.battery.dtc.dtc_last_read_millis = millis();

  if (dtc_rx_len < DTC_HEADER_LEN || dtc_buffer[0] != 0x59 || dtc_buffer[1] != 0x02) {
    datalayer.battery.dtc.dtc_read_failed = true;
    return;
  }

  uint16_t count = (dtc_rx_len - DTC_HEADER_LEN) / 4;
  if (count > DATALAYER_BATTERY_DTC_TYPE::MAX_DTC_COUNT) {
    count = DATALAYER_BATTERY_DTC_TYPE::MAX_DTC_COUNT;
  }

  for (uint16_t i = 0; i < count; i++) {
    uint16_t offset = DTC_HEADER_LEN + (i * 4);
    datalayer.battery.dtc.dtc_codes[i] = ((uint32_t)dtc_buffer[offset] << 16) |
                                         ((uint32_t)dtc_buffer[offset + 1] << 8) | (uint32_t)dtc_buffer[offset + 2];
    datalayer.battery.dtc.dtc_status[i] = dtc_buffer[offset + 3];
  }

  datalayer.battery.dtc.dtc_count = count;
  datalayer.battery.dtc.dtc_read_failed = false;
}

void FordMachEBattery::update_values() {

  datalayer.battery.status.real_soc = battery_soc;

  if (pid_hvb_soh < 101) {
    datalayer.battery.status.soh_pptt = pid_hvb_soh * 100;
  } else if (pid_hvb_soh < 128) {
    datalayer.battery.status.soh_pptt = 10000;
  }

  datalayer.battery.status.voltage_dV = battery_voltage * 10;

  datalayer.battery.status.current_dA = -(battery_current * 2);

  datalayer.battery.status.remaining_capacity_Wh = static_cast<uint32_t>(
      (static_cast<double>(datalayer.battery.status.real_soc) / 10000) * datalayer.battery.info.total_capacity_Wh);

  if (user_selected_use_estimated_charge_limits) {  //Some packs are locked to 0A all the time (not sure why still) so we need to use user set limits instead of battery reported limits
    datalayer.battery.status.max_charge_power_W = datalayer.battery.status.override_charge_power_W;

    datalayer.battery.status.max_discharge_power_W = datalayer.battery.status.override_discharge_power_W;
  } else {  //Use limits sent by battery
    datalayer.battery.status.max_discharge_power_W =
        (discharge_current_allowed * datalayer.battery.status.voltage_dV) / 100;

    datalayer.battery.status.max_charge_power_W = (charge_current_allowed * datalayer.battery.status.voltage_dV) / 100;
  }

  maximum_cellvoltage_mV = datalayer.battery.status.cell_voltages_mV[0];
  minimum_cellvoltage_mV = datalayer.battery.status.cell_voltages_mV[0];

  // Loop through the array to find min and max cellvoltages, ignoring 0 values
  for (uint8_t i = 0; i < datalayer.battery.info.number_of_cells; i++) {
    if (datalayer.battery.status.cell_voltages_mV[i] > 1000) {  // Ignore unavailable values
      if (datalayer.battery.status.cell_voltages_mV[i] < minimum_cellvoltage_mV) {
        minimum_cellvoltage_mV = datalayer.battery.status.cell_voltages_mV[i];
      }
      if (datalayer.battery.status.cell_voltages_mV[i] > maximum_cellvoltage_mV) {
        maximum_cellvoltage_mV = datalayer.battery.status.cell_voltages_mV[i];
      }
    }
  }

  if (maximum_cellvoltage_mV > 0) {
    datalayer.battery.status.cell_max_voltage_mV = maximum_cellvoltage_mV;
  }

  if (minimum_cellvoltage_mV > 0) {
    datalayer.battery.status.cell_min_voltage_mV = minimum_cellvoltage_mV;
  }

  // Initialize highest and lowest to the first element
  maximum_temperature = cell_temperature[0];
  minimum_temperature = cell_temperature[0];

  // Iterate through the array to find the highest and lowest values
  for (uint8_t i = 1; i < 6; ++i) {
    if (cell_temperature[i] > maximum_temperature) {
      maximum_temperature = cell_temperature[i];
    }
    if (cell_temperature[i] < minimum_temperature) {
      minimum_temperature = cell_temperature[i];
    }
  }
  datalayer.battery.status.temperature_min_dC = minimum_temperature * 10;

  datalayer.battery.status.temperature_max_dC = maximum_temperature * 10;

  // Loop through the array to find how many cellvoltages we have
  // We should get either 90/94/96/108
  for (uint8_t i = 0; i < MAX_AMOUNT_CELLS; i++) {
    if (datalayer.battery.status.cell_voltages_mV[i] > 1000) {  //If we have a valid cellvoltage measurement
      datalayer.battery.info.number_of_cells = i + 1;           //Set amount of cells to that amount
    }
  }

  if (datalayer.battery.info.number_of_cells == 90) {  //NMC
    datalayer.battery.info.total_capacity_Wh = MAX_CAPACITY_90S_WH;
    datalayer.battery.info.max_design_voltage_dV = MAX_PACK_VOLTAGE_90S_DV;
    datalayer.battery.info.min_design_voltage_dV = MIN_PACK_VOLTAGE_90S_DV;
  } else if (datalayer.battery.info.number_of_cells == 96) {  //75.7 kWh NMC LGES
    datalayer.battery.info.total_capacity_Wh = MAX_CAPACITY_96S_WH;
    datalayer.battery.info.max_design_voltage_dV = MAX_PACK_VOLTAGE_96S_DV;
    datalayer.battery.info.min_design_voltage_dV = MIN_PACK_VOLTAGE_96S_DV;
  } else if (datalayer.battery.info.number_of_cells == 94) {  //98.8 kWh NMC LGES
    datalayer.battery.info.total_capacity_Wh = MAX_CAPACITY_94S_WH;
    datalayer.battery.info.max_design_voltage_dV = MAX_PACK_VOLTAGE_94S_DV;
    datalayer.battery.info.min_design_voltage_dV = MIN_PACK_VOLTAGE_94S_DV;
  } else if (datalayer.battery.info.number_of_cells == 108) {  //78.2 kWh LFP CATL
    datalayer.battery.info.chemistry = LFP;
    datalayer.battery.info.total_capacity_Wh = MAX_CAPACITY_108S_WH;
    datalayer.battery.info.max_design_voltage_dV = MAX_PACK_VOLTAGE_108S_DV;
    datalayer.battery.info.min_design_voltage_dV = MIN_PACK_VOLTAGE_108S_DV;
    datalayer.battery.info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_LFP_MV;
  }
  // Until the count matches a known pack the pack type is a guess: safety.cpp blocks charging meanwhile,
  // unless the user selected the chemistry explicitly in the settings
  const uint8_t cells = datalayer.battery.info.number_of_cells;
  datalayer.battery.info.chemistry_pending =
      !(cells == 90 || cells == 94 || cells == 96 || cells == 108) && !battery_chemistry_explicitly_selected();

  // Check vehicle specific safeties
  if (polled_12V < 11800) {
    set_event(EVENT_12V_LOW, 0, battery_index);
  }

  //Update More Battery Info page
  datalayer_extended.fordMachE.pid_hvb_temp = pid_hvb_temp;
  datalayer_extended.fordMachE.pid_hvb_voltage = pid_hvb_voltage;
  datalayer_extended.fordMachE.pid_hvb_soc = pid_hvb_soc;
  datalayer_extended.fordMachE.pid_hvb_soh = pid_hvb_soh;
  datalayer_extended.fordMachE.pid_hvb_contactor_status = pid_hvb_contactor_status;
  datalayer_extended.fordMachE.pid_hvb_contactor_positive_leak_voltage = pid_hvb_contactor_positive_leak_voltage;
  datalayer_extended.fordMachE.pid_hvb_contactor_negative_leak_voltage = pid_hvb_contactor_negative_leak_voltage;
  datalayer_extended.fordMachE.pid_hvb_contactor_positive_voltage = pid_hvb_contactor_positive_voltage;
  datalayer_extended.fordMachE.pid_hvb_contactor_negative_voltage = pid_hvb_contactor_negative_voltage;
  datalayer_extended.fordMachE.pid_hvb_contactor_positive_bus_leak_resistance =
      pid_hvb_contactor_positive_bus_leak_resistance;
  datalayer_extended.fordMachE.pid_hvb_contactor_negative_bus_leak_resistance =
      pid_hvb_contactor_negative_bus_leak_resistance;
  datalayer_extended.fordMachE.pid_hvb_contactor_overall_leak_resistance = pid_hvb_contactor_overall_leak_resistance;
  datalayer_extended.fordMachE.pid_hvb_contactor_open_leak_resistance = pid_hvb_contactor_open_leak_resistance;
  datalayer_extended.fordMachE.pid_hvb_calendar_age_months = pid_hvb_calendar_age_months;
  datalayer_extended.fordMachE.pid_battery_capacity_ah = pid_battery_capacity_ah;
  datalayer_extended.fordMachE.pid_maintenance_rebalance_status = pid_maintenance_rebalance_status;
  datalayer_extended.fordMachE.pid_hvb_max_charge_current = pid_hvb_max_charge_current;

  // Perform diagnostic if user has requested it
  if (UserRequestDTCreset && !dtc_clear_in_progress) {
    UserRequestDTCreset = false;
    dtc_clear_in_progress = true;
    dtc_clear_millis = millis();
    transmit_can_frame(&FORD_DTC_RESET);
  }

  // Give up waiting for the erase acknowledgement. The previously read list is deliberately left
  // untouched here: an unconfirmed erase is not evidence that the codes are gone.
  if (dtc_clear_in_progress && (millis() - dtc_clear_millis > DTC_TIMEOUT_MS)) {
    dtc_clear_in_progress = false;
  }

  if (UserRequestDTCreadout && !dtc_read_in_progress) {
    UserRequestDTCreadout = false;
    dtc_read_in_progress = true;
    dtc_rx_active = false;
    dtc_rx_len = 0;
    dtc_rx_expected = 0;
    dtc_request_millis = millis();
    datalayer.battery.dtc.dtc_read_failed = false;
    transmit_can_frame(&FORD_READ_DTC);
  }

  // Give up if the BMS never completes the reply, so the page stops showing a pending read.
  if (dtc_read_in_progress && (millis() - dtc_request_millis > DTC_TIMEOUT_MS)) {
    dtc_read_in_progress = false;
    dtc_rx_active = false;
    datalayer.battery.dtc.dtc_read_failed = true;
    datalayer.battery.dtc.dtc_last_read_millis = millis();
  }
}

void FordMachEBattery::handle_incoming_can_frame(CAN_frame rx_frame) {
  switch (rx_frame.ID) {  //These frames are transmitted by the battery
    case 0x07a:           //10ms
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      battery_voltage = (((rx_frame.data.u8[2] & 0x03) << 8) | rx_frame.data.u8[3]) / 2;
      break;
    case 0x07b:  //10ms
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      battery_current = (rx_frame.data.u8[0] << 8) | rx_frame.data.u8[1];
      break;
    case 0x073:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x24b:  //100ms
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x24c:  //100ms
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      battery_soc = (rx_frame.data.u8[3] << 8) | rx_frame.data.u8[4];
      display_soc = rx_frame.data.u8[6] / 2;
      break;
    case 0x24d:  //100ms
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      //charge_power_cand2 = rx_frame.data.u8[0] << 8 | rx_frame.data.u8[1];
      //discharge_power_cand2 = rx_frame.data.u8[2] << 8 | rx_frame.data.u8[3];
      break;
    case 0x24e:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x24f:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x286:
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      charge_current_allowed = rx_frame.data.u8[0] << 8 | rx_frame.data.u8[1];
      discharge_current_allowed = rx_frame.data.u8[2] << 8 | rx_frame.data.u8[3];
      break;
    case 0x2e4:  //100ms
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x444:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x458:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x47d:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      battery_soh = rx_frame.data.u8[1];  //Not correct!
      break;
    case 0x490:  //1s Cellvoltages
    case 0x491:
    case 0x492:
    case 0x493:
    case 0x494:
    case 0x495:
    case 0x496:
    case 0x497:
    case 0x498:
    case 0x499:
    case 0x49a:
    case 0x49b:
    case 0x49c:
    case 0x49d:
    case 0x49e:
    case 0x49f:
    case 0x4a0:
    case 0x4a1:
    case 0x4a2: {
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;

      const uint8_t start_index = (rx_frame.ID - 0x490) * 5;

      // Process 5 cells per message
      for (uint8_t i = 0; i < 5; i++) {
        uint16_t voltage = 0;

        if (i == 0) {
          voltage = (rx_frame.data.u8[0] << 4) | (rx_frame.data.u8[1] >> 4);
        } else if (i == 1) {
          voltage = ((rx_frame.data.u8[1] & 0x0F) << 8) | rx_frame.data.u8[2];
        } else if (i == 2) {
          voltage = (rx_frame.data.u8[3] << 4) | (rx_frame.data.u8[4] >> 4);
        } else if (i == 3) {
          voltage = ((rx_frame.data.u8[4] & 0x0F) << 8) | rx_frame.data.u8[5];
        } else if (i == 4) {
          voltage = (rx_frame.data.u8[6] << 4) | (rx_frame.data.u8[7] >> 4);
        }

        if (voltage == 0xFFE) {
          //Voltage measurement is unavailable (Happens on 90/94S battery on last message)
        } else {
          //Voltage measurement is available
          datalayer.battery.status.cell_voltages_mV[start_index + i] = voltage + 1000;
        }
      }
      break;
    }
    case 0x4a3:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      if ((rx_frame.data.u8[0] == 0xFF) && (rx_frame.data.u8[1] == 0xE0)) {
        //Do nothing, no voltage here (for instance on 90/94S battery)
      } else {  //96th voltage resides in this frame
        datalayer.battery.status.cell_voltages_mV[95] =
            ((rx_frame.data.u8[0] << 4) | (rx_frame.data.u8[1] >> 4)) + 1000;
      }

      //Celltemperatures
      cell_temperature[0] = ((rx_frame.data.u8[2] - CELL_TEMPERATURE_OFFSET) / 2);
      cell_temperature[1] = ((rx_frame.data.u8[3] - CELL_TEMPERATURE_OFFSET) / 2);
      cell_temperature[2] = ((rx_frame.data.u8[4] - CELL_TEMPERATURE_OFFSET) / 2);
      cell_temperature[3] = ((rx_frame.data.u8[5] - CELL_TEMPERATURE_OFFSET) / 2);
      cell_temperature[4] = ((rx_frame.data.u8[6] - CELL_TEMPERATURE_OFFSET) / 2);
      cell_temperature[5] = ((rx_frame.data.u8[7] - CELL_TEMPERATURE_OFFSET) / 2);
      break;
    case 0x4a4:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      //Some batteries have more celltemps here, (LFP 90S), but not the 108S
      //celltemp6 = rx_frame.data.u8[0]
      //celltemp7 = rx_frame.data.u8[1]
      //celltemp8 = rx_frame.data.u8[2]
      //celltemp9 = rx_frame.data.u8[3]
      break;
    case 0x4a5:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      //Some batteries have more info here, unknown content
      break;
    case 0x4a7:  //1s
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      //Some batteries have more celltemps here
      //celltemp10 = rx_frame.data.u8[0]
      //celltemp11 = rx_frame.data.u8[1]
      //celltemp12 = rx_frame.data.u8[2]
      //celltemp13 = rx_frame.data.u8[3]
      //celltemp14 = rx_frame.data.u8[4]
      break;
    case 0x1BC:  //1s cellvoltages (only on 108S)
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      datalayer.battery.status.cell_voltages_mV[96] = ((rx_frame.data.u8[0] << 4) | (rx_frame.data.u8[1] >> 4)) + 1000;
      datalayer.battery.status.cell_voltages_mV[97] = ((rx_frame.data.u8[2] << 4) | (rx_frame.data.u8[3] >> 4)) + 1000;
      break;
    case 0x1BD:  //1s cellvoltages (only on 108S)
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      datalayer.battery.status.cell_voltages_mV[98] = ((rx_frame.data.u8[0] << 4) | (rx_frame.data.u8[1] >> 4)) + 1000;
      datalayer.battery.status.cell_voltages_mV[99] =
          (((rx_frame.data.u8[1] & 0x0F) << 8) | rx_frame.data.u8[2]) + 1000;
      datalayer.battery.status.cell_voltages_mV[100] = ((rx_frame.data.u8[3] << 4) | (rx_frame.data.u8[4] >> 4)) + 1000;
      datalayer.battery.status.cell_voltages_mV[101] =
          (((rx_frame.data.u8[4] & 0x0F) << 8) | rx_frame.data.u8[5]) + 1000;
      datalayer.battery.status.cell_voltages_mV[102] = ((rx_frame.data.u8[6] << 4) | (rx_frame.data.u8[7] >> 4)) + 1000;
      break;
    case 0x1BE:  //1s cellvoltages (only on 108S)
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      datalayer.battery.status.cell_voltages_mV[103] = ((rx_frame.data.u8[0] << 4) | (rx_frame.data.u8[1] >> 4)) + 1000;
      datalayer.battery.status.cell_voltages_mV[104] =
          (((rx_frame.data.u8[1] & 0x0F) << 8) | rx_frame.data.u8[2]) + 1000;
      datalayer.battery.status.cell_voltages_mV[105] = ((rx_frame.data.u8[3] << 4) | (rx_frame.data.u8[4] >> 4)) + 1000;
      datalayer.battery.status.cell_voltages_mV[106] =
          (((rx_frame.data.u8[4] & 0x0F) << 8) | rx_frame.data.u8[5]) + 1000;
      datalayer.battery.status.cell_voltages_mV[107] = ((rx_frame.data.u8[6] << 4) | (rx_frame.data.u8[7] >> 4)) + 1000;
      break;
    case 0x46f:  //100ms
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x7EC:  //OBD2 diag reply from BMS (Replies to both 7DF and 7E4)

      // ClearDiagnosticInformation is acknowledged with a single-frame 54. Only then are the stored
      // codes known to be gone. The read timestamp is reset too, so the page goes back to
      // "not read yet": an erase says nothing about what the BMS will report from here on.
      if (dtc_clear_in_progress && rx_frame.data.u8[0] == 0x01 && rx_frame.data.u8[1] == 0x54) {
        dtc_clear_in_progress = false;
        datalayer.battery.dtc.dtc_count = 0;
        datalayer.battery.dtc.dtc_read_failed = false;
        datalayer.battery.dtc.dtc_last_read_millis = 0;
        break;
      }

      // A DTC readout answers on 0x7EC just like the group polling below, and its first frame would
      // otherwise be mistaken for polling data. Intercept it while a read is in
      // flight. The 0x59 service reply byte is what tells the two apart: a group reply carries 0x61.
      if (dtc_read_in_progress) {
        uint8_t pci = rx_frame.data.u8[0] & 0xF0;

        if (pci == 0x00 && rx_frame.data.u8[1] == 0x59) {  //Single frame: reply fits in one message
          dtc_rx_len = rx_frame.data.u8[0] & 0x0F;
          if (dtc_rx_len > 7) {
            dtc_rx_len = 7;
          }
          for (uint8_t i = 0; i < dtc_rx_len; i++) {
            dtc_buffer[i] = rx_frame.data.u8[1 + i];
          }
          parseDTCResponse();
          break;
        }

        if (pci == 0x10 && rx_frame.data.u8[2] == 0x59) {  //First frame of a multi-frame reply
          dtc_rx_expected = ((rx_frame.data.u8[0] & 0x0F) << 8) | rx_frame.data.u8[1];
          if (dtc_rx_expected > DTC_BUFFER_SIZE) {
            dtc_rx_expected = DTC_BUFFER_SIZE;  //More codes than we can store, keep the first ones
          }
          dtc_rx_len = 0;
          for (uint8_t i = 2; i < 8 && dtc_rx_len < dtc_rx_expected; i++) {
            dtc_buffer[dtc_rx_len++] = rx_frame.data.u8[i];
          }
          dtc_rx_active = true;
          transmit_can_frame(&FORD_ACK_FRAME);  //Flow control, ask for the rest
          break;
        }

        if (dtc_rx_active && pci == 0x20) {  //Consecutive frame
          for (uint8_t i = 1; i < 8 && dtc_rx_len < dtc_rx_expected; i++) {
            dtc_buffer[dtc_rx_len++] = rx_frame.data.u8[i];
          }
          if (dtc_rx_len >= dtc_rx_expected) {
            parseDTCResponse();
          } else {
            transmit_can_frame(&FORD_ACK_FRAME);
          }
          break;
        }

        if (rx_frame.data.u8[1] == 0x7F && rx_frame.data.u8[2] == 0x19) {  //Request rejected by BMS
          dtc_read_in_progress = false;
          dtc_rx_active = false;
          datalayer.battery.dtc.dtc_read_failed = true;
          datalayer.battery.dtc.dtc_last_read_millis = millis();
          break;
        }
      }

      if (rx_frame.data.u8[0] < 0x10) {  //One line response
        incoming_poll = (rx_frame.data.u8[2] << 8) | rx_frame.data.u8[3];
      }

      if (rx_frame.data.u8[0] == 0x10) {  //Multiframe response, send ACK
        //transmit_can_frame(&FORD_PID_ACK); //Not seen yet
        //incoming_poll = (rx_frame.data.u8[3] << 8) | rx_frame.data.u8[4];
      }

      switch (incoming_poll) {
        case 0x142:  //12V battery
          polled_12V = (rx_frame.data.u8[3] << 8) | rx_frame.data.u8[4];
          break;
        case PID_HVB_TEMP:
          pid_hvb_temp = rx_frame.data.u8[4] - 50;
          break;
        case PID_HVB_SOC:
          pid_hvb_soc = ((rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5]) * 2;
          break;
        case PID_HVB_CONTACTOR_STATUS:
          pid_hvb_contactor_status = (rx_frame.data.u8[4] << 24) | (rx_frame.data.u8[5] << 16) |
                                     (rx_frame.data.u8[6] << 8) | rx_frame.data.u8[7];
          break;
        case PID_HVB_CONTACTOR_POSITIVE_LEAK_VOLTAGE:
          pid_hvb_contactor_positive_leak_voltage = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CONTACTOR_NEGATIVE_LEAK_VOLTAGE:
          pid_hvb_contactor_negative_leak_voltage = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CONTACTOR_POSITIVE_VOLTAGE:
          pid_hvb_contactor_positive_voltage = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CONTACTOR_NEGATIVE_VOLTAGE:
          pid_hvb_contactor_negative_voltage = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CONTACTOR_POSITIVE_BUS_LEAK_RESISTANCE:
          pid_hvb_contactor_positive_bus_leak_resistance = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CONTACTOR_NEGATIVE_BUS_LEAK_RESISTANCE:
          pid_hvb_contactor_negative_bus_leak_resistance = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CONTACTOR_OVERALL_LEAK_RESISTANCE:
          pid_hvb_contactor_overall_leak_resistance = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CONTACTOR_OPEN_LEAK_RESISTANCE:
          pid_hvb_contactor_open_leak_resistance = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_ETE:
          pid_hvb_ete = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CURRENT:
          break;
        case PID_CHARGER_POWER_LIMIT:
          break;
        case PID_HVB_SOH:
          if (rx_frame.data.u8[4] > 0) {
            pid_hvb_soh = rx_frame.data.u8[4] / 2;
          }
          break;
        case PID_HVB_VOLTAGE:
          pid_hvb_voltage = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CHARGE_VOLTAGE_REQUESTED:
          break;
        case PID_HVB_SOC_D:
          break;
        case PID_HVB_MAX_CHARGE_CURRENT:
          pid_hvb_max_charge_current = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_HVB_CHARGE_CURRENT_REQUESTED:
          break;
        case PID_GEAR_COMMANDED:
          break;
        case PID_KEY_STATE:
          //0x0E = Error
          break;
        case PID_CHARGE_PLUG:
          break;
        case PID_CHARGER_OUTPUT_VOLTAGE:
          break;
        case PID_CHARGER_STATUS:
          break;
        case PID_CHARGER_OUTPUT_CURRENT_MEASURED:
          break;
        case PID_EVSE_TYPE:
          break;
        case PID_CHARGER_MAX_POWER:
          break;
        case PID_CHARGING_STATUS:
          break;
        case PID_CHARGER_INPUT_POWER_AVAILABLE:
          break;
        case PID_TIME:
          break;
        case PID_LORES_ODOMETER:
          break;
        case PID_ENGINE_RUNTIME:
          break;
        case PID_HVB_CALENDAR_AGE_MONTHS:
          pid_hvb_calendar_age_months = ((rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5]) / 2;
          break;
        case PID_BATTERY_CAPACITY:
          pid_battery_capacity_ah = (rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5];
          break;
        case PID_MAINTENANCE_REBALANCE_STATUS:
          pid_maintenance_rebalance_status = rx_frame.data.u8[4];
          break;
        default:
          break;
      }

      break;
    default:
      break;
  }
}

void FordMachEBattery::transmit_can(unsigned long currentMillis) {
  // Send 20ms CAN Message
  if (currentMillis - previousMillis20 >= INTERVAL_20_MS) {
    previousMillis20 = currentMillis;

    if (datalayer.system.status.system_status == FAULT) {
      FORD_25B.data.u8[2] = 0x01;
    } else {
      FORD_25B.data.u8[2] = 0x09;
    }

    transmit_can_frame(&FORD_25B);  //Contactor control

    //transmit_can_frame(&FORD_217);  //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_442);  //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_48F);  //Confirmed does NOT help reduce amount of DTCs
  }

  // Send 30ms CAN Message
  if (currentMillis - previousMillis30 >= INTERVAL_30_MS) {
    previousMillis30 = currentMillis;

    /*
    counter_30ms = (counter_30ms + 1) % 16;  // cycles 0-15

    // Byte 2: upper nibble = 0xF, lower nibble = (0xF - counter_10ms) % 16
    FORD_7D.data.u8[2] = 0xF0 | ((0xF - counter_30ms) & 0x0F);
    // Byte 3: upper nibble = counter_10ms, lower nibble = 0x0
    FORD_7D.data.u8[3] = (counter_30ms << 4) & 0xF0;

    // Byte 0: starts at 0xC0 and increments by 4 each step, wraps every 16 steps
    FORD_204.data.u8[0] = 0xC0 + (counter_30ms * 4);
    // Byte 5: starts at 0xFC and decrements by 1 each step, wraps every 16 steps
    FORD_204.data.u8[5] = 0xFC - counter_30ms;

    // Byte 4: upper nibble = counter_10ms, lower nibble = 0x0
    FORD_4B0.data.u8[4] = (counter_30ms << 4) & 0xF0;
    // Byte 7: upper nibble = 0xF, lower nibble = (0xF - counter_10ms) % 16
    FORD_4B0.data.u8[7] = 0xF0 | ((0xF - counter_30ms) & 0x0F);

    // Byte 2: starts at 0xC0 and increments by 4 each step, wraps every 16 steps
    FORD_415.data.u8[2] = 0xC0 + (counter_30ms * 4);
    // Byte 3: starts at 0xFC and decrements by 1 each step, wraps every 16 steps
    FORD_415.data.u8[3] = 0xFC - counter_30ms;

    //TODO: handle FORD_4C properly very odd looping

    counter_8_30ms = (counter_8_30ms + 1) % 8;  // cycles 0-7 (8 values before wrap)

    // Byte 6: counts up by 2 each step (0, 2, 4, 6, 8, 10, 12, 14)
    FORD_200.data.u8[6] = counter_8_30ms * 2;

    // Byte 7: counts down by 2 each step, maintaining byte6 + byte7 = 0x7F
    FORD_200.data.u8[7] = 0x7F - (counter_8_30ms * 2);

    */

    //transmit_can_frame(&FORD_77); //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_47); //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_48); //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_7D); //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_200); //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_204); //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_415); //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_4B0); //Confirmed does NOT help reduce amount of DTCs

    transmit_can_frame(&FORD_167);  //Some code here removes one DTC (P1A42 Propulsion System Status Signal Performance)
    transmit_can_frame(&FORD_230);  //Some code here removes one DTC (P1A42 Propulsion System Status Signal Performance)
    transmit_can_frame(&FORD_7F);   //Some code here removes one DTC (P1A42 Propulsion System Status Signal Performance)
    transmit_can_frame(&FORD_165);  //Some code here removes one DTC (P1A42 Propulsion System Status Signal Performance)
    transmit_can_frame(&FORD_7E);   //Some code here removes one DTC (P1A42 Propulsion System Status Signal Performance)
    transmit_can_frame(&FORD_4C);   //Some code here removes one DTC (P1A42 Propulsion System Status Signal Performance)
  }
  // Send 50ms CAN Message
  if (currentMillis - previousMillis50 >= INTERVAL_50_MS) {
    previousMillis50 = currentMillis;
    //transmit_can_frame(&FORD_42C);  //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_42F);  //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_43D);  //Confirmed does NOT help reduce amount of DTCs
  }

  // Send 100ms CAN Message
  if (currentMillis - previousMillis100 >= INTERVAL_100_MS) {
    previousMillis100 = currentMillis;

    transmit_can_frame(&FORD_185);  // Required to close contactors

    //FORD_5A.data.u8
    //transmit_can_frame(&FORD_5A);

    //transmit_can_frame(&FORD_12F);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_203);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_332);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_333);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_42B);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_2EC);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_156);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_166);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_175);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_178);//Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_176);//Confirmed does NOT help reduce amount of DTCs
  }

  // Send 250ms CAN Message
  if (currentMillis - previousMillis250 >= INTERVAL_250_MS) {
    previousMillis250 = currentMillis;

    //transmit_can_frame(&FORD_PID_REQUEST_7DF); 12V battery voltage request

    // Update current poll from the array
    currentpoll = poll_commands[poll_index];
    poll_index = (poll_index + 1) % 36;

    FORD_PID_REQUEST_7E4.data.u8[2] = (uint8_t)((currentpoll & 0xFF00) >> 8);
    FORD_PID_REQUEST_7E4.data.u8[3] = (uint8_t)(currentpoll & 0x00FF);

    if (!dtc_read_in_progress) {
      transmit_can_frame(&FORD_PID_REQUEST_7E4);
    }
  }

  // Send 1s CAN Message
  if (currentMillis - previousMillis1000 >= INTERVAL_1_S) {
    previousMillis1000 = currentMillis;

    //transmit_can_frame(&FORD_3C3); //Confirmed does NOT help reduce amount of DTCs
    //transmit_can_frame(&FORD_581); //Confirmed does NOT help reduce amount of DTCs
  }
}

void FordMachEBattery::setup(void) {  // Performs one time setup at startup
  strncpy(datalayer.system.info.battery_protocol, Name, 63);
  datalayer.system.info.battery_protocol[63] = '\0';
  datalayer.battery.info.total_capacity_Wh = 88000;  //Start in 88kWh mode, update later
  datalayer.battery.info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_MV;
  datalayer.battery.info.min_cell_voltage_mV = MIN_CELL_VOLTAGE_MV;
  datalayer.battery.info.max_cell_voltage_deviation_mV = MAX_CELL_DEVIATION_MV;
  datalayer.battery.info.max_design_voltage_dV = MAX_PACK_VOLTAGE_96S_DV;  //Startup in extreme ends
  datalayer.battery.info.min_design_voltage_dV = MIN_PACK_VOLTAGE_90S_DV;
  datalayer.system.status.battery_allows_contactor_closing = true;
}
