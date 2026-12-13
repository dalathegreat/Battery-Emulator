#include "FIAT-500E-BATTERY.h"
#include <Arduino.h>
#include "../communication/can/comm_can.h"
#include "../datalayer/datalayer.h"
#include "../devboard/utils/events.h"
#include "../devboard/utils/logging.h"

#ifndef SMALL_FLASH_DEVICE

/* Fiat 500e (2020+, FCA "500BEV", 200/400km) battery pack.

Required:
 - 12V supply and KL15/ignition wake input
 - HVIL loop (PWM signal out and back in)

Optional:
  - The hardwired EVCU contactor command (HVBS pin 5, 3.5 ms PWM, 70 % close /
    30 % open) which sets U1486 if missing.

BPCM broadcast frames (can0): 0x0E0 0x107 0x150 0x151 0x1D0 0x220 0x2C3 0x2C4 0x2C6 0x305 0x306
0x307 0x312 0x352 0x353 0x354 0x356 0x3E8 0x3EA 0x3EB 0x3EC 0x3ED 0x63F. Decoded so far:
  - 0x150 (10 ms):
      bytes 1-2: pack current, ((b1 & 0x7F) << 8 | b2) x 0.1 A - 512 A, + = DISCHARGE (opposite to
        DID A00A). The BPCM's processed current (follows a step within ~50 ms). b1 bit 7 is a flag.
      bytes 3-4: pack voltage (sum of the cells), ((b3 << 8 | b4) & 0x0FFF) + 1800, 0.1 V. b3 bits 7:6
        are flags (01 with the vehicle frames present, 10 without; the value is valid in both: the
        real log, a 96s pack, reads 381.8 V = 96 x its 3.977 V average cell). Bytes 3-4 are 0 at start-up.
      byte 5 bits 1:0: contactor state, 0 open / 1 precharging / 2 closed.
  - 0x220 (100 ms): bytes 0-1 / 2-3 / 4-5 (13 bits, big-endian) = average / max / min cell voltage, mV.
  - 0x2C4 (1 s): byte 7 = balancing status, 0x01 idle / 0x04 balancing (0x00 during start-up);
    bytes 0-6 always 0
  - 0x353 (100 ms): bytes 4-5 = capacity, 0.1 Ah: the BPCM's capacity estimate clamped to its
    calibrated maximum (60.0 Ah on the 108s pack; 111.9 Ah in a 96s pack's log); 2047 = invalid.
  - 0x305 (100 ms): the six current limits of DID A020 at 0.6 raw per A (1.67 A/bit): charge
    short-term / mid / continuous = bytes 5 / 1 / 4, discharge = bytes 3 / 2 / 6. Ramped by the
    BPCM after start-up; all 0 while it isn't ready (byte 7 = 7E/7F then).
  - 0x2C3 (1 s): bytes 2-3 / 4-5 / 6-7 = min / max / average cell SOC expressed as the matching
    open-circuit voltage, mV - 1500 (0 % = 3206 mV, 100 % = 4212 mV).
  - 0x306 (100 ms): SOC, the same value as DID A010 bytes 0 and 2-5. Bytes 4 and 5 = SOC at
    100/255 %/bit (0xFF = 100 %); bytes 6-7 & 0x0FFF = the same at 100/4080 %/bit, bit 15 = flag
    (set in the first frame, 0x8800, and while the BPCM has some faults). It holds its value while
    the BPCM has a current-sensor plausibility fault.
  - 0x307 (100 ms): bytes 0-1 = coolant inlet/outlet, bytes 4 / 5 / 6 = min / max / average module
    temperature, deg C + 40; FF = invalid. (0x1D0 byte 0 also carries the max.)

Balancing is decided by the BPCM itself (cells >= 2 % SOC and >= 5 mV above the lowest cell for
225 s of a 300 s window; odd/even cells alternate every 3 s). It is reported by 0x2C4 byte 7
(0x04 = balancing) and DID A070 byte 26 (number of cells with a balance request). The per-cell
switch bitmap is only on the BPCM's second CAN bus (0x550/0x551), not read here.

Isolation: DID A016 = the BPCM's switched-resistor isolation measurement, kOhm, as two triples
(HV+ side, HV- side, total): bytes 0-5 = last result with the contactors closed, bytes 6-11 = last
result with them open; 4194 = not measured. These are the BPCM's own values before its calibration
curve (1 MOhm reads ~1218, 2 MOhm ~2032, 10 MOhm ~8542). Its fault threshold (P1E1B)
is 500 Ohm/V after that curve.

SOH: DID A330 = history of the BPCM's SOH estimates, 27 x u16 at 0.1 %, oldest first, unused slots
0 (stored in NvM as floats, -1e7 = empty); the integration reports the last non-zero entry. A332
is a second, less often updated history of the same kind; A334 / A335 hold one value / timestamp
per A330 entry.

Pack variant: the pack exists as 108s1p (60 Ah, 23.8 kWh) and 96s2p (120 Ah, 42 kWh), with the same
CAN interface. DID A029 bytes 3-4 hold the calibrated nominal capacity (0.1 Ah). Until it has been read the integration reports the 
widest voltage range of the two variants and zero charge/discharge power.
*/

