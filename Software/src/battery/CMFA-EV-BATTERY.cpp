#include "CMFA-EV-BATTERY.h"
#include <cstring>  //unit tests memcpy
#include "../communication/can/comm_can.h"
#include "../datalayer/datalayer.h"
#include "../devboard/utils/events.h"
#include "../devboard/utils/logging.h"
#include "BATTERIES.h"

/* The raw SOC value sits at 90% when the battery is full, so we should report back 100% once this value is reached
Same goes for low point, when 10% is reached we report 0% */

uint16_t CmfaEvBattery::rescale_raw_SOC(uint32_t raw_SOC) {

  uint32_t calc_soc = raw_SOC / 4;
  if (calc_soc > MAXSOC) {  //Constrain if needed
    calc_soc = MAXSOC;
  }
  if (calc_soc < MINSOC) {  //Constrain if needed
    calc_soc = MINSOC;
  }
  // Perform scaling between the two points
  calc_soc = 10000 * (calc_soc - MINSOC);
  calc_soc = calc_soc / (MAXSOC - MINSOC);

  return (uint16_t)calc_soc;
}

void CmfaEvBattery::
    update_values() {  //This function maps all the values fetched via CAN to the correct parameters used for modbus
  datalayer_battery->status.soh_pptt = (SOH * 100);

  datalayer_battery->status.real_soc = rescale_raw_SOC(SOC_raw);

  datalayer_battery->status.current_dA = (((int32_t)current_raw * 10) / 4) - 5000;

  datalayer_battery->status.voltage_dV = pack_voltage * 5;

  datalayer_battery->info.total_capacity_Wh = 27000;

  //Calculate the remaining Wh amount from SOC% and max Wh value.
  datalayer_battery->status.remaining_capacity_Wh = static_cast<uint32_t>(
      (static_cast<double>(datalayer_battery->status.real_soc) / 10000) * datalayer_battery->info.total_capacity_Wh);

  if (user_selected_use_estimated_charge_limits) {  //Some packs are locked? and do not report allowed charge/discharge power
    datalayer_battery->status.max_charge_power_W = datalayer.battery.status.override_charge_power_W;

    datalayer_battery->status.max_discharge_power_W = datalayer.battery.status.override_discharge_power_W;
  } else {  //Use sane limits sent by battery
    datalayer_battery->status.max_charge_power_W = charge_power_w;

    datalayer_battery->status.max_discharge_power_W = discharge_power_w;
  }

  if (sleep_phase != SLEEP_AWAKE) {
    // Ramp the current down so the BMS can be put to sleep
    datalayer_battery->status.max_charge_power_W = 0;
    datalayer_battery->status.max_discharge_power_W = 0;
  }

  datalayer_battery->status.temperature_min_dC = (lowest_cell_temperature * 10);

  datalayer_battery->status.temperature_max_dC = (highest_cell_temperature * 10);

  datalayer_battery->status.cell_min_voltage_mV = lowest_cell_voltage_mv;

  datalayer_battery->status.cell_max_voltage_mV = highest_cell_voltage_mv;

  if (lead_acid_voltage < 11000) {  //11.000V
    set_event(EVENT_12V_LOW, lead_acid_voltage, battery_index);
  }
}

template <typename T>
inline String& operator<<(String& str, const T& value) {
  str += value;
  return str;
}

// Balancing stats are stored in 1/1024 Ah or 1/1024 h units.
// Treat the INT32_MIN sentinel as zero.
static int32_t bal_mAh(int32_t v) {
  return (v == INT32_MIN) ? 0 : (v * 125) / 128;
}
static int32_t bal_s(int32_t v) {
  return (v == INT32_MIN) ? 0 : (v * 225) / 64;
}

static String hex8(uint8_t v) {
  char buf[8];
  snprintf(buf, sizeof(buf), "0x%02X", v);
  return String(buf);
}

uint8_t CmfaEvBattery::decode_fault_severity(uint8_t b3_127, uint8_t b2_3D7) {
  // Two-bit flags: 0 = not used, 1 = no fault, 2 = fault, 3 = unavailable.
  const uint8_t severity1 = (b3_127 >> 2) & 0x03;
  const uint8_t severity2 = (b3_127 >> 4) & 0x03;
  const uint8_t severity3 = (b2_3D7 >> 2) & 0x03;
  if (severity3 == 2) {
    return 3;
  }
  if (severity2 == 2) {
    return 2;
  }
  if (severity1 == 2) {
    return 1;
  }
  // 0x127 reads 0xFC in the first frames after waking
  return (severity1 == 1 && severity2 == 1) ? 0 : FAULT_SEVERITY_UNKNOWN;
}

int32_t CmfaEvBattery::decode_isolation_kOhm(uint16_t raw_431) {
  // The low two bits are a flag. The 200 Ohm/bit scaling is that of LBC2's
  // isolation DID (0x9015), assumed to be the same here.
  const uint16_t value = raw_431 >> 2;
  return (value == 0x3FFF) ? -1 : value / 5;
}

static String cell_soc_str(int16_t soc_pptt) {
  return soc_pptt == INT16_MIN ? String("UNKNOWN") : String(soc_pptt / 100.0f) + "%";
}

