#include "PYLON-BATTERY.h"
#include "../battery/BATTERIES.h"
#include "../communication/can/comm_can.h"
#include "../datalayer/datalayer.h"
#include "../datalayer/datalayer_extended.h"  //For "More battery info" webpage
#include "../devboard/utils/events.h"

/*Based on CAN-Bus-Protocol-Pylon-high-voltage-V1.26-20210903.pdf , which is the Pylontech 1.26 std */

void PylonBattery::update_values() {

  datalayer_battery->status.real_soc = (SOC * 100);  //increase SOC range from 0-100 -> 100.00

  datalayer_battery->status.soh_pptt = (SOH * 100);  //Increase decimals from 100% -> 100.00%

  datalayer_battery->status.voltage_dV = voltage_dV;  //value is *10 (3700 = 370.0)

  datalayer_battery->status.current_dA = current_dA;  //value is *10 (150 = 15.0) , invert the sign

  datalayer_battery->status.max_charge_power_W = current_dA_to_power_W(max_charge_current_dA, voltage_dV);

  datalayer_battery->status.max_discharge_power_W = current_dA_to_power_W(max_discharge_current_dA, voltage_dV);

  if (total_capacity_Wh > 0) {
    //real Data from Dyness battery (0x18FF9A6E) has priority
    datalayer_battery->info.total_capacity_Wh = total_capacity_Wh;
  } else if (capacity_from_7320_Wh > 0) {
    //Fallback: nominal capacity from system equipment info (0x7320), Ah * voltage level
    datalayer_battery->info.total_capacity_Wh = capacity_from_7320_Wh;
  }

  if (remaining_capacity_Wh > 0) {
    //real Data from Dyness battery
    datalayer_battery->status.remaining_capacity_Wh = remaining_capacity_Wh;
  } else {
    datalayer_battery->status.remaining_capacity_Wh = static_cast<uint32_t>(
        (static_cast<double>(datalayer_battery->status.real_soc) / 10000) * datalayer_battery->info.total_capacity_Wh);
  }
  // Update cell count if we've received individual cell data
  if (actual_cell_count > 0) {
    datalayer_battery->info.number_of_cells = actual_cell_count;
  }

  // Use Pylon / Dyness protocol min/max for alarms
  datalayer_battery->status.cell_max_voltage_mV = cellvoltage_max_mV;
  datalayer_battery->status.cell_min_voltage_mV = cellvoltage_min_mV;

  // Only populate cell voltages if we don't have individual cell data
  if (actual_cell_count == 0) {
    datalayer_battery->status.cell_voltages_mV[0] = cellvoltage_max_mV;
    datalayer_battery->status.cell_voltages_mV[1] = cellvoltage_min_mV;
  }

  datalayer_battery->status.temperature_min_dC = celltemperature_min_dC;

  datalayer_battery->status.temperature_max_dC = celltemperature_max_dC;

  // Expose the BMS-announced cutoffs on the battery info page
  extended_data.charge_cutoff_dV = charge_cutoff_voltage;
  extended_data.discharge_cutoff_dV = discharge_cutoff_voltage;

  // BMS cutoffs only define the design voltage when the user has not set explicit limits
  if (user_selected_max_pack_voltage_dV == 0) {
    datalayer_battery->info.max_design_voltage_dV = charge_cutoff_voltage;
  }
  if (user_selected_min_pack_voltage_dV == 0) {
    datalayer_battery->info.min_design_voltage_dV = discharge_cutoff_voltage;
  }
}

void PylonBattery::update_dyness_cell_count() {
  if (!dyness_hv_detected || dyness_reported_cell_count == 0) {
    return;
  }

  const uint8_t count = dyness_reported_cell_count;
  if (dyness_cell_count != 0 && dyness_cell_count != count) {
    memset(datalayer_battery->status.cell_voltages_mV, 0, sizeof(datalayer_battery->status.cell_voltages_mV));
    datalayer_battery->status.cell_balancing_status = {};
  }
  dyness_cell_count = count;
  actual_cell_count = count;
  datalayer_battery->info.number_of_cells = count;
}