uint8_t Fiat500eBattery::crc8_j1850(const uint8_t* data, uint8_t len) {
  uint8_t crc = 0xFF;
  for (uint8_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; b++) {
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x1D) : (uint8_t)(crc << 1);
    }
  }
  return crc ^ 0xFF;
}

void Fiat500eBattery::send_e2e_frame(CAN_frame& frame, uint8_t counter_byte, uint8_t crc_byte) {
  frame.data.u8[counter_byte] = (frame.data.u8[counter_byte] & 0x0F) | (uint8_t)(e2e_counter << 4);
  frame.data.u8[crc_byte] = crc8_j1850(frame.data.u8, crc_byte);
  transmit_can_frame(&frame);
}

void Fiat500eBattery::update_values() {
  if (bc_soc_read) {
    // 0x306 bytes 6-7: 4080 = 100 %. The SOC saturates at 100 % when full (the charge limit reaches 0
    // ~25 s later) and stops at 0 % without wrapping.
    datalayer_battery->status.real_soc = min((uint32_t)bc_soc_raw * 10000 / 4080, (uint32_t)10000);
  }

  // Low-voltage guard. Below ~3.20 V per cell at rest the BPCM does not re-estimate its SOC from the
  // cell voltage (0 % OCV is ~3.21 V); it keeps the stored value, which can be anything up to ~100 %,
  // and its discharge limits follow that SOC down to the 2.80 V cell minimum. So when the lowest cell
  // stays below LOW_CELL_GUARD_MV for LOW_CELL_GUARD_UPDATES updates (~1 s each, filtering out sag
  // under load), report 0 % and no discharge power until it recovers to LOW_CELL_RELEASE_MV.
  if (bc_cell_min_mV > 0 && bc_cell_min_mV < LOW_CELL_GUARD_MV) {
    if (low_cell_count < LOW_CELL_GUARD_UPDATES) {
      low_cell_count++;
    }
    if (low_cell_count >= LOW_CELL_GUARD_UPDATES) {
      low_cell_guard = true;
    }
  } else {
    low_cell_count = 0;
    if (bc_cell_min_mV >= LOW_CELL_RELEASE_MV) {
      low_cell_guard = false;
    }
  }
  if (low_cell_guard) {
    datalayer_battery->status.real_soc = 0;
  }

  // DID A330, last estimate; 100 % until it has been read
  datalayer_battery->status.soh_pptt = soh_read ? min((uint32_t)soh_permille * 10, (uint32_t)10000) : 10000;

  if (bc_pack_voltage_dV > 0) {
    datalayer_battery->status.voltage_dV = bc_pack_voltage_dV;
  }

  datalayer_battery->status.current_dA = bc_current_dA;  // + = charging

  datalayer_battery->status.remaining_capacity_Wh = static_cast<uint32_t>(
      (static_cast<double>(datalayer_battery->status.real_soc) / 10000) * datalayer_battery->info.total_capacity_Wh);

  if (bc_limits_read && bc_pack_voltage_dV > 0) {
    // Most conservative of the three limits. raw / 0.6 = A; A x pack voltage (0.1 V) -> W
    uint8_t chg = min(bc_charge_limit_raw[0], min(bc_charge_limit_raw[1], bc_charge_limit_raw[2]));
    uint8_t dis = min(bc_discharge_limit_raw[0], min(bc_discharge_limit_raw[1], bc_discharge_limit_raw[2]));
    datalayer_battery->status.max_charge_power_W = (uint32_t)chg * bc_pack_voltage_dV / 6;
    datalayer_battery->status.max_discharge_power_W = (uint32_t)dis * bc_pack_voltage_dV / 6;
  }
  if (number_of_cells == 0) {
    // Variant not identified yet (DID A029): no current either way
    datalayer_battery->status.max_charge_power_W = 0;
    datalayer_battery->status.max_discharge_power_W = 0;
  }
  if (low_cell_guard) {
    datalayer_battery->status.max_discharge_power_W = 0;  // charging stays allowed
  }

  if (bc_temps_valid) {
    datalayer_battery->status.temperature_min_dC = bc_temp_min_C * 10;
    datalayer_battery->status.temperature_max_dC = bc_temp_max_C * 10;
  }

  if (bc_cell_max_mV > 0 && bc_cell_max_mV < 5000) {
    datalayer_battery->status.cell_max_voltage_mV = bc_cell_max_mV;
  }
  if (bc_cell_min_mV > 0 && bc_cell_min_mV < 5000) {
    datalayer_battery->status.cell_min_voltage_mV = bc_cell_min_mV;
  }
}