String CmfaEvBattery::get_uds_info_html() {
  String content;
  content.reserve(3584);

  const unsigned long now = millis();
  String sleep_str;
  switch (sleep_phase) {
    case SLEEP_STOPPING:
      sleep_str = "Stopping current (" + String((now - sleep_phase_started_ms) / 1000) + "s)";
      break;
    case SLEEP_SHUTDOWN:
      sleep_str = "Sending shutdown sequence";
      break;
    case SLEEP_SILENT: {
      unsigned long elapsed = now - sleep_phase_started_ms;
      unsigned long left_s = elapsed < SLEEP_SILENT_MS ? (SLEEP_SILENT_MS - elapsed) / 1000 : 0;
      sleep_str = "Asleep, " + String(left_s) + "s left (BMS " +
                  ((now - last_rx_ms) >= BMS_SILENT_THRESHOLD_MS ? "silent" : "still transmitting") + ")";
      break;
    }
    default:
      sleep_str = "Awake";
      break;
  }

  const uint8_t severity = decode_fault_severity(severity_127, severity_3D7);
  const int32_t isolation_kOhm = decode_isolation_kOhm(isolation_431);
  char isolation_raw[8];
  snprintf(isolation_raw, sizeof(isolation_raw), "0x%04X", isolation_431);

  const bool cell_soc_known = cell_soc_min != INT16_MIN && cell_soc_max != INT16_MIN;

  // clang-format off
  content << "<h4>Fault severity: " << (severity == FAULT_SEVERITY_UNKNOWN ? String("UNKNOWN") : String(severity)) << " (0x127 byte 3: " << hex8(severity_127) << ", 0x3D7 byte 2: " << hex8(severity_3D7) << ")</h4>"
             "<h4>Safety mode root cause (0x9216): " << (safety_mode_root_cause < 0 ? String("UNKNOWN") : hex8(safety_mode_root_cause)) << "</h4>"
             "<h4>Isolation resistance: " << (isolation_kOhm < 0 ? String("UNKNOWN") : String(isolation_kOhm) + "k&Omega;") << " (0x431: " << isolation_raw << ")</h4>";
  content << "<h4>SOC U: " << (soc_u / 100.0f) << "%</h4>"
             "<h4>SOC Z: " << (soc_z / 100.0f) << "%</h4>"
             "<h4>Cell SOC min: " << cell_soc_str(cell_soc_min) << "</h4>"
             "<h4>Cell SOC max: " << cell_soc_str(cell_soc_max) << "</h4>"
             "<h4>Cell SOC delta: " << (cell_soc_known ? String((cell_soc_max - cell_soc_min) / 100.0f) + "%" : String("UNKNOWN")) << "</h4>"
             "<h4>SOH Average: " << soh_average << "pptt</h4>"
             "<h4>Pack voltage: " << (pack_voltage_uds_dV / 10.0f) << "V</h4>"
             "<h4>Instant current: " << (((int32_t)instant_current_raw - 48000) * 25) << "mA</h4>"
             "<h4>Average current: " << ((((int32_t)averaged_current_raw - 32640) * 125) / 4) << "mA</h4>"
             "<h4>12V voltage: " << lead_acid_voltage << "mV</h4>"
             "<h4>Highest cell number: " << highest_cell_voltage_number << "</h4>"
             "<h4>Lowest cell number: " << lowest_cell_voltage_number << "</h4>"
             "<h4>Sum of cellvoltages: " << ((average_voltage_of_cells * 125) / 128) << "mV</h4>"
             "<h4>Max regen power: " << (max_regen_power * 10) << "W</h4>"
             "<h4>Max discharge power: " << (max_discharge_power * 10) << "W</h4>"
             "<h4>Max charge power: " << (maximum_charge_power * 10) << "W</h4>"
             "<h4>Broadcast power limits (0x3D6): charge " << charge_power_w << "W, discharge " << discharge_power_w << "W</h4>"
             "<h4>SOH available power: " << (SOH_available_power / 10.0f) << "%</h4>"
             "<h4>SOH generated power: " << (SOH_generated_power / 10.0f) << "%</h4>"
             "<h4>Average temperature: " << average_temperature << "dC</h4>"
             "<h4>Maximum temperature: " << maximum_temperature << "dC</h4>"
             "<h4>Minimum temperature: " << minimum_temperature << "dC</h4>"
             "<h4>End of charge flag: " << (end_of_charge ? "Charging stop" : "Charging OK") << "</h4>"
             "<h4>Interlock flag: " << interlock_flag << "</h4>"
             "<h4>BMS mode: " << bms_state << "</h4>"
             "<h4>Pack mode (0x3D7 byte 0): " << hex8(mode_3D7) << "</h4>"
             "<h4>Pack flags (0x43C byte 0): " << hex8(flags_43C) << "</h4>"
             "<h4>Cumulative energy discharged: " << cumulative_energy_when_discharging << "Wh</h4>"
             "<h4>Cumulative energy charged: " << cumulative_energy_when_charging << "Wh</h4>"
             "<h4>Cumulative energy regen: " << cumulative_energy_in_regen << "Wh</h4>"
             "<h4>Balance capacity total: " << bal_mAh(balance_capacity_total) << "mAh (was " << bal_mAh(initial_balance_capacity_total) << "mAh)</h4>"
             "<h4>Balance time total: " << bal_s(balance_time_total) << "s (was " << bal_s(initial_balance_time_total) << "s)</h4>"
             "<h4>Balance capacity sleep: " << bal_mAh(balance_capacity_sleep) << "mAh (was " << bal_mAh(initial_balance_capacity_sleep) << "mAh)</h4>"
             "<h4>Balance time sleep: " << bal_s(balance_time_sleep) << "s (was " << bal_s(initial_balance_time_sleep) << "s)</h4>"
             "<h4>Balance capacity wake: " << bal_mAh(balance_capacity_wake) << "mAh (was " << bal_mAh(initial_balance_capacity_wake) << "mAh)</h4>"
             "<h4>Balance time wake: " << bal_s(balance_time_wake) << "s (was " << bal_s(initial_balance_time_wake) << "s)</h4>"
             "<h4>Temporisation flag (0x9281): " << (temporisation == 0xFF ? String("UNKNOWN") : String(temporisation)) << "</h4>"
             "<h4>Pack time life: " << pack_time_life << "m (was " << int32_t(initial_pack_time_life) << "m)</h4>"
             "<h4>Absolute time saved: " << absolute_time_saved << "m (was " << int32_t(initial_absolute_time_saved) << "m)</h4>"
             "<h4>Vehicle time sent (0x3D4): " << (vehicle_time_valid ? String(vehicle_time_sent) + "m" : String("not yet, waiting for pack times")) << "</h4>"
             "<h4>Emulated car state: " << (car_mode == CAR_MODE_CHARGING ? "Charging (balancing requested)" : "Idle") << "</h4>"
             "<h4>Sleep: " << sleep_str << "</h4>"
             "<h4>Last NVROL/sleep sequence: " << last_sequence_status << "</h4>";
  // clang-format on

  return content;
}

