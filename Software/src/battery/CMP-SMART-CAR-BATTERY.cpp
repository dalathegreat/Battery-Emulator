#include "CMP-SMART-CAR-BATTERY.h"
#include <Arduino.h>
#include "../communication/can/comm_can.h"
#include "../datalayer/datalayer.h"
#include "../devboard/hal/io_pins.h"
#include "../devboard/utils/common_functions.h"
#include "../devboard/utils/events.h"

void CmpSmartCarBattery::update_values() {
  if (datalayer.system.info.equipment_stop_active == true) {
    io_write(esp32hal->WUP_PIN1(), LOW);   // Turn off wakeup pin
  } else if (millis64() > INTERVAL_1_S) {  // millis64: plain millis() wraps after 49.7 days
    io_write(esp32hal->WUP_PIN1(), HIGH);  // Wake up the battery
  }

  datalayer_battery->status.real_soc = battery_soc * 10;

  datalayer_battery->status.soh_pptt = SOH_estimated * 100;

  datalayer_battery->status.voltage_dV = battery_voltage;

  datalayer_battery->status.current_dA = battery_current_dA;

  datalayer_battery->status.active_power_W =  //Power in watts, Negative = charging batt
      ((datalayer_battery->status.voltage_dV * datalayer_battery->status.current_dA) / 100);

  datalayer_battery->info.total_capacity_Wh = total_energy_when_full_Wh;

  datalayer_battery->status.remaining_capacity_Wh = static_cast<uint32_t>(
      (static_cast<double>(datalayer_battery->status.real_soc) / 10000) * datalayer_battery->info.total_capacity_Wh);

  datalayer_battery->status.max_charge_power_W = regen_charge_cont_power * 100;

  datalayer_battery->status.max_discharge_power_W = discharge_cont_available_power * 100;

  if ((battery_temperature_minimum != 0) && (battery_temperature_maximum != 0)) {
    //Only update once both values are available
    datalayer_battery->status.temperature_min_dC = battery_temperature_minimum * 10;
    datalayer_battery->status.temperature_max_dC = battery_temperature_maximum * 10;
  }

  datalayer_battery->status.cell_min_voltage_mV = min_cell_voltage;

  datalayer_battery->status.cell_max_voltage_mV = max_cell_voltage;

  if (number_of_cells > 0) {
    datalayer_battery->info.number_of_cells = number_of_cells;
  }

  datalayer_battery->status.total_discharged_battery_Wh = lifetime_kWh_discharged;

  datalayer_battery->status.total_charged_battery_Wh = lifetime_kWh_charged;

  if (thermal_runaway == 0x01) {
    set_event(EVENT_THERMAL_RUNAWAY, 0, battery_index);
  }
}

template <typename T>
inline String& operator<<(String& str, const T& value) {
  str += value;
  return str;
}

inline const char* getContactorStates(int index) {
  switch (index) {
    case 0:
      return "Open";
    case 1:
      return "Closed";
    case 2:
      return "STUCK Open!";
    case 3:
      return "STUCK Closed!";
    default:
      return "";
  }
}