// BPCM balancing thresholds
static const float BAL_SOC_THR[8] = {0, 40, 60, 100, 2.5f, 2.0f, 2.0f, 2.5f};  // % above the lowest cell SOC
static const float BAL_MV_THR[8] = {0, 25, 45, 100, 25, 5, 5, 30};             // mV above the lowest cell

static float bal_threshold(const float* t, float soc) {
  if (soc <= t[0])
    return t[4];
  for (int i = 1; i < 4; i++) {
    if (soc <= t[i])
      return t[i + 3] + (t[i + 4] - t[i + 3]) * (soc - t[i - 1]) / (t[i] - t[i - 1]);
  }
  return t[7];
}

template <typename T>
inline String& operator<<(String& str, const T& value) {
  str += value;
  return str;
}

String Fiat500eBattery::get_uds_info_html() {
  String content;
  content.reserve(1600);
  // clang-format off
  // Raw BPCM SOC (0x306): the source value before the low-voltage guard, which force-zeroes the
  // reported real_soc. Voltage/current/cell min+max/temp min+max are already on the status cards, so
  // only the values those cards don't carry (cell + temp averages) are repeated here.
  content << "<h4>BPCM SOC (0x306): ";
  if (bc_soc_read) content << bc_soc_raw * 100.0 / 4080 << " %</h4>";
  else             content << "not received yet</h4>";
  content << "<h4>Cell average: " << bc_cell_avg_mV << " mV</h4>";
  content << "<h4>Charge current limits: ";
  for (int i = 0; i < 3; i++) content << (i ? " / " : "") << (int)(bc_charge_limit_raw[i] / 0.6);
  content << " A</h4><h4>Discharge current limits: ";
  for (int i = 0; i < 3; i++) content << (i ? " / " : "") << (int)(bc_discharge_limit_raw[i] / 0.6);
  content << " A (short-term / mid / continuous)</h4>";
  content << "<h4>Temperature average: ";
  if (bc_temps_valid) content << bc_temp_avg_C << " &deg;C";
  else                content << "not valid yet";
  content << "</h4>";
  content << "<h4>Pack variant (A029): ";
  if (number_of_cells)               content << number_of_cells << "s, " << nominal_capacity_dAh / 10 << " Ah nominal";
  else if (nominal_capacity_dAh)     content << "UNKNOWN nominal capacity " << nominal_capacity_dAh / 10.0 << " Ah: no current allowed";
  else                               content << "not read yet: no current allowed";
  content << "</h4>";
  content << "<h4>SOH (A330, last estimate): ";
  if (soh_read) content << soh_permille / 10.0 << " %</h4>";
  else          content << "not read yet</h4>";
  content << "<h4>Contactors: ";
  if (!contactor_enable_read)        content << "enable flag (DID A004) not read yet";
  else if (contactor_enable == 0xFF) content << "enabled (DID A004 = FF)";
  else {
    char hex[4];
    snprintf(hex, sizeof(hex), "%02X", contactor_enable);
    content << "DISABLED for service (DID A004 = " << hex << ")";
  }
  content << "</h4>";
  content << "<h4>Low-voltage guard: "
          << (low_cell_guard ? "ACTIVE (lowest cell below " : "inactive (trips below ") << LOW_CELL_GUARD_MV
          << " mV: SOC 0 %, no discharge)</h4>";
  content << "<h4>Contactor state: ";
  if (!bc_contactor_state_read)       content << "not received yet";
  else if (bc_contactor_state == 0)   content << "open";
  else if (bc_contactor_state == 1)   content << "precharging";
  else if (bc_contactor_state == 2)   content << "closed";
  else                                content << "unknown (3)";
  content << "</h4>";
  content << "<h4>Balancing: ";
  if (!bc_balancing_status_read)          content << "status not received yet";
  else if (bc_balancing_status == 0x04)   content << "active";
  else if (bc_balancing_status == 0x01)   content << "inactive";
  else if (bc_balancing_status == 0x00)   content << "not reported yet (start-up)";
  else {
    char hex[8];
    snprintf(hex, sizeof(hex), "0x%02X", bc_balancing_status);
    content << "unknown status " << hex;
  }
  content << "</h4><h4>Cells balancing: ";
  if (balancing_cells_read) content << balancing_cells;
  else                      content << "not read yet";
  content << "</h4>";
  balancing_html(content);
  // Isolation (DID A016): the current value is the triple for the present contactor state (0x150)
  int now = (bc_contactor_state_read && bc_contactor_state == 2) ? 0 : 1;
  content << "<h4>Isolation now (contactors " << (now == 0 ? "closed" : "open") << "): ";
  if (!iso_valid[now]) content << "not measured yet";
  else content << iso_kohm[now][2] << " kOhm (HV+ " << iso_kohm[now][0] << " / HV- " << iso_kohm[now][1] << " kOhm)";
  content << "</h4><h4>Isolation lowest, contactors open: ";
  if (!iso_valid[1]) content << "not measured yet";
  else content << iso_min_kohm[1] << " kOhm";
  content << "</h4><h4>Isolation lowest, contactors closed: ";
  if (!iso_valid[0]) content << "not measured yet";
  else content << iso_min_kohm[0] << " kOhm";
  content << "</h4>";
  // clang-format on
  return content;
}