void CmfaEvBattery::handle_incoming_can_frame(CAN_frame rx_frame) {
  // UDS frames (0x7BB PID/DTC replies) are handled by the superclass.
  last_rx_ms = millis();

  if (handle_incoming_uds_can_frame(rx_frame)) {
    return;
  }

  switch (rx_frame.ID) {  //These frames are transmitted by the battery
    case 0x127:           //10ms , Same structure as old Zoe 0x155 message!
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      current_raw = ((rx_frame.data.u8[1] & 0x0F) << 8) | rx_frame.data.u8[2];
      severity_127 = rx_frame.data.u8[3];
      SOC_raw = ((rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5]);
      pack_voltage = (((rx_frame.data.u8[6] & 0x03) << 8) | rx_frame.data.u8[7]);
      break;
    case 0x3D6:  //100ms, Same structure as old Zoe 0x424 message!
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      charge_power_w = rx_frame.data.u8[2] * 500;
      discharge_power_w = rx_frame.data.u8[3] * 500;
      lowest_cell_temperature = (rx_frame.data.u8[4] - 40);
      SOH = rx_frame.data.u8[5];
      heartbeat = rx_frame.data.u8[6];
      highest_cell_temperature = (rx_frame.data.u8[7] - 40);
      break;
    case 0x3D7:  //100ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      mode_3D7 = rx_frame.data.u8[0];
      severity_3D7 = rx_frame.data.u8[2];
      break;
    case 0x3D8:  //100ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      //counter_3D8 = rx_frame.data.u8[3]; //?
      //CRC_3D8 = rx_frame.data.u8[4]; //?
      break;
    case 0x43C:  //100ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      flags_43C = rx_frame.data.u8[0];
      heartbeat2 = rx_frame.data.u8[2];  //Alternates between 0x55 and 0xAA every 5th frame
      break;
    case 0x431:  //100ms
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      isolation_431 = (rx_frame.data.u8[0] << 8) | rx_frame.data.u8[1];
      break;
    case 0x5A9:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x5AB:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x5C8:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    case 0x5E1:
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      break;
    default:
      break;
  }
}

// The balancing data has a offset that needs stripping
static int32_t decode_balance_word(uint32_t raw) {
  return (int32_t)(raw - 0x80000000u);
}