String CmpSmartCarBattery::get_uds_info_html() {
  String content;
  content.reserve(1800);

  // clang-format off
  content << "<h4>Balancing active: " << (battery_balancing_active ? "Yes" : "No") << "</h4>"
             "<h4>Positive contactor: "   << getContactorStates(battery_positive_contactor_state)  << "</h4>"
             "<h4>Negative contactor: "   << getContactorStates(battery_negative_contactor_state)  << "</h4>"
             "<h4>Precharge contactor: "  << getContactorStates(battery_precharge_contactor_state) << "</h4>"
             "<h4>Wakeup reason: "        << hvbat_wakeup_state << "</h4>";

  static const char* batteryStates[] = {
    "Sleep", "Initialization", "Wait", "Ready", "Preheat",
    "Discharge", "Charge", "Fault", "Pre-shutdown", "Shutdown",
    "Cooling", "HV battery precondition"
  };
  uint8_t bstate = battery_state;
  content << "<h4>Battery state: " << (bstate < 12 ? batteryStates[bstate] : "Unknown") << "</h4>";

  static const char* eplugStates[]   = { "Seated OK", "Disconnected!", "Open Status", "Invalid" };
  static const char* hvilStates[]    = { "Closed OK", "OPEN!!", "Error", "Invalid" };
  static const char* evWarnStates[]  = { "OK No alarm", "Blinking!!", "ON!!", "Invalid" };
  static const char* chargeStates[]  = { "Not initiated", "In progress", "Completed", "Failure", "Stopped", "Forbidden", "Prohibited, suggest preheat or precondition" };
  static const char* insulFault[]    = { "OK", "Symmetrical failure!!", "Asymmetric failure HV+!!", "Asymmetric failure HV-!!" };
  static const char* insulCircuit[]  = { "Inactive (Insulation function not enabled)", "Active (Insulation function enabled)", "FAULT!!", "Insulation measurement in progress" };

  uint8_t ep  = eplug_status;
  uint8_t hv  = HVIL_status;
  uint8_t ew  = ev_warning;
  uint8_t cs  = battery_charging_status;
  uint8_t ins = insulation_fault;
  uint8_t irc = insulation_circuit_status;

  content << "<h4>Battery fault level: " << battery_fault  << "</h4>"
             "<h4>Eplug status: "         << (ep  < 4 ? eplugStates[ep]   : "Unknown") << "</h4>"
             "<h4>HVIL status: "          << (hv  < 4 ? hvilStates[hv]    : "Unknown") << "</h4>"
             "<h4>EV Warning: "           << (ew  < 4 ? evWarnStates[ew]  : "Unknown") << "</h4>"
             "<h4>Authorised for usage: " << (power_auth ? "NOT authorised" : "Authorised OK") << "</h4>"
             "<h4>Charging status: "      << (cs  < 7 ? chargeStates[cs]  : "Unknown") << "</h4>"
             "<h4>Insulation status: "    << (ins < 4 ? insulFault[ins]   : "Unknown") << "</h4>"
             "<h4>Insulation circuit status: " << (irc < 4 ? insulCircuit[irc] : "Unknown") << "</h4>";

  // Hardware fault (bitmask)
  uint8_t hw = hardware_fault_status;
  content << "<h4>Hardware fault status: ";
  if (hw == 0)        content << "No Fault";
  if (hw & 0b001)     content << "FAULT! Temperature sensor! ";
  if (hw & 0b010)     content << "FAULT! Voltage sensing circuit! ";
  if (hw & 0b100)     content << "FAULT! Current sensor! ";
  content << "</h4>";

  // L3 fault (bitmask)
  uint8_t l3 = l3_fault;
  content << "<h4>L3 Fault: ";
  if (l3 == 0)        content << "No Fault";
  if (l3 & 0b000001) content << "Cell undervoltage ";
  if (l3 & 0b000010) content << "Cell overvoltage ";
  if (l3 & 0b000100) content << "Over temperature ";
  if (l3 & 0b001000) content << "Under temperature ";
  if (l3 & 0b010000) content << "Over discharge current ";
  if (l3 & 0b100000) content << "Pack undervoltage ";
  content << "</h4>";

  // Plausibility error (bitmask)
  uint8_t pe = plausibility_error;
  content << "<h4>Plausibility error: ";
  if (pe == 0)        content << "No error";
  if (pe & 0b0001)   content << "Module temperature plausibility error ";
  if (pe & 0b0010)   content << "Cell voltage plausibility error ";
  if (pe & 0b0100)   content << "Battery voltage plausibility error ";
  if (pe & 0b1000)   content << "HVBAT current plausibility error ";
  content << "</h4>";

  // Alerts (bitmask, two frames)
  uint8_t a3 = alert_frame3;
  uint8_t a4 = alert_frame4;
  if (a3 || a4) {
    content << "<h4>ALERT!!! ";
    if (a3 & 0b00000001) content << "Cell Undervoltage ";
    if (a3 & 0b00000010) content << "Cell Overvoltage ";
    if (a3 & 0b00000100) content << "High SOC ";
    if (a3 & 0b00001000) content << "Low SOC ";
    if (a3 & 0b00010000) content << "Overvoltage ";
    if (a3 & 0b00100000) content << "High temperature ";
    if (a3 & 0b01000000) content << "Temperature Delta ";
    if (a3 & 0b10000000) content << "Battery ";
    if (a4 & 0b00010000) content << "Contactor Opening ";
    if (a4 & 0b00100000) content << "Overcharge ";
    if (a4 & 0b01000000) content << "Cell poor consistency ";
    if (a4 & 0b10000000) content << "SOC jump ";
    content << "</h4>";
  }

  content << "<h4>RCD line active: " << (rcd_line_active ? "Yes" : "No") << "</h4>";

  uint16_t dtc = active_DTC_code;
  content << "<h4>Active DTC Code: " << dtc;
  if (dtc == 9) content << " Temperature sensor missing between pin 21-22";
  content << "</h4>";
  // clang-format on

  return content;
}