// Balancing preconditions and per-cell SOC (DIDs B004..B00C). The BPCM requests balancing for a cell
// whose SOC is >= 2-2.5 % above the lowest cell's AND whose voltage is >= 5-30 mV above the lowest
// cell's (thresholds by that cell's SOC), for > 225 s of a 300 s window; it also needs its internal
// permission (no AFE faults etc.), which isn't visible from outside.
void Fiat500eBattery::balancing_html(String& content) {
  const int n = number_of_cells;
  const uint16_t all = (1 << ((n + 11) / 12)) - 1;
  content << "<h4>Balancing preconditions</h4>";
  if (n == 0 || (cell_soc_read & all) != all) {
    content << "<p>Per-cell SOC not read yet</p>";
    return;
  }
  const uint16_t* mV = datalayer_battery->status.cell_voltages_mV;
  uint8_t smin = 255, smax = 0;
  uint16_t vmin = 0xFFFF, vmax = 0;
  for (int i = 0; i < n; i++) {
    smin = min(smin, cell_soc[i]);
    smax = max(smax, cell_soc[i]);
    vmin = min(vmin, mV[i]);
    vmax = max(vmax, mV[i]);
  }
  int nsoc = 0, nv = 0, nboth = 0;
  String grid;
  for (int i = 0; i < n; i++) {
    float soc = cell_soc[i] * (100 / 255.0f);
    bool s = (cell_soc[i] - smin) * (100 / 255.0f) >= bal_threshold(BAL_SOC_THR, soc);
    bool v = mV[i] - vmin >= bal_threshold(BAL_MV_THR, soc);
    nsoc += s;
    nv += v;
    nboth += s && v;
    int t = cell_soc[i] * 1000 / 255;  // 0.1 %
    grid << (i % 12 ? " " : "<br>") << (s && v ? "<b>" : "") << t / 10 << '.' << t % 10 << (s && v ? "</b>" : "");
  }
  static const char* const mark[] = {"&#10008; ", "&#10004; "};
  float top = smax * (100 / 255.0f);
  content << "<p>" << mark[nsoc > 0] << "Cell SOC &ge; " << bal_threshold(BAL_SOC_THR, top)
          << " % above lowest (spread " << (smax - smin) * (100 / 255.0f) << " %): " << nsoc << " cells<br>"
          << mark[nv > 0] << "Cell voltage &ge; " << bal_threshold(BAL_MV_THR, top) << " mV above lowest (spread "
          << vmax - vmin << " mV): " << nv << " cells<br>" << mark[nboth > 0] << "Cells meeting both: " << nboth
          << "</p>"
          << "<p>Per-cell SOC, % (bold = meets both):<span style=word-spacing:1em>" << grid << "</span></p>";
}