uint16_t CmfaEvBattery::handle_pid(uint16_t pid, uint32_t value, const uint8_t* data, uint16_t length) {
  // Called by the UDS superclass for every successful PID response. `value` is
  // the big-endian PID value (up to 4 bytes), `data` points at the raw value
  // bytes (without the SID/DID header). Return 0 to continue the scan list.
  switch (pid) {
    case PID_POLL_SOCZ:  // 1 byte, 0.5%, offset 6
      soc_z = data[0] > 6 ? (data[0] - 6) * 50 : 0;
      break;
    case PID_POLL_USOC:
      soc_u = (uint16_t)value;
      break;
    case PID_POLL_SOC_MIN:  // 0.01%, offset 300
      cell_soc_min = (int16_t)((int32_t)value - 300);
      break;
    case PID_POLL_SOC_MAX:  // 0.01%, offset 300
      cell_soc_max = (int16_t)((int32_t)value - 300);
      break;
    case PID_POLL_SOH_AVERAGE:
      soh_average = (uint16_t)value;
      break;
    case PID_POLL_PACK_VOLTAGE:  // 0.1V
      pack_voltage_uds_dV = (uint16_t)value;
      break;
    case PID_POLL_AVERAGE_VOLTAGE_OF_CELLS:
      average_voltage_of_cells = value;
      break;
    case PID_POLL_HIGHEST_CELL_VOLTAGE:
      highest_cell_voltage_mv = (uint16_t)(value * 0.976563f);
      break;
    case PID_POLL_CELL_NUMBER_HIGHEST_VOLTAGE:
      highest_cell_voltage_number = data[0];
      break;
    case PID_POLL_LOWEST_CELL_VOLTAGE:
      lowest_cell_voltage_mv = (uint16_t)(value * 0.976563f);
      break;
    case PID_POLL_CELL_NUMBER_LOWEST_VOLTAGE:
      lowest_cell_voltage_number = data[0];
      break;
    case PID_POLL_CURRENT_OFFSET:
      // Not used
      break;
    case PID_POLL_INSTANT_CURRENT:
      instant_current_raw = value;
      break;
    case PID_POLL_100MS_CURRENT:
      averaged_current_raw = value;
      break;
    case PID_POLL_MAX_REGEN:
      max_regen_power = (uint16_t)value;
      break;
    case PID_POLL_MAX_DISCHARGE_POWER:
      max_discharge_power = (uint16_t)value;
      break;
    case PID_POLL_12V_BATTERY:
      lead_acid_voltage = (uint16_t)((value * 125) / 128);  // 1/1024 V
      break;
    case PID_POLL_AVERAGE_TEMPERATURE:
      average_temperature = (int16_t)((((int32_t)value - 640) * 5) / 8);  // 1/16 degC, offset 40 degC
      break;
    case PID_POLL_MIN_TEMPERATURE:
      minimum_temperature = (int16_t)((((int32_t)value - 640) * 5) / 8);  // 1/16 degC, offset 40 degC
      break;
    case PID_POLL_MAX_TEMPERATURE:
      maximum_temperature = (int16_t)((((int32_t)value - 640) * 5) / 8);  // 1/16 degC, offset 40 degC
      break;
    case PID_POLL_MAX_CHARGE_POWER:
      maximum_charge_power = (uint16_t)value;
      break;
    case PID_POLL_END_OF_CHARGE_FLAG:
      end_of_charge = data[0];
      break;
    case PID_POLL_INTERLOCK_FLAG:
      interlock_flag = data[0];
      break;
    case PID_POLL_SOH_AVAILABLE_POWER_CALCULATION:
      SOH_available_power = (uint16_t)value;
      break;
    case PID_POLL_SOH_GENERATED_POWER_CALCULATION:
      SOH_generated_power = (uint16_t)value;
      break;
    case PID_POLL_CUMULATIVE_ENERGY_WHEN_DISCHARGING:
      cumulative_energy_when_discharging = value;
      break;
    case PID_POLL_CUMULATIVE_ENERGY_WHEN_CHARGING:
      cumulative_energy_when_charging = value;
      break;
    case PID_POLL_CUMULATIVE_ENERGY_IN_REGEN:
      cumulative_energy_in_regen = value;
      break;
    case PID_POLL_BALANCE_CAPACITY_TOTAL:
      balance_capacity_total = decode_balance_word(value);
      if (initial_balance_capacity_total == INT32_MIN)
        initial_balance_capacity_total = balance_capacity_total;
      break;
    case PID_POLL_BALANCE_TIME_TOTAL:
      balance_time_total = decode_balance_word(value);
      if (initial_balance_time_total == INT32_MIN)
        initial_balance_time_total = balance_time_total;
      break;
    case PID_POLL_BALANCE_CAPACITY_SLEEP:
      balance_capacity_sleep = decode_balance_word(value);
      if (initial_balance_capacity_sleep == INT32_MIN)
        initial_balance_capacity_sleep = balance_capacity_sleep;
      break;
    case PID_POLL_BALANCE_TIME_SLEEP:
      balance_time_sleep = decode_balance_word(value);
      if (initial_balance_time_sleep == INT32_MIN)
        initial_balance_time_sleep = balance_time_sleep;
      break;
    case PID_POLL_BALANCE_CAPACITY_WAKE:
      balance_capacity_wake = decode_balance_word(value);
      if (initial_balance_capacity_wake == INT32_MIN)
        initial_balance_capacity_wake = balance_capacity_wake;
      break;
    case PID_POLL_BALANCE_TIME_WAKE:
      balance_time_wake = decode_balance_word(value);
      if (initial_balance_time_wake == INT32_MIN)
        initial_balance_time_wake = balance_time_wake;
      break;
    case PID_POLL_BMS_STATE:
      bms_state = (uint8_t)value;
      break;
    case PID_POLL_SAFETY_MODE_ROOT_CAUSE:
      safety_mode_root_cause = data[0];
      break;
    case PID_POLL_TEMPORISATION:
      temporisation = value;
      break;
    case PID_POLL_PACK_TIME_LIFE:
      pack_time_life = value;
      if (initial_pack_time_life == UINT32_MAX)
        initial_pack_time_life = pack_time_life;
      break;
    case PID_POLL_ABSOLUTE_TIME_SAVED:
      absolute_time_saved = value;
      if (initial_absolute_time_saved == UINT32_MAX)
        initial_absolute_time_saved = absolute_time_saved;
      break;
    case PID_POLL_BALANCE_SWITCHES: {
      // Assumed to use the same encoding as RENAULT-ZOE-2-BATTERY, with the
      // bitmap at the end of the payload, cell 1 in bit 0 of the last byte.
      // May not be correct!
      uint8_t cells = datalayer_battery->info.number_of_cells;
      if (length < (cells + 7) / 8) {
        break;
      }
      for (uint8_t i = 0; i < cells; i++) {
        datalayer_battery->status.cell_balancing_status.set(i, (data[length - 1 - (i >> 3)] >> (i & 7)) & 0x01);
      }
      break;
    }
    default:  //Unknown pid, or a cellvoltage
      uint8_t cellnumber = 0;
      if (pid >= PID_POLL_CELL_1 && pid <= PID_POLL_CELL_31) {  //Cellvoltage PID reply
        cellnumber = (pid - PID_POLL_CELL_1);
      } else if (pid >= PID_POLL_CELL_32 && pid <= PID_POLL_CELL_62) {
        cellnumber = (pid - PID_POLL_CELL_1) - 1;
      } else if (pid >= PID_POLL_CELL_63 && pid <= PID_POLL_CELL_72) {
        cellnumber = (pid - PID_POLL_CELL_1) - 2;
      } else {  //Unknown pid
        break;
      }

      if (cellnumber < MAX_AMOUNT_CELLS) {
        uint16_t cellvoltage_reading = (uint16_t)value;
        if (cellvoltage_reading == 0) {
          //Blown fuse/celltap. Force value to 10mV so user sees this in cellmonitor page. Also fire event
          cellvoltage_reading = 10;
          set_event(EVENT_BATTERY_FUSE, cellnumber, battery_index);
        }
        datalayer_battery->status.cell_voltages_mV[cellnumber] = (uint16_t)(cellvoltage_reading * 0.976563f);
      }

      break;
  }
  // The instantaneous current changes quickly, so sample it every other PID by
  // requesting it out-of-sequence next; the scan list then resumes where it
  // left off when the instant current response comes back (which returns 0).
  if (pid != PID_POLL_INSTANT_CURRENT) {
    return PID_POLL_INSTANT_CURRENT;
  }
  return 0;  //Continue scanning the PID list in order
}