bool checksum_OK(CAN_frame& rx_frame, uint8_t magic_byte) {
  // Sum all data nibbles from bytes 0-6 (excluding last byte)
  uint8_t sum = 0;

  for (int i = 0; i < 7; i++) {
    sum += (rx_frame.data.u8[i] >> 4);
    sum += (rx_frame.data.u8[i] & 0x0F);
  }

  // Get counter from last byte low nibble
  uint8_t counter = (rx_frame.data.u8[7] & 0x0F);

  // Get checksum from last byte high nibble
  uint8_t checksum = (rx_frame.data.u8[7] >> 4);

  // Calculate expected checksum: (magic_byte - sum - counter) mod 16
  int16_t expected = (magic_byte - (sum & 0x0F) - counter) % 16;
  if (expected < 0) {
    expected += 16;  // Ensure positive modulo result
  }

  return (checksum == expected);
}

uint8_t calculate_checksum(CAN_frame& rx_frame, uint8_t magic_byte) {
  // Sum all data nibbles from bytes 0-6 (excluding last byte)
  uint8_t sum = 0;

  for (int i = 0; i < 7; i++) {
    sum += (rx_frame.data.u8[i] >> 4);
    sum += (rx_frame.data.u8[i] & 0x0F);
  }

  // Get counter from last byte low nibble
  uint8_t counter = (rx_frame.data.u8[7] & 0x0F);

  // Calculate expected checksum: (magic_byte - sum - counter) mod 16
  int16_t calculated_checksum = (magic_byte - (sum & 0x0F) - counter) % 16;
  if (calculated_checksum < 0) {
    calculated_checksum += 16;  // Ensure positive modulo result
  }

  return calculated_checksum;
}

uint8_t calculate_checksum432(CAN_frame& rx_frame) {
  // Sum all data nibbles from bytes 0-6 (excluding last byte)
  uint8_t sum = 0;
  uint8_t magic_byte = 6;

  sum += (rx_frame.data.u8[0] >> 4);
  sum += (rx_frame.data.u8[0] & 0x0F);
  sum += (rx_frame.data.u8[1] >> 4);

  for (int i = 3; i < 8; i++) {
    sum += (rx_frame.data.u8[i] >> 4);
    sum += (rx_frame.data.u8[i] & 0x0F);
  }

  // Get counter from last byte low nibble
  uint8_t counter = (rx_frame.data.u8[2] & 0x0F);

  // Calculate expected checksum: (magic_byte - sum - counter) mod 16
  int16_t calculated_checksum = (magic_byte - (sum & 0x0F) - counter) % 16;
  if (calculated_checksum < 0) {
    calculated_checksum += 16;  // Ensure positive modulo result
  }

  return calculated_checksum;
}