void Fiat500eBattery::handle_incoming_can_frame(CAN_frame rx_frame) {
  switch (rx_frame.ID) {
    case 0x220:  // cell voltages, 100 ms
      bc_cell_avg_mV = ((rx_frame.data.u8[0] << 8) | rx_frame.data.u8[1]) & 0x1FFF;
      bc_cell_max_mV = ((rx_frame.data.u8[2] << 8) | rx_frame.data.u8[3]) & 0x1FFF;
      bc_cell_min_mV = ((rx_frame.data.u8[4] << 8) | rx_frame.data.u8[5]) & 0x1FFF;
      break;
    case 0x150: {  // current, pack voltage, contactor state, 10 ms
      const uint8_t* d = rx_frame.data.u8;
      // 0.1 A, offset -512 A, + = discharge -> datalayer + = charge
      bc_current_dA = (int16_t)(5120 - (((d[1] & 0x7F) << 8) | d[2]));
      bc_current_read = true;
      uint16_t v = ((d[3] << 8) | d[4]) & 0x0FFF;
      if (v != 0) {  // all zero in the first frames after start-up
        bc_pack_voltage_dV = v + 1800;
      }
      bc_contactor_state = d[5] & 0x03;
      bc_contactor_state_read = true;
      break;
    }
    case 0x305: {  // current limits, 100 ms
      // The only frame that counts as "battery alive": the limits are what the inverter obeys, so a
      // stale copy is the dangerous case. The BPCM sends it in every state, with all limits 0 (byte 7
      // = 7E/7F) while it is not ready, so it never holds limits up when the BPCM can't deliver.
      datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      const uint8_t* d = rx_frame.data.u8;
      bc_charge_limit_raw[0] = d[5];
      bc_charge_limit_raw[1] = d[1];
      bc_charge_limit_raw[2] = d[4];
      bc_discharge_limit_raw[0] = d[3];
      bc_discharge_limit_raw[1] = d[2];
      bc_discharge_limit_raw[2] = d[6];
      bc_limits_read = true;
      break;
    }
    case 0x306: {  // SOC, 100 ms; bytes 6-7: bit 15 = flag, & 0x0FFF = SOC, 4080 = 100 %
      uint16_t v = (rx_frame.data.u8[6] << 8) | rx_frame.data.u8[7];
      if (!(v & 0x8000)) {  // flagged in the first frame (0x8800) and during some faults: keep the last value
        bc_soc_raw = v & 0x0FFF;
        bc_soc_read = true;
      }
      break;
    }
    case 0x307:  // temperatures, 100 ms; bytes 4/5/6 = min/max/avg module, deg C + 40, FF = invalid
      if (rx_frame.data.u8[4] != 0xFF && rx_frame.data.u8[5] != 0xFF) {
        bc_temp_min_C = (int16_t)rx_frame.data.u8[4] - 40;
        bc_temp_max_C = (int16_t)rx_frame.data.u8[5] - 40;
        bc_temp_avg_C = (int16_t)rx_frame.data.u8[6] - 40;
        bc_temps_valid = true;
      }
      break;
    case 0x2C4:  // byte 7: balancing status, 1 s
      bc_balancing_status = rx_frame.data.u8[7];
      bc_balancing_status_read = true;
      break;
    case 0x7EF:  // UDS responses
      handle_incoming_uds_can_frame(rx_frame);
      break;
    default:
      break;
  }
}