void CmfaEvBattery::update_car_state_frames() {
  // Normal operation keeps the long-standing 0x3D3/0x134 values (HV requested,
  // the BMS closes its contactors). Charging (balancing request) and shutdown
  // use values from a real car. Bytes 4/6 of the real 0x3D3 swap every ~300ms.
  static const uint8_t normal_3D3[8] = {0x47, 0x30, 0x00, 0x02, 0x5D, 0x80, 0x5D, 0xE7};
  static const uint8_t charging_3D3[8] = {0x47, 0x1F, 0x00, 0x02, 0x5D, 0x20, 0xB2, 0xD9};
  static const uint8_t shutdown_3D3[8] = {0x44, 0x1E, 0x00, 0x01, 0x5D, 0xA0, 0xB2, 0xCB};
  static const uint8_t normal_134[8] = {0x90, 0x8A, 0x7E, 0x3E, 0xB2, 0x4C, 0x80, 0x00};
  static const uint8_t charging_134[8] = {0x91, 0x8A, 0xD2, 0x3F, 0xC2, 0x4C, 0x80, 0x00};

  const bool charging = (car_mode == CAR_MODE_CHARGING);
  const bool shutdown = (sleep_phase == SLEEP_SHUTDOWN);

  if (shutdown) {
    memcpy(CMFA_3D3.data.u8, shutdown_3D3, 8);
  } else {
    memcpy(CMFA_3D3.data.u8, charging ? charging_3D3 : normal_3D3, 8);
  }
  if ((shutdown || charging) && (counter_100ms % 6) >= 3) {
    CMFA_3D3.data.u8[4] = 0xB2;
    CMFA_3D3.data.u8[6] = 0x5D;
  }
  memcpy(CMFA_134.data.u8, charging ? charging_134 : normal_134, 8);

  CMFA_3D4.data.u8[6] = charging ? 0x97 : 0x80;
  CMFA_3D4.data.u8[7] = charging ? 0x22 : 0x04;

  if (shutdown) {
    CMFA_3D5.data.u8[3] = 0xE0;
  } else {
    CMFA_3D5.data.u8[3] = charging ? 0x60 : 0x00;
  }

  CMFA_443.data.u8[1] = (CMFA_443.data.u8[1] + 0x14) & 0x3F;  // Counter
}

void CmfaEvBattery::update_vehicle_time() {
  // Start from the time the BMS last saved (or its own clock if that was never
  // set), and count up in real minutes.
  if (!vehicle_time_valid) {
    if (initial_absolute_time_saved == UINT32_MAX || initial_pack_time_life == UINT32_MAX) {
      return;  // Not read yet
    }
    vehicle_time_sent = initial_absolute_time_saved ? initial_absolute_time_saved : initial_pack_time_life;
    vehicle_time_last_minute_ms = millis();
    vehicle_time_valid = true;
  }
  // Count minute by minute, so that the time doesn't jump back when millis() wraps
  while (millis() - vehicle_time_last_minute_ms >= 60000UL) {
    vehicle_time_last_minute_ms += 60000UL;
    vehicle_time_sent++;
  }
  CMFA_3D4.data.u8[3] = (vehicle_time_sent >> 16) & 0xFF;
  CMFA_3D4.data.u8[4] = (vehicle_time_sent >> 8) & 0xFF;
  CMFA_3D4.data.u8[5] = vehicle_time_sent & 0xFF;
}

void CmfaEvBattery::begin_sleep(const char* reason) {
  if (sleep_phase != SLEEP_AWAKE) {
    return;
  }
  sleep_phase = SLEEP_STOPPING;
  sleep_phase_started_ms = millis();
  sleep_low_current_since_ms = 0;
  bms_went_silent = false;
  last_sequence_status = String(reason) + ": waiting for current <= 1A";
  logging.printf("CMFA: %s, putting BMS to sleep\n", reason);
}

void CmfaEvBattery::finish_sleep(const char* reason) {
  sleep_phase = SLEEP_AWAKE;
  last_sequence_status = String(reason) + " at " + String(millis() / 1000) + "s";
  logging.printf("CMFA: %s\n", last_sequence_status.c_str());
}

void CmfaEvBattery::handle_sleep(unsigned long currentMillis) {
  switch (sleep_phase) {
    case SLEEP_STOPPING: {
      // Power limits are zero (see update_values), wait for the current to settle.
      if (abs(datalayer_battery->status.current_dA) <= SLEEP_MAX_CURRENT_DA) {
        if (sleep_low_current_since_ms == 0) {
          sleep_low_current_since_ms = currentMillis;
        } else if (currentMillis - sleep_low_current_since_ms >= SLEEP_STOP_SETTLE_MS) {
          sleep_phase = SLEEP_SHUTDOWN;
          sleep_phase_started_ms = currentMillis;
          last_sequence_status = "Sending shutdown sequence";
        }
      } else {
        sleep_low_current_since_ms = 0;
        if (currentMillis - sleep_phase_started_ms >= SLEEP_STOP_MAX_WAIT_MS) {
          finish_sleep("Aborted, current still flowing after 30s");
        }
      }
      break;
    }
    case SLEEP_SHUTDOWN:
      if (currentMillis - sleep_phase_started_ms >= SLEEP_SHUTDOWN_MS) {
        sleep_phase = SLEEP_SILENT;
        sleep_phase_started_ms = currentMillis;
        last_sequence_status = "Sleeping (30s silent)";
      }
      break;
    case SLEEP_SILENT:
      if (!bms_went_silent && (currentMillis - last_rx_ms) >= BMS_SILENT_THRESHOLD_MS) {
        bms_went_silent = true;
        logging.printf("CMFA: BMS silent %lums after shutdown\n", currentMillis - sleep_phase_started_ms);
      }
      if (currentMillis - sleep_phase_started_ms >= SLEEP_SILENT_MS) {
        finish_sleep(bms_went_silent ? "Woken after sleep" : "Woken, but the BMS never went silent");
      }
      break;
    default:
      break;
  }

  if (allows_contactor_closing) {
    // Stop asking for closed contactors once the BMS is being shut down.
    *allows_contactor_closing = (sleep_phase == SLEEP_AWAKE || sleep_phase == SLEEP_STOPPING);
  }
}

void CmfaEvBattery::reset_NVROL() {
  if (sleep_phase != SLEEP_AWAKE) {
    return;
  }
  if (start_sequence(CMFA_STATE_NVROL_START)) {
    last_sequence_status = "NVROL: started";
  }
}