void CmpSmartCarBattery::handle_incoming_can_frame(CAN_frame rx_frame) {
  // UDS frames (0x6B4 PID/DTC replies) are handled by the superclass.
  if (handle_incoming_uds_can_frame(rx_frame)) {
    return;
  }
  switch (rx_frame.ID) {
    case 0x205:  //10ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      if (!checksum_OK(rx_frame, 0x18)) {
        datalayer_battery->status.CAN_error_counter++;
        break;  //Message checksum incorrect, abort reading data from it
      }
      battery_current_dA = -sign_extend_to_int16(((rx_frame.data.u8[0] << 7) | (rx_frame.data.u8[1] >> 1)), 15);
      battery_soc = ((rx_frame.data.u8[2] & 0x1F) << 5) | (rx_frame.data.u8[3] >> 3);
      battery_voltage =
          ((((rx_frame.data.u8[3] & 0x07) << 10) | (rx_frame.data.u8[4] << 2) | (rx_frame.data.u8[5] >> 6)));
      battery_state = ((rx_frame.data.u8[1] & 0x01) | (rx_frame.data.u8[2] >> 5));
      battery_fault = ((rx_frame.data.u8[5] & 0x01) | (rx_frame.data.u8[6] >> 5));
      battery_negative_contactor_state = ((rx_frame.data.u8[5] & 0x06) >> 1);
      battery_positive_contactor_state = ((rx_frame.data.u8[5] & 0x18) >> 3);
      battery_precharge_contactor_state = ((rx_frame.data.u8[5] & 0x20) >> 5);
      battery_connect_status = (rx_frame.data.u8[6] & 0x03);
      battery_charging_status = ((rx_frame.data.u8[6] & 0x1C) >> 5);
      //counter_205 = (rx_frame.data.u8[7] & 0x0F);
      break;
    case 0x235:  //10ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      discharge_available_10s_power = ((rx_frame.data.u8[0] << 4) | (rx_frame.data.u8[1] >> 4));  //*0.1kW
      discharge_available_10s_current =
          (((rx_frame.data.u8[1] & 0x0F) << 9) | (rx_frame.data.u8[2] << 1) | (rx_frame.data.u8[3] >> 7));  //*0.1A
      break;
    case 0x275:  //20ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      if (!checksum_OK(rx_frame, 0x01)) {
        datalayer_battery->status.CAN_error_counter++;
        break;  //Message checksum incorrect, abort reading data from it
      }
      discharge_cont_available_power = ((rx_frame.data.u8[0] << 3) | (rx_frame.data.u8[1] >> 5));      //*0.1kW
      discharge_cont_available_current = (((rx_frame.data.u8[1] & 0x1F) << 8) | rx_frame.data.u8[2]);  //*0.1A
      discharge_available_30s_current = ((rx_frame.data.u8[3] << 5) | (rx_frame.data.u8[4] >> 3));     //*0.1A
      discharge_available_30s_power = (((rx_frame.data.u8[4] & 0x07) << 8) | rx_frame.data.u8[5]);     //*0.1kW
      //counter_275 = (rx_frame.data.u8[7] & 0x0F);
      break;
    case 0x285:  //20ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      if (!checksum_OK(rx_frame, 0x00)) {
        datalayer_battery->status.CAN_error_counter++;
        break;  //Message checksum incorrect, abort reading data from it
      }
      regen_charge_cont_power = ((rx_frame.data.u8[0] << 4) | (rx_frame.data.u8[1] >> 4));      //*0.1kW
      regen_charge_30s_power = (((rx_frame.data.u8[1] & 0x0F) << 8) | rx_frame.data.u8[2]);     //*0.1kW
      regen_charge_30s_current = ((rx_frame.data.u8[3] << 5) | (rx_frame.data.u8[4] >> 3));     //*0.1A
      regen_charge_cont_current = (((rx_frame.data.u8[4] & 0x07) << 8) | rx_frame.data.u8[5]);  //*0.1A
      //counter_285 = (rx_frame.data.u8[7] & 0x0F);
      break;
    case 0x2A5:  //100ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      battery_quickcharge_connect_status = rx_frame.data.u8[0] >> 6;
      regen_charge_10s_current = (((rx_frame.data.u8[0] & 0x3F) << 1) | (rx_frame.data.u8[1] >> 1));  //*0.1a
      regen_charge_10s_power = ((rx_frame.data.u8[2] << 4) | (rx_frame.data.u8[3] >> 4));             //*0.1kW
      quick_charge_port_voltage = ((rx_frame.data.u8[4] << 4) | (rx_frame.data.u8[5] >> 4));          //*0.1kW
      //qc_negative_contactor_status = rx_frame.data.u8[6] & 0x03;
      //qc_positive_contactor_status = (rx_frame.data.u8[6] & 0x0C) >> 2;
      //counter_2A5 = (rx_frame.data.u8[7] & 0x0F);
      break;
    case 0x325:  //100ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      if (!checksum_OK(rx_frame, 0x05)) {
        datalayer_battery->status.CAN_error_counter++;
        break;  //Message checksum incorrect, abort reading data from it
      }
      battery_balancing_active = rx_frame.data.u8[0] & 0x01;
      eplug_status = (rx_frame.data.u8[0] & 0x06) >> 1;  //0 connected, 1 disconnected, 2 open status, 3 invalid
      ev_warning = (rx_frame.data.u8[0] & 0x18) >> 3;
      power_auth = (rx_frame.data.u8[0] & 0x20) >> 5;
      HVIL_status = (rx_frame.data.u8[0] & 0xC0) >> 6;
      hardware_fault_status = (rx_frame.data.u8[1] & 0x1C) >> 2;
      insulation_fault = (rx_frame.data.u8[1] & 0xE0) >> 5;
      temperature = (((rx_frame.data.u8[1] & 0x03) << 7) | (rx_frame.data.u8[2] >> 1));  //*0.1kW
      service_due = rx_frame.data.u8[3] & 0x03;
      plausibility_error = (rx_frame.data.u8[3] & 0x3C) >> 2;
      insulation_circuit_status = (rx_frame.data.u8[3] & 0xC0) >> 6;
      l3_fault = rx_frame.data.u8[4] & 0x3F;
      master_warning = (rx_frame.data.u8[4] & 0xC0) >> 6;
      insulation_resistance_kOhm = ((rx_frame.data.u8[5] << 8) | (rx_frame.data.u8[6]));
      datalayer_battery->status.insulation_resistance_kOhm = insulation_resistance_kOhm;
      datalayer_battery->status.insulation_resistance_available = true;
      //counter_325 = (rx_frame.data.u8[7] & 0x0F);
      break;
    case 0x334:  // Cellvoltages
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      mux = (rx_frame.data.u8[0] >> 3);  // Mux goes from 0-25

      if (mux < 25) {  // Only process valid cell data frames (0-24) (100S, but protocol does support 108S)
        uint8_t base_index = mux * 4;

        datalayer_battery->status.cell_voltages_mV[base_index + 0] =
            ((rx_frame.data.u8[1] << 4) | (rx_frame.data.u8[2] >> 4)) * 4;
        datalayer_battery->status.cell_voltages_mV[base_index + 1] =
            ((rx_frame.data.u8[3] & 0xFF) << 4) | (rx_frame.data.u8[4] >> 4);
        datalayer_battery->status.cell_voltages_mV[base_index + 2] =
            (((rx_frame.data.u8[4] & 0x0F) << 8) | (rx_frame.data.u8[5])) * 4;
        datalayer_battery->status.cell_voltages_mV[base_index + 3] =
            ((rx_frame.data.u8[6] & 0x0F) << 8) | rx_frame.data.u8[7];
      }
      break;
    case 0x335:  //100ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      //checksum_335 //Init value 0xB
      DC_bus_voltage = ((rx_frame.data.u8[0] << 5) | (rx_frame.data.u8[1] >> 3));
      charge_max_voltage =
          (((rx_frame.data.u8[1] & 0x07) << 10) | (rx_frame.data.u8[2] << 2) | (rx_frame.data.u8[3] >> 6));
      charge_cont_curr_max = (((rx_frame.data.u8[3] & 0x3F) << 7) | (rx_frame.data.u8[4] >> 1));
      charge_cont_curr_req =
          (((rx_frame.data.u8[4] & 0x01) << 12) | (rx_frame.data.u8[5] << 4) | (rx_frame.data.u8[6] >> 4));
      //counter_335 = (rx_frame.data.u8[7] & 0x0F);
      break;
    case 0x385:  //1000ms Wakeup state message
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      hvbat_wakeup_state = rx_frame.data.u8[0];
      break;
    case 0x3F4:  //Event triggered
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      mux = (rx_frame.data.u8[0] >> 5);
      //This message contains all individual temperature sensors. Not needed fofr us
      break;
    case 0x434:  //1000ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      hours_spent_overvoltage = ((rx_frame.data.u8[0] << 5) | (rx_frame.data.u8[1] >> 3)) / 10;
      hours_spent_overtemperature =
          (((rx_frame.data.u8[1] & 0x07) << 10) | (rx_frame.data.u8[2] << 2) | (rx_frame.data.u8[3] >> 6)) / 10;
      hours_spent_undertemperature = (((rx_frame.data.u8[3] & 0x3F) << 7) | (rx_frame.data.u8[4] >> 1)) / 10;
      total_coloumb_counting_Ah =
          (((rx_frame.data.u8[4] & 0x01) << 11) | (rx_frame.data.u8[5] << 3) | (rx_frame.data.u8[6] >> 5)) * 125;
      total_coulomb_counting_kWh = (((rx_frame.data.u8[6] & 0x1F) << 7) | (rx_frame.data.u8[7] >> 1)) * 35;
      break;
    case 0x435:  //500ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      tempval = rx_frame.data.u8[0] - 40;
      if (tempval < 210) {
        battery_temperature_maximum = rx_frame.data.u8[0] - 40;
      }
      temp = ((rx_frame.data.u8[2] << 6) | (rx_frame.data.u8[3] >> 2));
      if ((temp > 2000) && (temp < 4500)) {
        min_cell_voltage = temp;
      }
      min_cell_voltage_number = rx_frame.data.u8[4];
      temp = ((rx_frame.data.u8[5] << 6) | (rx_frame.data.u8[6] >> 2));
      if ((temp > 2000) && (temp < 4500)) {
        max_cell_voltage = temp;
      }
      max_cell_voltage_number = rx_frame.data.u8[7];
      break;
    case 0x455:  //100ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      nominal_voltage = ((rx_frame.data.u8[0] << 5) | (rx_frame.data.u8[1] >> 3));
      charge_continue_power_limit =
          (((rx_frame.data.u8[1] & 0x07) << 9) | (rx_frame.data.u8[2] << 1) | (rx_frame.data.u8[3] >> 7));
      charge_energy_amount_requested = (((rx_frame.data.u8[3] & 0x7F) << 5) | (rx_frame.data.u8[4] >> 3));
      bulk_SOC_DC_limit = rx_frame.data.u8[6] >> 1;
      break;
    case 0x485:  //Non-periodic
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      //heating_contactor_operating_count = ((rx_frame.data.u8[6] << 8) | (rx_frame.data.u8[7]))
      break;
    case 0x494:  //1000ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      //total_coloumb_counting_Ah
      lifetime_kWh_charged = (((rx_frame.data.u8[1] & 0x0F) << 8) | rx_frame.data.u8[2]) * 35;
      lifetime_kWh_discharged = ((rx_frame.data.u8[3] << 4) | (rx_frame.data.u8[4] >> 4)) * 35;
      hours_spent_exceeding_charge_power = (((rx_frame.data.u8[4] & 0x0F) << 8) | rx_frame.data.u8[5]);
      hours_spent_exceeding_discharge_power = (((rx_frame.data.u8[4] & 0x7F) << 5) | (rx_frame.data.u8[7] >> 3));
      break;
    case 0x535:  //1000ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      SOC_actual = ((rx_frame.data.u8[0] << 2) | (rx_frame.data.u8[1] >> 6));
      alert_low_battery_energy = rx_frame.data.u8[1] & 0x01;
      battery_temperature_average = rx_frame.data.u8[4] - 40;
      battery_minimum_voltage_reached_warning = rx_frame.data.u8[7] & 0x01;
      break;
    case 0x543:  //1000ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      remaining_energy_Wh = ((rx_frame.data.u8[0] << 3) | (rx_frame.data.u8[1] >> 5)) * 32;
      total_energy_when_full_Wh = ((rx_frame.data.u8[2] << 3) | (rx_frame.data.u8[3] >> 5)) * 32;
      SOH_internal_resistance = (((rx_frame.data.u8[3] & 0x1F) << 2) | (rx_frame.data.u8[4] >> 6));
      SOH_estimated = (rx_frame.data.u8[5] >> 1);
      break;
    case 0x575:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x583:  //1000ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      max_temperature_probe_number = rx_frame.data.u8[0];
      min_temperature_probe_number = rx_frame.data.u8[1];

      alert_frame3 = rx_frame.data.u8[3];
      alert_frame4 = rx_frame.data.u8[4];

      tempval = rx_frame.data.u8[2] - 40;
      if (tempval < 210) {
        battery_temperature_minimum = rx_frame.data.u8[2] - 40;
      }
      if (rx_frame.data.u8[5] < 200) {
        number_of_temperature_sensors = rx_frame.data.u8[5];
      }
      if (rx_frame.data.u8[6] < 200) {
        number_of_cells = rx_frame.data.u8[6];
      }
      break;
    case 0x595:  //1000ms - Time to charge to 20/40/680/100 , not needed for integration
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x5B5:  //100ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      heater_relay_status = rx_frame.data.u8[0] & 0x03;
      preheating_status = (rx_frame.data.u8[0] & 0x0C) >> 3;
      cooling_enabled = (rx_frame.data.u8[0] & 0x10) >> 4;
      coolant_temperature_warning = (rx_frame.data.u8[0] & 0x60) >> 5;
      coolant_alarm = (rx_frame.data.u8[0] & 0x80) >> 7;
      coolant_temperature = rx_frame.data.u8[1] - 40;
      thermal_control = (rx_frame.data.u8[2] & 0x70) >> 4;
      thermal_runaway = (rx_frame.data.u8[6] & 0xC0) >> 6;
      thermal_runaway_module_ID = (rx_frame.data.u8[6] & 0x1C) >> 2;
      break;
    case 0x615:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x625:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x665:  //1000ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      main_contactor_cycle_count = ((rx_frame.data.u8[0] << 2) | (rx_frame.data.u8[1] >> 6)) * 200;
      QC_contactor_cycle_count = (((rx_frame.data.u8[1] & 0x3F) << 4) | (rx_frame.data.u8[2] >> 4)) * 200;
      break;
    case 0x675:
      //battery_remaining_capacity_Ah = //0.001 signal, 20 bit long, byte 5 bit 7 start pos
      break;
    case 0x694:  // Poll reply
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x795:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      rcd_line_active = (rx_frame.data.u8[0] & 0x40) >> 6;
      break;
    case 0x7B5:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      active_DTC_code = rx_frame.data.u8[2];
      break;
    default:
      break;
  }
}