uint16_t Fiat500eBattery::handle_pid(uint16_t pid, uint32_t value, const uint8_t* data, uint16_t length) {
  switch (pid) {
    case DID_CONTACTOR_ENABLE:
      if (length >= 1) {
        contactor_enable = data[0];
        contactor_enable_read = true;
        if (contactor_enable != 0xFF && !enable_write_attempted) {
          // Service disable set: write it back to enabled, once per boot.
          logging.printf("[Fiat 500e] Contactors disabled for service (DID A004 = %02X), attempting enable\n",
                         contactor_enable);
          request_enable_contactors();
        }
      }
      break;
    case DID_ISOLATION:
      if (length >= 12) {
        for (int set = 0; set < 2; set++) {  // bytes 0-5: contactors closed, 6-11: open
          const uint8_t* p = data + set * 6;
          uint16_t total = (p[4] << 8) | p[5];
          if (total == ISOLATION_NOT_MEASURED)
            continue;  // no result in this contactor state yet: keep the last one
          for (int i = 0; i < 3; i++)
            iso_kohm[set][i] = (p[2 * i] << 8) | p[2 * i + 1];
          iso_valid[set] = true;
          if (total < iso_min_kohm[set])
            iso_min_kohm[set] = total;
        }
      }
      break;
    case DID_NOMINAL_CAPACITY:
      if (length >= 5) {
        timer_unknown_1 = data[0];  // 0.2 hours/LSB, unknown purpose
        timer_unknown_2 = data[1];  // 0.2 hours/LSB, unknown purpose
        if (number_of_cells == 0) {
          nominal_capacity_dAh = (data[3] << 8) | data[4];
          if (nominal_capacity_dAh == 600) {
            set_variant(108, 23800);
          } else if (nominal_capacity_dAh == 1200) {
            set_variant(96, 42000);
          }  // anything else: stay unidentified (no current allowed), shown on the status page
        }
      }
      if (length >= 9) {
        unknown_A61F = data[7] * (100 / 255);  //Same value as A61F (Value × 255/100)
        unknown_A623 = data[8] * (100 / 255);
        ;  //Same value as A623 (10000 / Value) × 255/100))
        minimum_cell_capacity_SOH_estimate_A624 = data[9] * (100 / 255);
        ;  //(Value/255 − 57`, then ×`255/100`)
      }
      break;
    case DID_SOH: {
      uint16_t last = 0;
      for (uint16_t i = 0; i + 1 < length; i += 2) {
        uint16_t v = (data[i] << 8) | data[i + 1];
        if (v != 0) {
          last = v;
        }
      }
      if (last != 0) {  // all zero = no estimate stored yet: keep the default
        soh_permille = last;
        soh_read = true;
      }
      break;
    }
    case DID_BALANCING:
      if (length >= 27) {
        balancing_cells = data[26];
        balancing_cells_read = true;
      }
      break;
    case DID_CELL_TEMPERATURE_SENSORS:
      if (length >= 1) {
        // Handle cell temperature sensor data
      }
      break;
    default:
      // Cell SOC DIDs
      if (pid >= DID_CELL_SOC_FIRST && pid <= DID_CELL_SOC_LAST && length >= 12) {
        memcpy(cell_soc + (pid - DID_CELL_SOC_FIRST) * 12, data, 12);
        cell_soc_read |= 1 << (pid - DID_CELL_SOC_FIRST);
      } else if (pid >= DID_CELLS_FIRST && pid <= DID_CELLS_LAST && length >= 24) {
        int base = (pid - DID_CELLS_FIRST) * 12;
        for (int i = 0; i < 12 && base + i < number_of_cells; i++) {
          datalayer_battery->status.cell_voltages_mV[base + i] = (data[2 * i] << 8) | data[2 * i + 1];
        }
      }
      break;
  }

  return 0;
}

void Fiat500eBattery::request_enable_contactors() {
  if (start_sequence(STATE_ENABLE_SESSION)) {
    enable_write_attempted = true;
  }
  // else another sequence (e.g. a DTC read) is queued; the next A004 read tries again.
}