// --- DTC read/clear on both controllers (as on the Zoe Gen2) ---

// Response timeouts in 100ms ticks (match the UdsCanBattery defaults)
static constexpr uint16_t DTC_TIMEOUT_SESSION = 10;
static constexpr uint16_t DTC_TIMEOUT_READ = 20;
static constexpr uint16_t DTC_TIMEOUT_CLEAR = 25;

void CmfaEvBattery::read_DTC() {
  start_sequence(CMFA_STATE_DTC_READ_START);
}

void CmfaEvBattery::reset_DTC() {
  start_sequence(CMFA_STATE_DTC_CLEAR_START);
}

void CmfaEvBattery::set_uds_target(bool lbc2) {
  uds_address = lbc2 ? LBC2_UDS_REQUEST_ID : LBC_UDS_REQUEST_ID;
  uds_response_address = lbc2 ? LBC2_UDS_RESPONSE_ID : LBC_UDS_RESPONSE_ID;
  uds_current_response_address = 0;
}

uint16_t CmfaEvBattery::next_dtc_step(uint16_t state, bool answered) {
  switch (state) {
    case CMFA_STATE_DTC_READ_START:
      return CMFA_STATE_DTC_READ_LBC;
    case CMFA_STATE_DTC_READ_LBC:
      return CMFA_STATE_DTC_READ_LBC2;
    case CMFA_STATE_DTC_CLEAR_START:
      return CMFA_STATE_DTC_CLEAR_LBC_SESSION;
    case CMFA_STATE_DTC_CLEAR_LBC_SESSION:
      return answered ? CMFA_STATE_DTC_CLEAR_LBC : CMFA_STATE_DTC_CLEAR_LBC2_SESSION;
    case CMFA_STATE_DTC_CLEAR_LBC:
      return CMFA_STATE_DTC_CLEAR_LBC2_SESSION;
    case CMFA_STATE_DTC_CLEAR_LBC2_SESSION:
      return answered ? CMFA_STATE_DTC_CLEAR_LBC2 : 0;
    default:
      return 0;
  }
}

void CmfaEvBattery::send_dtc_step(uint16_t state) {
  static const uint8_t read_active_or_confirmed[] = {0x02, 0x09};
  static const uint8_t extended_session[] = {0x03};
  static const uint8_t all_dtcs[] = {0xFF, 0xFF, 0xFF};

  bool sent = false;
  switch (state) {
    case CMFA_STATE_DTC_READ_LBC:
    case CMFA_STATE_DTC_READ_LBC2:
      set_uds_target(state == CMFA_STATE_DTC_READ_LBC2);
      sent = send_sequence_message(state, SID::ReadDTCInformation, read_active_or_confirmed,
                                   sizeof(read_active_or_confirmed), DTC_TIMEOUT_READ);
      break;
    case CMFA_STATE_DTC_CLEAR_LBC_SESSION:
    case CMFA_STATE_DTC_CLEAR_LBC2_SESSION:
      set_uds_target(state == CMFA_STATE_DTC_CLEAR_LBC2_SESSION);
      sent = send_sequence_message(state, SID::DiagnosticSessionControl, extended_session, sizeof(extended_session),
                                   DTC_TIMEOUT_SESSION);
      break;
    case CMFA_STATE_DTC_CLEAR_LBC:
    case CMFA_STATE_DTC_CLEAR_LBC2:
      // Same controller as the session step before it
      sent =
          send_sequence_message(state, SID::ClearDiagnosticInformation, all_dtcs, sizeof(all_dtcs), DTC_TIMEOUT_CLEAR);
      break;
    default:
      break;
  }
  if (!sent) {
    // Sequence over (or the send was refused), the PID scan talks to the LBC
    set_uds_target(false);
  }
}

void CmfaEvBattery::advance_dtc_sequence(uint16_t state, bool answered) {
  const uint16_t next = next_dtc_step(state, answered);
  send_dtc_step(next);
  if (next == 0 && state >= CMFA_STATE_DTC_CLEAR_START) {
    // Read back after a clear, so the page shows what's left
    start_sequence(CMFA_STATE_DTC_READ_START);
  }
}

String CmfaEvBattery::get_uds_dtc_html() {
  if (dtc == nullptr) {
    return String();
  }
  // The JSON loader goes with the first section that draws a table
  const bool lbc_has_table = BatteryHtmlRenderer::dtc_section_has_table(*dtc);
  String content = BatteryHtmlRenderer::render_dtc_section_html(
      *dtc, get_dtc_json_filename(), get_dtc_standard_code_string(), "LBC Diagnostic Trouble Codes", true);
  content +=
      BatteryHtmlRenderer::render_dtc_section_html(dtc_lbc2, get_dtc_json_filename(), get_dtc_standard_code_string(),
                                                   "LBC2 Diagnostic Trouble Codes", !lbc_has_table);
  return content;
}