void PylonBattery::handle_incoming_can_frame(CAN_frame rx_frame) {

  switch (rx_frame.ID) {
    case EMUS_BASE_ID: {
      // EMUS configuration frame containing cell count
      uint8_t cell_count = rx_frame.data.u8[7];
      if (dyness_cell_count == 0 && cell_count > 0 && cell_count <= MAX_CELLS) {
        actual_cell_count = cell_count;
      }
    } break;
    case 0x7310:  //System equipment info
    case 0x7311:
      //not sure if this is correct for Dyness Batteries
      hardware_version = rx_frame.data.u8[0];
      hardware_version_V = rx_frame.data.u8[2];
      hardware_version_R = rx_frame.data.u8[3];
      software_version_major = rx_frame.data.u8[4];
      software_version_minor = rx_frame.data.u8[5];
      break;
    case 0x7320:
    case 0x7321: {
      if (rx_frame.DLC < 8) {
        break;
      }
      battery_module_quantity = ((rx_frame.data.u8[1] << 8) | rx_frame.data.u8[0]);
      battery_modules_in_series = rx_frame.data.u8[2];
      cell_quantity_in_module = rx_frame.data.u8[3];
      // Dyness reports one stack here; the cell count is modules in series times cells per module.
      const uint16_t configured_cell_count =
          static_cast<uint16_t>(battery_modules_in_series) * cell_quantity_in_module;
      if (actual_cell_count == 0 && configured_cell_count > 0 && configured_cell_count <= MAX_CELLS) {
        actual_cell_count = static_cast<uint8_t>(configured_cell_count);
      }
      if (rx_frame.ID == 0x7320 && battery_modules_in_series >= 3 && battery_modules_in_series <= 15 &&
          cell_quantity_in_module == 16) {
        dyness_reported_cell_count = static_cast<uint8_t>(configured_cell_count);
        update_dyness_cell_count();
      }
      voltage_level = ((rx_frame.data.u8[5] << 8) | rx_frame.data.u8[4]);
      ah_number = ((rx_frame.data.u8[7] << 8) | rx_frame.data.u8[6]);
      capacity_from_7320_Wh = (uint32_t)ah_number * voltage_level;
      break;
    }
    case 0x5000 ... 0x53B0: {
      // Frames beyond 112 cells follow an extrapolated Stack100 ID sequence.
      if (((rx_frame.ID - 0x5000) & 0x0F) == 0 && rx_frame.DLC >= 8 &&
          (rx_frame.ID <= 0x51B0 || (dyness_hv_detected && dyness_cell_count > 0))) {
        const uint16_t frame_index = static_cast<uint16_t>((rx_frame.ID - 0x5000) >> 4);
        const uint16_t base_cell = frame_index * 4;
        const uint16_t cell_limit = dyness_hv_detected && dyness_cell_count > 0 ? dyness_cell_count : MAX_CELLS;
        if (base_cell + 3 < cell_limit && base_cell + 3 < MAX_AMOUNT_CELLS) {
          datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
          for (uint8_t i = 0; i < 4; i++) {
            const uint16_t cell_index = base_cell + i;
            datalayer_battery->status.cell_voltages_mV[cell_index] =
                static_cast<uint16_t>(rx_frame.data.u8[i * 2]) |
                (static_cast<uint16_t>(rx_frame.data.u8[i * 2 + 1]) << 8);
          }

          const uint16_t received_cell_count = base_cell + 4;
          if (dyness_cell_count == 0 && received_cell_count > actual_cell_count) {
            actual_cell_count = static_cast<uint8_t>(received_cell_count);
          }
          datalayer_battery->info.number_of_cells = actual_cell_count;
        }
      }
    } break;
    case 0x7330:
      manufacturer_name[0] = rx_frame.data.u8[0];
      manufacturer_name[1] = rx_frame.data.u8[1];
      manufacturer_name[2] = rx_frame.data.u8[2];
      manufacturer_name[3] = rx_frame.data.u8[3];
      manufacturer_name[4] = rx_frame.data.u8[4];
      manufacturer_name[5] = rx_frame.data.u8[5];
      manufacturer_name[6] = rx_frame.data.u8[6];
      manufacturer_name[7] = rx_frame.data.u8[7];
      break;
    case 0x7340:
      manufacturer_name[8] = rx_frame.data.u8[0];
      manufacturer_name[9] = rx_frame.data.u8[1];
      manufacturer_name[10] = rx_frame.data.u8[2];
      manufacturer_name[11] = rx_frame.data.u8[3];
      manufacturer_name[12] = rx_frame.data.u8[4];
      manufacturer_name[13] = rx_frame.data.u8[5];
      manufacturer_name[14] = rx_frame.data.u8[6];
      manufacturer_name[15] = rx_frame.data.u8[7];
      break;
    case 0x4210:
    case 0x4211:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      voltage_dV = ((rx_frame.data.u8[1] << 8) | rx_frame.data.u8[0]);
      current_dA = ((rx_frame.data.u8[3] << 8) | rx_frame.data.u8[2]) - 30000;
      BMS_temperature_dC = (((rx_frame.data.u8[5] << 8) | rx_frame.data.u8[4])) - 1000;
      SOC = rx_frame.data.u8[6];
      SOH = rx_frame.data.u8[7];
      break;
    case 0x4220:
    case 0x4221:
      charge_cutoff_voltage = ((rx_frame.data.u8[1] << 8) | rx_frame.data.u8[0]);
      discharge_cutoff_voltage = ((rx_frame.data.u8[3] << 8) | rx_frame.data.u8[2]);
      max_charge_current_dA = ((rx_frame.data.u8[5] << 8) | rx_frame.data.u8[4]) - 30000;
      // Some BMS (e.g. GCE) encode the discharge limit with a positive offset like the
      // charge limit, instead of the standard negative offset. abs() handles both.
      max_discharge_current_dA = abs((((rx_frame.data.u8[7] << 8) | rx_frame.data.u8[6]) - 30000));
      break;
    case 0x4230:
    case 0x4231:
      cellvoltage_max_mV = ((rx_frame.data.u8[1] << 8) | rx_frame.data.u8[0]);
      cellvoltage_min_mV = ((rx_frame.data.u8[3] << 8) | rx_frame.data.u8[2]);
      extended_data.cell_max_number = ((rx_frame.data.u8[5] << 8) | rx_frame.data.u8[4]);
      extended_data.cell_min_number = ((rx_frame.data.u8[7] << 8) | rx_frame.data.u8[6]);
      break;
    case 0x4240:
    case 0x4241:
      celltemperature_max_dC = ((rx_frame.data.u8[1] << 8) | rx_frame.data.u8[0]) - 1000;
      celltemperature_min_dC = ((rx_frame.data.u8[3] << 8) | rx_frame.data.u8[2]) - 1000;
      extended_data.temp_max_sensor = ((rx_frame.data.u8[5] << 8) | rx_frame.data.u8[4]);
      extended_data.temp_min_sensor = ((rx_frame.data.u8[7] << 8) | rx_frame.data.u8[6]);
      break;
    case 0x4250:
    case 0x4251:
      //Byte0 Basic Status
      //Byte1-2 Cycle Period
      //Byte3 Error
      //Byte4-5 Alarm
      //Byte6-7 Protection
      break;
    case 0x4260:
    case 0x4261:
      //Byte0-1 Module Max Voltage
      //Byte2-3 Module Min Voltage
      //Byte4-5 Module Max. Voltage Number
      //Byte6-7 Module Min. Voltage Number
      break;
    case 0x4270:
    case 0x4271:
      //Byte0-1 Module Max. Temperature
      //Byte2-3 Module Min. Temperature
      //Byte4-5 Module Max. Temperature Number
      //Byte6-7 Module Min. Temperature Number
      break;
    case 0x4280:
    case 0x4281:
      charge_forbidden = rx_frame.data.u8[0];
      discharge_forbidden = rx_frame.data.u8[1];
      break;
    case 0x4290:
    case 0x4291:
      break;
    case 0x42F0:
      if (rx_frame.ext_ID && !rx_frame.FD && rx_frame.DLC == 8) {
        const bool is_dyness_hv = memcmp(rx_frame.data.u8, "DynessHV", 8) == 0;
        if (is_dyness_hv) {
          dyness_hv_detected = true;
          update_dyness_cell_count();
        } else {
          if (dyness_hv_detected) {
            memset(datalayer_battery->status.cell_voltages_mV, 0, sizeof(datalayer_battery->status.cell_voltages_mV));
            datalayer_battery->status.cell_balancing_status = {};
            datalayer_battery->info.number_of_cells = 2;
            actual_cell_count = 0;
          }
          dyness_hv_detected = false;
          dyness_request_index = 0;
          dyness_reported_cell_count = 0;
          dyness_cell_count = 0;
        }
      }
      break;
    case 0x18FF9A6E:
      if (rx_frame.data.u8[0] == 0x03) {
        remaining_capacity_Wh = (uint32_t)((rx_frame.data.u8[4] << 8) | rx_frame.data.u8[3]) * 10;
        total_capacity_Wh = (uint32_t)((rx_frame.data.u8[6] << 8) | rx_frame.data.u8[5]) * 10;
      }
      break;
    case DYNESS_CELL_VOLTAGE_BASE_ID: {
      // Handle EMUS individual cell voltage
      uint8_t cell_start_voltage = rx_frame.data.u8[0] - 1;
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;  // Keep battery alive on cell data
      //three cells per message
      for (uint8_t i = 0; i < 3; i++) {
        uint8_t cell_index_voltage = cell_start_voltage + i;
        if (cell_index_voltage < MAX_CELLS && (actual_cell_count == 0 || cell_index_voltage < actual_cell_count)) {
          //start with the second byte and advance by 2 bytes for each cell (3 cells per message)
          int16_t cell_voltage = (int8_t)rx_frame.data.u8[(i * 2) + 1];
          // int8_t is correct between 2880mV and 3520mV, but above 3520mV the byte will overflow and will show the wrong value.
          // To avoid the overflow at 3520mV, we look at the minimum cell voltage and if it is above 3200mV, we use the unsigned value instead of the signed value
          if (cellvoltage_min_mV > 3200) {
            //Most likely there is a more elegant way to do this, but this works for now and ensures we get accurate voltages
            cell_voltage = (uint8_t)rx_frame.data.u8[(i * 2) + 1];
          }

          // Cell voltage: 3200mV base + (byte value × 2.5mV)
          datalayer_battery->status.cell_voltages_mV[cell_index_voltage] = 3200 + cell_voltage * 2.5;
        }
      }
    } break;
    case PYLON_CELL_VOLTAGE_BASE_ID ...(PYLON_CELL_VOLTAGE_BASE_ID + 31): {
      // Handle EMUS individual cell voltage messages (0x19B50100-0x19B5011F)
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;  // Keep battery alive on cell data
      uint8_t group = rx_frame.ID - PYLON_CELL_VOLTAGE_BASE_ID;
      uint8_t cell_start = group * 8;

      for (uint8_t i = 0; i < 8; i++) {
        uint8_t cell_index = cell_start + i;
        if (cell_index < MAX_CELLS && (actual_cell_count == 0 || cell_index < actual_cell_count)) {
          // Cell voltage: 2000mV base + (byte value × 10mV)
          uint16_t cell_voltage = 2000 + (rx_frame.data.u8[i] * 10);
          // Only update if voltage is in valid range (2500-4200mV)
          if (cell_voltage >= 2500 && cell_voltage <= 4200) {
            uint16_t current_voltage = datalayer_battery->status.cell_voltages_mV[cell_index];
            // Reject sudden large changes (>1000mV)
            if (current_voltage == 0 || abs((int)cell_voltage - (int)current_voltage) <= 1000) {
              datalayer_battery->status.cell_voltages_mV[cell_index] = cell_voltage;
            }
          }
        }
      }
    } break;
    case PYLON_CELL_BALANCING_BASE_ID ...(PYLON_CELL_BALANCING_BASE_ID + 31): {
      // Handle EMUS individual cell balancing status messages (0x19B50300-0x19B5031F)
      uint8_t group = rx_frame.ID - PYLON_CELL_BALANCING_BASE_ID;
      uint8_t cell_start = group * 8;

      for (uint8_t i = 0; i < 8; i++) {
        uint8_t cell_index = cell_start + i;
        if (cell_index < MAX_CELLS && (actual_cell_count == 0 || cell_index < actual_cell_count)) {
          datalayer_battery->status.cell_balancing_status.set(cell_index, rx_frame.data.u8[i] > 0);
        }
      }
    } break;
      //default:
      //nothing to do
  }
}