uint16_t CmpSmartCarBattery::handle_pid(uint16_t pid, uint32_t value, const uint8_t* data, uint16_t length) {
  // Called by the UDS superclass for every successful PID response. `value` is
  // the big-endian PID value (up to 4 bytes), `data` points at the raw value
  // bytes (without the SID/DID header). Return 0 to continue the scan list.
  switch (pid) {
      //case PID_CONTACTOR_CLOSING_COUNTER:
      //break;
    default:  //Unknown pid
      break;
  }
  return 0;  //Continue scanning the PID list in order
}

void CmpSmartCarBattery::transmit_can(unsigned long currentMillis) {

  // Send periodic CAN Messages simulating the car still being attached
  // Send 10ms messages
  if (currentMillis - previousMillis10 >= INTERVAL_10_MS) {
    previousMillis10 = currentMillis;

    if (startup_increment < 250) {
      startup_increment++;
    }

    /*
    counter_10ms = (counter_10ms + 1) % 16;  // counter_10ms repeats after 16 messages. 0-1..15-0

    CMP_262.data.u8[0] =
        0x00;  //0b0000 powertrain inactive, 0b0100 powertrain activation, 0b1000 powertrain active (Goes from E0, 00, 40 to 80 in logs). E0 all the time when CCS charging

    CMP_208.data.u8[1] =
        0x00;  //Goes from 00->20->3E in logs while starting to drive. TODO: Emulate? 00 while quickcharging
    CMP_208.data.u8[5] = 0x23;  // Powertrain status, off, TODO: 20, 21, 22, 23, 24?
    CMP_208.data.u8[7] = counter_10ms;
    CMP_208.data.u8[7] = (calculate_checksum(CMP_208, 0x05) << 4) | counter_10ms;

    CMP_217.data.u8[4] = checksum217[counter_10ms];

    CMP_241.data.u8[2] = 0x39;  //Goes from 20-22-25-27-2A-2C-2F-31-34-36-39 on startup. TODO: Emulate?
    //Highest bit in CMP_241[2] contains emergency shutdown request. 0b0 no emg stop, 0b1 emg stop requested.
    CMP_241.data.u8[7] = counter_10ms;
    CMP_241.data.u8[7] = (calculate_checksum(CMP_241, 0x08) << 4) | counter_10ms;

    //transmit_can_frame(&CMP_208);
    //transmit_can_frame(&CMP_217);
    //transmit_can_frame(&CMP_241);
    //transmit_can_frame(&CMP_262);
    */
  }

  // Send 50ms messages
  if (currentMillis - previousMillis50 >= INTERVAL_50_MS) {
    previousMillis50 = currentMillis;
    counter_50ms = (counter_50ms + 1) % 16;  // counter_50ms repeats after 16 messages. 0-1..15-0

    /*
    Is this reallly needed? Or can we jump straight to wakeup?
    if (startup_counter_432 < 255) {
      startup_counter_432++;
    }
    if (startup_counter_432 < 15) {
      CMP_432.data.u8[0] = 0x60;  //Remote unlock, partial wakeup + No main wakeup
      CMP_432.data.u8[4] = 0x04;
    }
    if (startup_counter_432 > 15) {
      CMP_432.data.u8[0] = 0x70;  //Remote unlock, partial wakeup + No main wakeup + Anti theft wake
    }
    if (startup_counter_432 > 200) {
      CMP_432.data.u8[0] = 0x80;  //Main wakeup
      CMP_432.data.u8[4] = 0x00;
    }
  */
    CMP_432.data.u8[0] = 0x80;  //Main wakeup
    CMP_432.data.u8[2] = counter_50ms;
    //CMP_432.data.u8[3] = 0x wakeup charging remote, preconditioning wakeup, VCU stop/start charge, long park partial wake
    CMP_432.data.u8[1] = 0x20;  //1 no wish to start, 2 wish to start
    CMP_432.data.u8[1] = 0x20 | calculate_checksum432(CMP_432);

    //CMP_421.data.u8[3] = 0x20;  //Post wakeup , goes from 0x00 when car on, to 0x80 to when turning off car

    transmit_can_frame(&CMP_432);  //Main wakeup
    //transmit_can_frame(&CMP_421);  //Post wakeup (Apparently not needed for contactor closing?)
  }

  // Send 60ms messages
  if (currentMillis - previousMillis60 >= INTERVAL_60_MS) {
    previousMillis60 = currentMillis;
    counter_60ms = (counter_60ms + 1) % 16;  // counter_60ms repeats after 16 messages. 0-1..15-0

    if (startup_increment < 200) {  //During startup we request open contactors
      CMP_351.data.u8[0] = 0xA6;
      CMP_351.data.u8[1] = 0x10;
      CMP_351.data.u8[2] = 0x10;
    } else {  //Normal handling of 351 message according to we need to open/close contactors
      if (datalayer.system.status.system_status == FAULT) {
        //Open contactors
        CMP_351.data.u8[0] = 0xA6;
        CMP_351.data.u8[1] = 0x10;
        CMP_351.data.u8[2] = 0x10;
      } else {  //Close contactors
        CMP_351.data.u8[0] = 0x46;
        CMP_351.data.u8[1] = 0x14;
        CMP_351.data.u8[2] = 0x17;
      }
    }

    CMP_351.data.u8[7] = counter_60ms;
    CMP_351.data.u8[7] = (calculate_checksum(CMP_351, 0x06) << 4) | counter_60ms;

    transmit_can_frame(&CMP_351);  //Airbag
  }

  // Send 100ms messages
  if (currentMillis - previousMillis100 >= INTERVAL_100_MS) {
    previousMillis100 = currentMillis;
    counter_100ms = (counter_100ms + 1) % 16;  // counter_100ms repeats after 16 messages. 0-1..15-0

    CMP_211.data.u8[2] = 0x00;  //00 QC contactor OFF, 81, QC contactor ON

    if (startup_increment < 200) {  //During startup we request open contactors
      CMP_211.data.u8[4] = 0x17;    //Ready mode (unsure why this opens contactors)
    } else {                        //Normal handling of close/open

      if (datalayer.system.status.system_status == FAULT) {
        //Open contactors
        CMP_211.data.u8[4] = 0x17;  //Ready mode (unsure why this opens contactors) (Bit 1 is insulation turn-off)
      } else {                      //Close contactors
        CMP_211.data.u8[4] = 0x06;  //04 discharge (+bit1 insulation turn off), 4A charge
      }
    }

    CMP_211.data.u8[7] = counter_100ms;
    CMP_211.data.u8[7] = (calculate_checksum(CMP_211, 0x0B) << 4) | counter_100ms;

    //CMP_4A2.data.u8[1] = 0x40;  //00 plugged, 64 unplugged, 41vehiclerunning

    transmit_can_frame(&CMP_211);
    //transmit_can_frame(&CMP_231);  // Battery Preconditioning (Apparently not needed for contactor closing?)
    //transmit_can_frame(&CMP_422);  // (Apparently not needed for contactor closing?)
    //transmit_can_frame(&CMP_4A2);  //Should we send plugged in, or unplugged? (Apparently not needed for contactor closing?)
  }

  // Send 1s messages
  if (currentMillis - previousMillis1000 >= INTERVAL_1_S) {
    previousMillis1000 = currentMillis;

    /*
    vehicle_time_counter = (vehicle_time_counter + 10);

    CMP_552.data.u8[0] = ((vehicle_time_counter) & 0xFF000000) >> 24;
    CMP_552.data.u8[1] = ((vehicle_time_counter) & 0x00FF0000) >> 16;
    CMP_552.data.u8[2] = ((vehicle_time_counter) & 0x0000FF00) >> 8;
    CMP_552.data.u8[3] = ((vehicle_time_counter) & 0x000000FF);

    transmit_can_frame(&CMP_552);
    //This message is odd. Non periodic, but increments 10 per cycle. Might be enough to send it once every second
    */
  }
  // UDS PID polling and DTC handling
  transmit_uds_can(currentMillis);
}