void CmfaEvBattery::on_uds_sequence_step(uint16_t state, uint8_t sid, const uint8_t* data, uint16_t len) {
  static const uint8_t extended_session[] = {0x03};
  static const uint8_t routine_B009[] = {0x01, 0xB0, 0x09};
  // Enable temporisation before sleep (as on the Zoe Gen2)
  static const uint8_t write_9281[] = {0x92, 0x81, 0x01};

  const bool negative = (sid == kNegativeResponseSid);

  if (state >= CMFA_STATE_DTC_READ_START) {
    if (state == CMFA_STATE_DTC_READ_LBC || state == CMFA_STATE_DTC_READ_LBC2) {
      DATALAYER_BATTERY_DTC_TYPE* target = (state == CMFA_STATE_DTC_READ_LBC) ? dtc : &dtc_lbc2;
      if (negative) {
        target->dtc_read_failed = true;
        target->dtc_last_read_millis = millis();
      } else {
        handle_dtc_response(data, len, target);
      }
    } else if (negative) {
      logging.printf("CMFA: DTC clear step %u rejected (NRC 0x%02X)\n", state, len >= 3 ? data[2] : 0);
    }
    // Any reply shows the controller is there, so its clear is still attempted
    // even if it refused the session.
    advance_dtc_sequence(state, true);
    return;
  }

  if (state != CMFA_STATE_NVROL_START && state != CMFA_STATE_NVROL_WRITE_TEMPORISATION && negative) {
    last_sequence_status = "NVROL: rejected at step " + String(state) + " (NRC " + hex8(len >= 3 ? data[2] : 0) + ")";
    logging.printf("CMFA: %s\n", last_sequence_status.c_str());
    return;
  }

  switch (state) {
    case CMFA_STATE_NVROL_START:
      last_sequence_status = "NVROL: sent 10 03";
      send_sequence_message(CMFA_STATE_NVROL_SESSION_1, SID::DiagnosticSessionControl, extended_session,
                            sizeof(extended_session));
      break;
    case CMFA_STATE_NVROL_SESSION_1:
      last_sequence_status = "NVROL: sent 31 01 B0 09";
      send_sequence_message(CMFA_STATE_NVROL_ROUTINE, SID::RoutineControl, routine_B009, sizeof(routine_B009), 20);
      break;
    case CMFA_STATE_NVROL_ROUTINE:
      last_sequence_status = "NVROL: sent second 10 03";
      send_sequence_message(CMFA_STATE_NVROL_SESSION_2, SID::DiagnosticSessionControl, extended_session,
                            sizeof(extended_session));
      break;
    case CMFA_STATE_NVROL_SESSION_2:
      last_sequence_status = "NVROL: sent 2E 92 81 01";
      send_sequence_message(CMFA_STATE_NVROL_WRITE_TEMPORISATION, SID::WriteDataByIdentifier, write_9281,
                            sizeof(write_9281));
      break;
    case CMFA_STATE_NVROL_WRITE_TEMPORISATION:
      // The NVROL reset itself is done, so sleep even if the write was refused.
      if (negative) {
        logging.printf("CMFA: temporisation write refused (NRC 0x%02X)\n", len >= 3 ? data[2] : 0);
      }
      begin_sleep("NVROL reset");
      break;
    default:
      break;
  }
}

void CmfaEvBattery::on_uds_sequence_timeout(uint16_t state) {
  if (state >= CMFA_STATE_DTC_READ_START) {
    if (state == CMFA_STATE_DTC_READ_LBC || state == CMFA_STATE_DTC_READ_LBC2) {
      DATALAYER_BATTERY_DTC_TYPE* target = (state == CMFA_STATE_DTC_READ_LBC) ? dtc : &dtc_lbc2;
      target->dtc_read_failed = true;
      target->dtc_last_read_millis = millis();
    }
    // A silent controller doesn't stop the other one from being handled
    advance_dtc_sequence(state, false);
    return;
  }
  if (state >= CMFA_STATE_NVROL_SESSION_1 && state <= CMFA_STATE_NVROL_WRITE_TEMPORISATION) {
    last_sequence_status = "NVROL: timed out at step " + String(state);
    logging.printf("CMFA: %s\n", last_sequence_status.c_str());
  }
}

void CmfaEvBattery::transmit_can(unsigned long currentMillis) {
  handle_sleep(currentMillis);

  if (sleep_phase == SLEEP_SILENT) {
    return;  // Send nothing so the BMS goes to sleep
  }

  // Send 10ms CAN Message
  if (currentMillis - previousMillis10ms >= INTERVAL_10_MS) {
    previousMillis10ms = currentMillis;
    if (sleep_phase != SLEEP_SHUTDOWN) {
      // During shutdown the car only keeps sending 0x135
      transmit_can_frame(&CMFA_1EA);
      transmit_can_frame(&CMFA_134);
      transmit_can_frame(&CMFA_125);
    }
    transmit_can_frame(&CMFA_135);

    CMFA_135.data.u8[1] = content_135[counter_10ms];
    CMFA_125.data.u8[3] = content_125[counter_10ms];
    counter_10ms = (counter_10ms + 1) % 16;  // counter_10ms cycles between 0-1-2-3..15-0-1...
  }
  // Send 100ms CAN Message
  if (currentMillis - previousMillis100ms >= INTERVAL_100_MS) {
    previousMillis100ms = currentMillis;
    counter_100ms++;
    update_car_state_frames();
    update_vehicle_time();

    transmit_can_frame(&CMFA_3D3);
    if (vehicle_time_valid) {
      transmit_can_frame(&CMFA_3D4);
    }
    transmit_can_frame(&CMFA_3D5);
    if (sleep_phase != SLEEP_SHUTDOWN) {
      transmit_can_frame(&CMFA_59B);
      transmit_can_frame(&CMFA_42B);
      transmit_can_frame(&CMFA_442);
      transmit_can_frame(&CMFA_443);
      transmit_can_frame(&CMFA_511);
    }
  }
  // Send 1s CAN Message
  if (currentMillis - previousMillis1s >= INTERVAL_1_S) {
    previousMillis1s = currentMillis;
    if (sleep_phase != SLEEP_SHUTDOWN) {
      transmit_can_frame(&CMFA_69F);
    }
  }

  if (sleep_phase == SLEEP_SHUTDOWN) {
    return;  // No UDS while shutting down
  }

  // UDS PID polling and DTC handling
  transmit_uds_can(currentMillis);
}