void PylonBattery::transmit_can(unsigned long currentMillis) {
  // Send 1s CAN Message
  if (currentMillis - previousMillis1000 >= INTERVAL_1_S) {
    previousMillis1000 = currentMillis;

    // Contactor control via the standard PCS commands (Pylon/Asgoft protocol V1.17, chapter 2):
    //   0x8200 byte0: 0x55 = goto sleep (battery opens its own main contactor), 0xAA = stay awake
    //   0x8210 byte0 = 0xAA charge enable, byte1 = 0xAA discharge enable. Either one makes the
    //   battery (re)close the main contactor if it was opened by under-/over-voltage protection.
    // "Open Contactors" / the equipment-stop button sets equipment_stop_active; honor it by sleeping
    // the pack. Otherwise stay awake and only request closing once the inverter side is ready
    // (boot-gate + precharge), which gives a clean, BMS-sequenced connect.
    if (datalayer.system.info.equipment_stop_active) {
      PYLON_8200.data.u8[0] = 0x55;  // Goto sleep -> battery opens main contactor
      PYLON_8210.data.u8[0] = 0x00;  // no charge
      PYLON_8210.data.u8[1] = 0x00;  // no discharge
    } else {
      PYLON_8200.data.u8[0] = 0xAA;  // Quit sleep / stay awake
      // Mirror the contactor-close gate used by the other CAN batteries (e.g. BYD Atto 3):
      // only request closing when the inverter allows it AND the emulator is not in a FAULT state.
      const bool connect =
          datalayer.system.status.inverter_allows_contactor_closing && datalayer.system.status.system_status != FAULT;
      PYLON_8210.data.u8[0] = connect ? 0xAA : 0x00;  // charge command / enable
      PYLON_8210.data.u8[1] = connect ? 0xAA : 0x00;  // discharge command / enable
    }

    transmit_can_frame(&PYLON_3010);  // Heartbeat
    transmit_can_frame(&PYLON_4200);  // Ensemble OR System equipment info, depends on frame0
    transmit_can_frame(&PYLON_8200);  // Control device quit sleep status
    transmit_can_frame(&PYLON_8210);  // Charge command

    //transmit_can_frame(&PYLON_8240);  // Emergency Charge command
    //TODO: Implement? This message can be used to force battery on for 5 minutes, ignoring ext comm errors

    mux = (mux + 1) % 3;  // mux cycles between 0-1-2-0-1...
    PYLON_4200.data.u8[0] = mux;
    /*00 Request Ensamble Information (Battery will respond 0x42XX messages)
    01 Request Cellvoltages (Battery will respond 0x5XXX messages)
    02 Request System equipment info (Battery will respond 0x73XX messages)*/

    // Start a sequence every 30 seconds; send one request per 1-second tick.
    if (dyness_hv_detected &&
        (dyness_request_index > 0 || currentMillis - previousMillisDynessRequests >= 30UL * INTERVAL_1_S)) {
      static constexpr uint32_t request_ids[] = {0x18FF9701, 0x18FF9702, 0x18FF9801, 0x18FF9802};
      if (dyness_request_index == 0) {
        previousMillisDynessRequests = currentMillis;
      }
      CAN_frame request = {.FD = false,
                           .ext_ID = true,
                           .DLC = 1,
                           .ID = request_ids[dyness_request_index],
                           .data = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
      transmit_can_frame(&request);
      dyness_request_index = (dyness_request_index + 1) % 4;
    }
  }

  // Poll for individual cell voltages every 5 seconds
  if (currentMillis - previousMillis5000 >= INTERVAL_5_S) {
    previousMillis5000 = currentMillis;

    // Request cell voltage data from EMUS BMS
    transmit_can_frame(&EMUS_CELL_VOLTAGE_REQUEST);
    // Request cell balancing status from EMUS BMS
    transmit_can_frame(&EMUS_CELL_BALANCING_REQUEST);
  }
}

void PylonBattery::setup(void) {  // Performs one time setup at startup
  strncpy(datalayer.system.info.battery_protocol, "Pylon / Dyness compatible battery", 63);
  datalayer.system.info.battery_protocol[63] = '\0';
  datalayer_battery->info.number_of_cells = 2;
  if (user_selected_max_pack_voltage_dV > 0) {
    datalayer_battery->info.max_design_voltage_dV = user_selected_max_pack_voltage_dV;
  }
  if (user_selected_min_pack_voltage_dV > 0) {
    datalayer_battery->info.min_design_voltage_dV = user_selected_min_pack_voltage_dV;
  }
  if (user_selected_max_cell_voltage_mV > 0) {
    datalayer_battery->info.max_cell_voltage_mV = user_selected_max_cell_voltage_mV;
  }
  if (user_selected_min_cell_voltage_mV > 0) {
    datalayer_battery->info.min_cell_voltage_mV = user_selected_min_cell_voltage_mV;
  }
  datalayer_battery->info.max_cell_voltage_deviation_mV = MAX_CELL_DEVIATION_MV;

  if (allows_contactor_closing) {
    *allows_contactor_closing = true;
  }
}