void Fiat500eBattery::on_uds_sequence_step(uint16_t state, uint8_t sid, const uint8_t* data, uint16_t len) {
  if (sid == 0x7F) {  // negative response: data = 7F <request SID> <NRC>
    uint8_t req = len >= 2 ? data[1] : 0;
    uint8_t nrc = len >= 3 ? data[2] : 0;
    if (state == STATE_ENABLE_SESSION || state == STATE_ENABLE_WRITE) {
      logging.printf("[Fiat 500e] Contactor enable rejected: request %02X, NRC %02X\n", req, nrc);
      return;
    }
    if (state >= STATE_CLEAR_SESSION && state <= STATE_CLEAR_DEFAULT) {
      logging.printf("[Fiat 500e] Clear-DTC step rejected (state %u): request %02X, NRC %02X\n", state, req, nrc);
      // If the extended session itself is refused nothing else can run, so stop; likewise once the
      // clear is already done (the 10 01 that follows is just tidy-up). A rejected routine or a
      // rejected clear still falls through to the switch so the clear is attempted after both
      // routines, as requested.
      if (state == STATE_CLEAR_SESSION || state == STATE_CLEAR_DEFAULT) {
        return;
      }
      // fall through to the switch below to send the next step
    } else {
      return;  // STATE_ENABLE_DEFAULT: nothing to do, the session times out on its own
    }
  }

  switch (state) {
    case STATE_ENABLE_SESSION: {
      if (sid == 0) {                  // sequence start
        const uint8_t session = 0x03;  // extended diagnostic session
        if (!send_sequence_message(STATE_ENABLE_SESSION, static_cast<SID>(0x10), &session, 1)) {
          // Couldn't send (bus busy / paused): allow the next A004 read to try again.
          enable_write_attempted = false;
        }
      } else if (sid == 0x50) {
        const uint8_t write[] = {0xA0, 0x04, 0xFF};  // DID A004 = FF
        send_sequence_message(STATE_ENABLE_WRITE, static_cast<SID>(0x2E), write, sizeof(write));
      }
      break;
    }
    case STATE_ENABLE_WRITE:
      if (sid == 0x6E) {
        // Written to NvM; the BPCM reads it once at start-up, so it takes effect after a power cycle.
        // contactor_enable is left as last read; the PID scan reads A004 back.
        logging.println("[Fiat 500e] Contactor enable written (A004 = FF), takes effect after a pack power cycle");
        const uint8_t session = 0x01;  // back to the default session
        send_sequence_message(STATE_ENABLE_DEFAULT, static_cast<SID>(0x10), &session, 1);
      }
      break;

    // Custom clear-DTC sequence: extended session, two routines, clear, back to default session.
    case STATE_CLEAR_SESSION:
      if (sid == 0) {  // sequence start: enter the extended session the routines need
        const uint8_t session = Session::ExtendedSession;  // 10 03
        send_sequence_message(STATE_CLEAR_SESSION, SID::DiagnosticSessionControl, &session, 1);
      } else {  // 0x50: session active, run the first routine
        const uint8_t routine[] = {RoutineAction::Start, 0x03, 0x11, 0x01};  // 31 01 0311 01
        send_sequence_message(STATE_CLEAR_ROUTINE_0311, SID::RoutineControl, routine, sizeof(routine));
      }
      break;
    case STATE_CLEAR_ROUTINE_0311: {                                       // first routine done, run the second
      const uint8_t routine[] = {RoutineAction::Start, 0x03, 0x12, 0x01};  // 31 01 0312 01
      send_sequence_message(STATE_CLEAR_ROUTINE_0312, SID::RoutineControl, routine, sizeof(routine));
      break;
    }
    case STATE_CLEAR_ROUTINE_0312:  // both routines done, clear the DTCs
      send_sequence_message(STATE_CLEAR_DTC, SID::ClearDiagnosticInformation, (const uint8_t*)"\xFF\xFF\xFF", 3,
                            CLEAR_DTC_TIMEOUT_TICKS);
      break;
    case STATE_CLEAR_DTC: {                             // clear done, return to the default session
      const uint8_t session = Session::DefaultSession;  // 10 01
      send_sequence_message(STATE_CLEAR_DEFAULT, SID::DiagnosticSessionControl, &session, 1);
      break;
    }
    case STATE_CLEAR_DEFAULT:  // sequence complete
      break;

    default:
      break;
  }
}