void CmfaEvBattery::setup(void) {  // Performs one time setup at startup
  // UDS: send requests to 0x79B, accept replies from the BMS on 0x7BB.
  setup_uds(LBC_UDS_REQUEST_ID, LBC_UDS_RESPONSE_ID);

  static const uint16_t pid_scan_list[] = {
      // Read the pack times first, 0x3D4 (vehicle clock) is sent once these are known
      PID_POLL_ABSOLUTE_TIME_SAVED,
      PID_POLL_PACK_TIME_LIFE,
      PID_POLL_SOH_AVERAGE,
      PID_POLL_PACK_VOLTAGE,
      PID_POLL_AVERAGE_VOLTAGE_OF_CELLS,
      PID_POLL_HIGHEST_CELL_VOLTAGE,
      PID_POLL_LOWEST_CELL_VOLTAGE,
      PID_POLL_CELL_NUMBER_HIGHEST_VOLTAGE,
      PID_POLL_CELL_NUMBER_LOWEST_VOLTAGE,
      PID_POLL_12V_BATTERY,
      PID_POLL_CUMULATIVE_ENERGY_WHEN_CHARGING,
      PID_POLL_CUMULATIVE_ENERGY_WHEN_DISCHARGING,
      PID_POLL_CUMULATIVE_ENERGY_IN_REGEN,
      PID_POLL_SOCZ,
      PID_POLL_USOC,
      PID_POLL_SOC_MIN,
      PID_POLL_SOC_MAX,
      PID_POLL_CURRENT_OFFSET,
      PID_POLL_100MS_CURRENT,
      PID_POLL_INSTANT_CURRENT,
      PID_POLL_MAX_REGEN,
      PID_POLL_MAX_DISCHARGE_POWER,
      PID_POLL_MAX_CHARGE_POWER,
      PID_POLL_AVERAGE_TEMPERATURE,
      PID_POLL_MIN_TEMPERATURE,
      PID_POLL_MAX_TEMPERATURE,
      PID_POLL_END_OF_CHARGE_FLAG,
      PID_POLL_INTERLOCK_FLAG,
      PID_POLL_BALANCE_CAPACITY_TOTAL,
      PID_POLL_BALANCE_TIME_TOTAL,
      PID_POLL_BALANCE_CAPACITY_SLEEP,
      PID_POLL_BALANCE_TIME_SLEEP,
      PID_POLL_BALANCE_CAPACITY_WAKE,
      PID_POLL_BALANCE_TIME_WAKE,
      PID_POLL_BMS_STATE,
      PID_POLL_SAFETY_MODE_ROOT_CAUSE,
      PID_POLL_TEMPORISATION,
      PID_POLL_SOH_AVAILABLE_POWER_CALCULATION,
      PID_POLL_SOH_GENERATED_POWER_CALCULATION,
      PID_POLL_BALANCE_SWITCHES,
      PID_POLL_CELL_1,
      PID_POLL_CELL_2,
      PID_POLL_CELL_3,
      PID_POLL_CELL_4,
      PID_POLL_CELL_5,
      PID_POLL_CELL_6,
      PID_POLL_CELL_7,
      PID_POLL_CELL_8,
      PID_POLL_CELL_9,
      PID_POLL_CELL_10,
      PID_POLL_CELL_11,
      PID_POLL_CELL_12,
      PID_POLL_CELL_13,
      PID_POLL_CELL_14,
      PID_POLL_CELL_15,
      PID_POLL_CELL_16,
      PID_POLL_CELL_17,
      PID_POLL_CELL_18,
      PID_POLL_CELL_19,
      PID_POLL_CELL_20,
      PID_POLL_CELL_21,
      PID_POLL_CELL_22,
      PID_POLL_CELL_23,
      PID_POLL_CELL_24,
      PID_POLL_CELL_25,
      PID_POLL_CELL_26,
      PID_POLL_CELL_27,
      PID_POLL_CELL_28,
      PID_POLL_CELL_29,
      PID_POLL_CELL_30,
      PID_POLL_CELL_31,
      PID_POLL_CELL_32,
      PID_POLL_CELL_33,
      PID_POLL_CELL_34,
      PID_POLL_CELL_35,
      PID_POLL_CELL_36,
      PID_POLL_CELL_37,
      PID_POLL_CELL_38,
      PID_POLL_CELL_39,
      PID_POLL_CELL_40,
      PID_POLL_CELL_41,
      PID_POLL_CELL_42,
      PID_POLL_CELL_43,
      PID_POLL_CELL_44,
      PID_POLL_CELL_45,
      PID_POLL_CELL_46,
      PID_POLL_CELL_47,
      PID_POLL_CELL_48,
      PID_POLL_CELL_49,
      PID_POLL_CELL_50,
      PID_POLL_CELL_51,
      PID_POLL_CELL_52,
      PID_POLL_CELL_53,
      PID_POLL_CELL_54,
      PID_POLL_CELL_55,
      PID_POLL_CELL_56,
      PID_POLL_CELL_57,
      PID_POLL_CELL_58,
      PID_POLL_CELL_59,
      PID_POLL_CELL_60,
      PID_POLL_CELL_61,
      PID_POLL_CELL_62,
      PID_POLL_CELL_63,
      PID_POLL_CELL_64,
      PID_POLL_CELL_65,
      PID_POLL_CELL_66,
      PID_POLL_CELL_67,
      PID_POLL_CELL_68,
      PID_POLL_CELL_69,
      PID_POLL_CELL_70,
      PID_POLL_CELL_71,
      PID_POLL_CELL_72,
  };
  set_pid_scan_list(pid_scan_list, sizeof(pid_scan_list) / sizeof(pid_scan_list[0]));

  strncpy(datalayer.system.info.battery_protocol, Name, 63);
  datalayer.system.info.battery_protocol[63] = '\0';
  if (allows_contactor_closing) {
    *allows_contactor_closing = true;
  }
  datalayer_battery->info.number_of_cells = 72;
  datalayer_battery->info.max_design_voltage_dV = MAX_PACK_VOLTAGE_DV;
  datalayer_battery->info.min_design_voltage_dV = MIN_PACK_VOLTAGE_DV;
  datalayer_battery->info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_MV;
  datalayer_battery->info.min_cell_voltage_mV = MIN_CELL_VOLTAGE_MV;
  datalayer_battery->info.max_cell_voltage_deviation_mV = MAX_CELL_DEVIATION_MV;
}