void CmpSmartCarBattery::setup(void) {  // Performs one time setup at startup
  static bool pins_allocated = false;

  // Only allocate pins once, double-battery uses same WUP pin
  if (!pins_allocated) {
    if (!esp32hal->alloc_pins(Name, esp32hal->WUP_PIN1())) {
      return;  // Pin allocation failed
    }
    io_pin_mode(esp32hal->WUP_PIN1(), OUTPUT);
    io_write(esp32hal->WUP_PIN1(), LOW);  // Set pin to low
    pins_allocated = true;
  }

  strncpy(datalayer.system.info.battery_protocol, Name, 63);
  datalayer.system.info.battery_protocol[63] = '\0';
  datalayer_battery->info.number_of_cells = 100;
  datalayer_battery->info.chemistry = battery_chemistry_enum::LFP;
  datalayer_battery->info.total_capacity_Wh = 41400;
  datalayer_battery->info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_MV;
  datalayer_battery->info.min_cell_voltage_mV = MIN_CELL_VOLTAGE_MV;
  datalayer_battery->info.max_cell_voltage_deviation_mV = MAX_CELL_DEVIATION_MV;
  datalayer_battery->info.max_design_voltage_dV = MAX_PACK_VOLTAGE_100S_DV;
  datalayer_battery->info.min_design_voltage_dV = MIN_PACK_VOLTAGE_100S_DV;
  datalayer.system.status.battery_allows_contactor_closing = true;

  // UDS: send requests to 0x6B4, accept replies from the BMS on 0x694.
  setup_uds(0x6B4, 0x694);
  static const uint16_t pid_scan_list[] = {
      //PID_WELD_CHECK,
  };
  set_pid_scan_list(pid_scan_list, sizeof(pid_scan_list) / sizeof(pid_scan_list[0]));
}