void Fiat500eBattery::on_uds_sequence_timeout(uint16_t state) {
  if (state == STATE_ENABLE_SESSION || state == STATE_ENABLE_WRITE) {
    logging.println("[Fiat 500e] Contactor enable failed: no response");
  } else if (state >= STATE_CLEAR_SESSION && state <= STATE_CLEAR_DEFAULT) {
    // No response to a clear-DTC step after its retries: the sequence ends here. The BPCM drops back
    // to the default session on its own once it stops hearing from us.
    logging.printf("[Fiat 500e] Clear-DTC step timed out (state %u)\n", state);
  }
}

void Fiat500eBattery::reset_DTC() {
  // Override the base one-step clear (14 FF FF FF): the BPCM needs two manufacturer routines run
  // first, in an extended session. on_uds_sequence_step() drives the rest of the sequence.
  start_sequence(STATE_CLEAR_SESSION);
}

void Fiat500eBattery::transmit_can(unsigned long currentMillis) {
  if (currentMillis - previousMillis20 >= 20) {
    previousMillis20 = currentMillis;
    e2e_counter = (e2e_counter + 1) & 0x0F;

    // Only close once the pack variant is known (DID A029), so the voltage limits are the right ones
    bool close = datalayer.system.status.inverter_allows_contactor_closing &&
                 (datalayer.system.status.system_status != FAULT) && (number_of_cells != 0);

    F5_0B4.data.u8[1] = close ? 0x04 : 0x00;  // HV request
    F5_0B4.data.u8[2] = 0x60;                 // power mode 3 (run), always: 2 would put the BPCM to sleep
    send_e2e_frame(F5_0B4, 5, 6);

    send_e2e_frame(F5_108, 6, 7);

    F5_1D8.data.u8[4] = close ? 0x20 : 0x00;  // contactor request: 1 = close, 0 = open
    send_e2e_frame(F5_1D8, 6, 7);
  }

  transmit_uds_can(currentMillis);
}

void Fiat500eBattery::set_variant(uint8_t cells, uint32_t capacity_Wh) {
  number_of_cells = cells;
  datalayer_battery->info.number_of_cells = cells;
  datalayer_battery->info.total_capacity_Wh = capacity_Wh;
  datalayer_battery->info.max_design_voltage_dV = cells * MAX_CELL_VOLTAGE_MV / 100;
  datalayer_battery->info.min_design_voltage_dV = cells * MIN_CELL_VOLTAGE_MV / 100;
}

void Fiat500eBattery::setup(void) {
  strncpy(datalayer.system.info.battery_protocol, Name, 63);
  datalayer.system.info.battery_protocol[63] = '\0';
  // Variant unknown until DID A029 has been read (set_variant()): widest voltage range of the two
  datalayer_battery->info.number_of_cells = 0;
  datalayer_battery->info.total_capacity_Wh = 0;
  datalayer_battery->info.max_design_voltage_dV = MAX_PACK_VOLTAGE_WIDE_DV;
  datalayer_battery->info.min_design_voltage_dV = MIN_PACK_VOLTAGE_WIDE_DV;
  datalayer_battery->info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_MV;
  datalayer_battery->info.min_cell_voltage_mV = MIN_CELL_VOLTAGE_MV;
  datalayer_battery->info.max_cell_voltage_deviation_mV = MAX_CELL_DEVIATION_MV;

  setup_uds(0x7E7, 0x7EF);
  static const uint16_t pid_scan_list[] = {
      DID_NOMINAL_CAPACITY,
      DID_CONTACTOR_ENABLE,
      DID_BALANCING,
      DID_ISOLATION,
      DID_SOH,
      0xA100,
      0xA101,
      0xA102,
      0xA103,
      0xA104,
      0xA105,
      0xA106,
      0xA107,
      0xA108,
      // Cell SOC DIDs
      0xB004,
      0xB005,
      0xB006,
      0xB007,
      0xB008,
      0xB009,
      0xB00A,
      0xB00B,
      0xB00C,
      DID_CELL_TEMPERATURE_SENSORS,
  };
  set_pid_scan_list(pid_scan_list, sizeof(pid_scan_list) / sizeof(pid_scan_list[0]));
}

#endif  // SMALL_FLASH_DEVICE
