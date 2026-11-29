#include "VINFAST-BATTERY.h"
#include <Arduino.h>
#include <cstring>
#include <memory>
#include <new>
#include "../communication/can/comm_can.h"
#include "../communication/contactorcontrol/comm_contactorcontrol.h"
#include "../devboard/utils/events.h"
#include "../devboard/utils/logging.h"
#include "VINFAST-TX-TABLES.h"
#ifndef UNIT_TEST
#include <Preferences.h>
#endif

static_assert(sizeof(TX_LIMO) / sizeof(TX_LIMO[0]) == sizeof(TX_LIMO_OFF) / sizeof(TX_LIMO_OFF[0]),
              "TX_LIMO_OFF must list the TX_LIMO frames in the same order");
static_assert(sizeof(TX_VF67) / sizeof(TX_VF67[0]) == sizeof(TX_VF67_OFF) / sizeof(TX_VF67_OFF[0]),
              "TX_VF67_OFF must list the TX_VF67 frames in the same order");
static_assert(sizeof(TX_GEN2) / sizeof(TX_GEN2[0]) == sizeof(TX_GEN2_OFF) / sizeof(TX_GEN2_OFF[0]),
              "TX_GEN2_OFF must list the TX_GEN2 frames in the same order");

/* See VINFAST-BATTERY.h and docs/vinfast/VINFAST-CAN-ANALYSIS.md.

   Signals used here (Gen1 = VF Limo, VF3, VF5; Gen2 = VF6, VF7, VF9):
   0x174 b2-3   pack current, (raw - 32768) * 0.1 A, negative = discharge        Gen1+Gen2
   0x176 b2-3   pack voltage, 0.1 V                                                Gen1+Gen2
   0x205        b2 min cell no, b3 max cell no, b4-5 min / b6-7 max cell mV, 13 bit  Gen1+Gen2
   0x214 b2-b3  SOC, 12 bits (b2 << 4 | b3 >> 4), 0.1 %                           Gen1
   0x215 b6     SOC, 0.5 %                                                         Gen1(+Gen2)
   0x245        b2 max temp sensor, b3 max temp +40, b4 min sensor, b5 min +40     Gen1+Gen2
   0x332 b2-3   nominal energy, 0.1 kWh (candidate)                                Gen1
   0x4A8-0x4C7  cell voltages, 4 x 16 bit big endian mV (0x4AA/0x4AB unused)      Limo
   0x4A0/0x4A4  cell temperatures, 1 byte each, +40                                Limo
   0x5E0        b0 index 1..39, then 3 x 16 bit cell mV                            VF3/VF5
   0x5E1        b0 index 1..4, then 7 temperatures, +40                            VF3/VF5 */

namespace {
// Cell frame IDs of the VF Limo, in cell order
const uint16_t LIMO_CELL_IDS[] = {0x4A8, 0x4A9, 0x4AC, 0x4AD, 0x4AE, 0x4AF, 0x4B0, 0x4B1, 0x4B2, 0x4B3,
                                  0x4B4, 0x4B5, 0x4B6, 0x4B7, 0x4B8, 0x4B9, 0x4BA, 0x4BB, 0x4BC, 0x4BD,
                                  0x4BE, 0x4BF, 0x4C0, 0x4C1, 0x4C2, 0x4C3, 0x4C4, 0x4C5, 0x4C6, 0x4C7};

int limo_cell_frame_index(uint32_t id) {
  for (unsigned i = 0; i < sizeof(LIMO_CELL_IDS) / sizeof(LIMO_CELL_IDS[0]); i++) {
    if (LIMO_CELL_IDS[i] == id) {
      return (int)i;
    }
  }
  return -1;
}

inline uint16_t be16(const uint8_t* d) {
  return (uint16_t)((d[0] << 8) | d[1]);
}

// A cell reading below this is an unused slot (the VF5 reports 19 mV in one of its 117 slots)
const uint16_t CELL_VALID_MIN_MV = 1000;
}  // namespace

VinFastBattery* VinFastBattery::active = nullptr;

void VinFastBattery::uds_send(void* ctx, const CAN_frame& f) {
  static_cast<VinFastBattery*>(ctx)->transmit_can_frame(&f);
}

void VinFastBattery::save_energy() {
#ifndef UNIT_TEST
  Preferences prefs;
  if (prefs.begin("vinfast", false)) {
    prefs.putUInt("chgWh", (uint32_t)charged_Wh);
    prefs.putUInt("dchgWh", (uint32_t)discharged_Wh);
    prefs.end();
  }
#endif
  saved_charged_Wh = charged_Wh;
  saved_discharged_Wh = discharged_Wh;
}

void VinFastBattery::update_energy(unsigned long now) {
  if (energy_reset_req) {
    energy_reset_req = false;
    charged_Wh = discharged_Wh = 0;
    save_energy();
  }
  const bool fresh = rx_176_count != energy_176_seen;  // the BMS sent voltage since the last call
  energy_176_seen = rx_176_count;
  if (!energy_timer_started) {
    energy_timer_started = true;
    last_energy_ms = now;
    return;
  }
  const unsigned long dt = now - last_energy_ms;
  last_energy_ms = now;
  if (!fresh || dt > 5000 || pack_voltage_dV == 0) {
    return;
  }
  // dV * dA / 100 = W; W * ms / 3 600 000 = Wh. Positive current = charging.
  const double wh = (double)pack_voltage_dV * (double)pack_current_dA / 100.0 * (double)dt / 3600000.0;
  if (wh > 0) {
    charged_Wh += wh;
  } else {
    discharged_Wh -= wh;
  }
  if (charged_Wh - saved_charged_Wh >= ENERGY_SAVE_STEP_WH ||
      discharged_Wh - saved_discharged_Wh >= ENERGY_SAVE_STEP_WH) {
    save_energy();
  }
}

const char* VinFastBattery::name_for(Model m) {
  switch (m) {
    case Model::Limo:
      return NameLimo;
    case Model::VF3VF5:
      return NameVF3VF5;
    case Model::VF67:
      return NameVF67;
    case Model::VF9:
      return NameVF9;
    case Model::VF8:
      return NameVF8;
    default:
      return Name;
  }
}

uint8_t VinFastBattery::crc8(const uint8_t* data, uint8_t len) {
  uint8_t crc = 0xFF;
  for (uint8_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; b++) {
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x1D) : (uint8_t)(crc << 1);
    }
  }
  return crc ^ 0xFF;
}

bool VinFastBattery::frame_crc_ok(const CAN_frame& f) {
  if (f.DLC != 8) {
    return false;
  }
  if (crc8(&f.data.u8[1], 7) == f.data.u8[0]) {
    return true;
  }
  crc_error_count++;
  datalayer_battery->status.CAN_error_counter++;
  return false;
}

void VinFastBattery::set_family(Family f) {
  if (detected_family != Family::Unknown || f == Family::Unknown) {
    return;
  }
  detected_family = f;
  // Gen1 packs are LFP. The Gen2 chemistry is not known from the logs, so the user setting stays.
  if (f == Family::Limo || f == Family::VF3VF5) {
    datalayer_battery->info.chemistry = battery_chemistry_enum::LFP;
    datalayer_battery->info.max_cell_voltage_mV = LFP_MAX_CELL_MV;
    datalayer_battery->info.min_cell_voltage_mV = LFP_MIN_CELL_MV;
  }
  uint8_t cells = 0;
  switch (f) {
    case Family::Limo:
      cells = 118;
      datalayer_battery->info.total_capacity_Wh = 60130;
      break;
    case Family::VF3VF5:
      cells = 116;
      datalayer_battery->info.total_capacity_Wh = 37230;
      break;
    default:
      break;
  }
  if (cells) {
    datalayer_battery->info.number_of_cells = cells;
    datalayer_battery->info.max_design_voltage_dV = (uint16_t)(cells * 36);  // 3.60 V per cell
    datalayer_battery->info.min_design_voltage_dV = (uint16_t)(cells * 29);  // 2.90 V per cell
  }
}

void VinFastBattery::handle_incoming_can_frame(CAN_frame rx_frame) {
  const uint32_t id = rx_frame.ID;
  const uint8_t* d = rx_frame.data.u8;
  if (id == uds_.response_id()) {
    uds_.on_frame(rx_frame, millis());
    return;
  }

  // Family detection from frames only one platform sends
  if (detected_family == Family::Unknown) {
    // Only IDs no other platform uses: VF6/VF7/VF9 also send 0x4AC and 0x4BD, with other content
    if (id == 0x4A8 || id == 0x4A9 || id == 0x128 || id == 0x4A0) {
      set_family(Family::Limo);
    } else if (id == 0x5E0 || id == 0x5E1) {
      set_family(Family::VF3VF5);
    } else if (id == 0x230 || id == 0x23A || id == 0x254 || id == 0x260) {
      set_family(Family::Gen2);
    }
  }

  switch (id) {
    case 0x174:
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      pack_current_dA = (int16_t)((int32_t)be16(&d[2]) - 32768);
      break;
    case 0x176:
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      pack_voltage_dV = be16(&d[2]);
      link_voltage_dV = be16(&d[4]);
      rx_176_count++;
      break;
    case 0x205:
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      cell_min_no = d[2];
      cell_max_no = d[3];
      // BMS_MinCellVol / BMS_MaxCellVol: 13 bits Motorola, start bit 36 / 52, 0.001 V (DBC).
      // The 3 bits above each field are not part of the signal: Gen2 (VF6/VF7) sets them, so reading
      // the full 16 bits gave ~60 V per cell. Gen1 leaves them 0, so the mask changes nothing there.
      cell_min_mV = (uint16_t)(((d[4] & 0x1F) << 8) | d[5]);
      cell_max_mV = (uint16_t)(((d[6] & 0x1F) << 8) | d[7]);
      break;
    case 0x206:
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      // BMS_MaxMinDiffCellVol, 13 bits, mV (DBC)
      status_206 = (uint16_t)(((d[2] & 0x1F) << 8) | d[3]);
      break;
    case 0x209:  // BMS_PowerCont (DBC): allowed / peak power, kW
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      if (detected_family == Family::Gen2 && gen2_model_ == Gen2Model::Unknown) {
        gen2_model_ = Gen2Model::VF9;  // 0x209 marks the challenge-class Gen2 (VF8 or VF9); auto labels it VF9
      }
      dischg_power_alw_dkW = (uint16_t)((d[2] << 4) | (d[3] >> 4));     // 0.1 kW
      chg_power_alw_dkW = (uint16_t)(((d[3] & 0x0F) << 8) | d[4]);      // 0.1 kW
      dischg_power_peak_x02kW = (uint16_t)((d[5] << 4) | (d[6] >> 4));  // 0.2 kW
      chg_power_peak_x02kW = (uint16_t)(((d[6] & 0x0F) << 8) | d[7]);   // 0.2 kW
      power_limits_seen = true;
      break;
    case 0x375:  // BMS_Relay (DBC): 1 open, 2 closed, 3 stuck closed, 4 stuck open
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      relay_main_pos = d[2] & 0x07;
      relay_precharge = (d[2] >> 3) & 0x07;
      relay_total_neg = d[3] & 0x07;
      relay_err_bits = (d[1] >> 4) & 0x07;  // bit 4 precharge, 5 total neg, 6 main pos: 1 = normal
      break;
    case 0x214:
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      if (detected_family != Family::Gen2) {
        soc_dpct = (uint16_t)((d[2] << 4) | (d[3] >> 4));
        soc_from_214 = true;
      }
      break;
    case 0x215:
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      // BMS_Sts (DBC PT_CAN-BMS_Matrix_V1_92)
      soc_display_halfpct = d[6];                                 // BMS_SOE, 0.5 %
      soc_actual_dpct = (uint16_t)(((d[3] & 0x03) << 8) | d[4]);  // BMS_SocActual_EST, 0.1 %
      soh_halfpct = d[5];                                         // BMS_SOH, 0.5 %
      bms_hv_onoff_sts = (d[2] >> 2) & 0x03;                      // 0 off, 1 precharge, 2 on, 3 fail
      bms_err_lev = (d[2] >> 4) & 0x0F;                           // 0 none ... 6 needs restart
      bms_sys_sts = (d[3] >> 2) & 0x0F;
      bms_balance_active = (d[1] >> 5) & 0x01;
      bms_hv_sts = d[7];  // 0 off, 1 precharge, 2 HV on, 3 DC fast charge, 4 AC charge
      break;
    case 0x245:  // BMS_CellTemp (DBC)
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      temp_max_no = d[2] & 0x3F;
      temp_min_dC = (int16_t)((d[3] - 40) * 10);
      temp_min_no = d[4] & 0x3F;
      // d[5] is BMS_PackTemp
      temp_max_dC = (int16_t)((d[6] - 40) * 10);
      temps_from_245 = true;
      break;
    case 0x332:
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      nominal_energy_hWh = be16(&d[2]);            // BMS_PackCNom, 0.1 kWh
      pack_temp_dC = (int16_t)((d[4] - 40) * 10);  // BMS_PackTemp_0x332
      break;
    case 0x305:  // BMS_Insulation (DBC): pack isolation resistance
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      insul_res_kohm = be16(&d[2]);        // BMS_PackInsuRes, kOhm
      insul_mon_sts = (d[1] >> 7) & 0x01;  // BMS_VCU_Insulation_Mon_Sts
      break;
    case 0x330:  // BMS_HistData (DBC)
      if (!frame_crc_ok(rx_frame)) {
        return;
      }
      contactor_aging_pct = d[2];  // BMS_ContactorAging, %
      break;
    case 0x125:  // BMS_AllowDischgCurr on VF3/VF5 and Gen2 (0.1 A). On the Limo 0x125 comes from the VCU.
      // The Gen2 BMS (VF6/VF7) sends it too: 05 4D 07 87 = 135.7 / 192.7 A in vf6.txt
      if ((detected_family == Family::VF3VF5 || detected_family == Family::Gen2) && frame_crc_ok(rx_frame)) {
        raw_limit_b[0] = be16(&d[2]);
        raw_limit_b[1] = be16(&d[4]);
      }
      break;
    case 0x126:
      if (frame_crc_ok(rx_frame)) {
        raw_limit_a[0] = be16(&d[2]);
        raw_limit_a[1] = be16(&d[4]);
      }
      break;
    case 0x128:
      if (frame_crc_ok(rx_frame)) {
        raw_limit_b[0] = be16(&d[2]);
        raw_limit_b[1] = be16(&d[4]);
      }
      break;
    case 0x4A0:  // Limo temperatures 1-8
      if (detected_family != Family::Limo) {
        return;
      }
      for (int i = 0; i < 8; i++) {
        temps_C[i] = (int8_t)(d[i] - 40);
      }
      temps_seen |= 0x01;
      break;
    case 0x4A4:  // Limo temperatures 9-12
      if (detected_family != Family::Limo) {
        return;
      }
      for (int i = 0; i < 4; i++) {
        temps_C[8 + i] = (int8_t)(d[i] - 40);
      }
      temps_seen |= 0x02;
      break;
    case 0x5E0: {  // VF3/VF5 cells, multiplexed
      const uint8_t mux = d[0];
      if (mux >= 1 && mux <= 39) {
        for (int k = 0; k < 3; k++) {
          vf5_cells[(mux - 1) * 3 + k] = be16(&d[1 + 2 * k]);
        }
      }
      break;
    }
    case 0x5E1: {  // VF3/VF5 temperatures, multiplexed
      const uint8_t mux = d[0];
      if (mux >= 1 && mux <= 4) {
        for (int k = 0; k < 7; k++) {
          temps_C[(mux - 1) * 7 + k] = (int8_t)(d[1 + k] - 40);
        }
        temps_seen |= (uint8_t)(1 << (mux - 1));
      }
      break;
    }
    case 0x398:  // Gen2 challenge/response (see the header), counted to find out who sends it
    case 0x399:
      (id == 0x398 ? auth_398_seen : auth_399_seen)++;
      if (detected_family == Family::Gen2 && gen2_model_ == Gen2Model::Unknown) {
        gen2_model_ = Gen2Model::VF9;  // only seen in vf9.asc
      }
      return;
    case 0x513:  // BMS network management frame: proof of life even before data frames
      break;
    default: {
      const int idx = (detected_family == Family::Limo) ? limo_cell_frame_index(id) : -1;
      if (idx >= 0) {
        for (int k = 0; k < 4; k++) {
          limo_cells[idx * 4 + k] = be16(&d[2 * k]);
        }
      } else {
        return;  // Not a frame of ours, do not count it as a sign of life
      }
      break;
    }
  }
  datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
}

void VinFastBattery::update_values() {
  if (this == active) {
    update_energy(millis());
  }
  datalayer_battery->status.voltage_dV = pack_voltage_dV;
  datalayer_battery->status.current_dA = pack_current_dA;

  // SOC: the 0.1 % value of 0x214 on Gen1, the 0.5 % value of 0x215 otherwise
  uint16_t soc_pptt;
  if (soc_from_214) {
    soc_pptt = (uint16_t)(soc_dpct * 10);
  } else if (detected_family == Family::Gen2) {
    // Gen2 fills BMS_SocActual_EST (vf6 68.0 %, vf7 30.5 %, both = SOE) but VF9 leaves SOE at 0
    soc_pptt = (uint16_t)(soc_actual_dpct * 10);
  } else {
    soc_pptt = (uint16_t)(soc_display_halfpct * 50);
  }
  if (soc_pptt > 10000) {
    soc_pptt = 10000;
  }
  datalayer_battery->status.real_soc = soc_pptt;

  if (nominal_energy_hWh >= 100 && nominal_energy_hWh <= 1500) {
    datalayer_battery->info.total_capacity_Wh = (uint32_t)nominal_energy_hWh * 100;
  } else if (detected_family == Family::Gen2 && gen2_model_ == Gen2Model::VF67 &&
             datalayer_battery->info.total_capacity_Wh == DATALAYER_DEFAULT_CAPACITY_WH) {
    // VF6/VF7 BMS never sends 0x332 (BMS_PackCNom), so the datalayer default of 30 kWh would stay.
    // 59.6 kWh = VF6 LFP pack (122S). A value set under Settings > Battery capacity is kept (e.g. VF7 75.3 kWh).
    datalayer_battery->info.total_capacity_Wh = VF67_DEFAULT_CAPACITY_WH;
  }
  datalayer_battery->status.remaining_capacity_Wh =
      (uint32_t)((uint64_t)datalayer_battery->info.total_capacity_Wh * soc_pptt / 10000);

  // Cells. Unused slots (below 1 V) are skipped so the list stays dense.
  uint16_t n = 0;
  uint16_t cmin = UINT16_MAX, cmax = 0;
  auto add_cell = [&](uint16_t mv) {
    if (mv < CELL_VALID_MIN_MV || n >= MAX_AMOUNT_CELLS) {
      return;
    }
    datalayer_battery->status.cell_voltages_mV[n++] = mv;
    cmin = mv < cmin ? mv : cmin;
    cmax = mv > cmax ? mv : cmax;
  };
  if (detected_family == Family::Limo) {
    for (uint16_t i = 0; i < LIMO_CELL_FRAMES * 4; i++) {
      add_cell(limo_cells[i]);
    }
  } else if (detected_family == Family::VF3VF5) {
    for (uint16_t i = 0; i < VF5_CELL_SLOTS; i++) {
      add_cell(vf5_cells[i]);
    }
  }
  if (n > 0) {
    datalayer_battery->info.number_of_cells = (uint8_t)n;
  }
  // 0x205 is sent every 20 ms, the cell frames only every second, so prefer it for min/max
  if (cell_min_mV >= CELL_VALID_MIN_MV && cell_max_mV >= cell_min_mV) {
    datalayer_battery->status.cell_min_voltage_mV = cell_min_mV;
    datalayer_battery->status.cell_max_voltage_mV = cell_max_mV;
  } else if (n > 0) {
    datalayer_battery->status.cell_min_voltage_mV = cmin;
    datalayer_battery->status.cell_max_voltage_mV = cmax;
  }

  // Temperatures: 0x245 when present, else the per-sensor frames
  if (temps_from_245) {
    datalayer_battery->status.temperature_max_dC = temp_max_dC;
    datalayer_battery->status.temperature_min_dC = temp_min_dC;
  } else if (temps_seen) {
    int8_t tmin = 127, tmax = -128;
    const uint8_t count = (detected_family == Family::Limo) ? 12 : MAX_TEMPS;
    for (uint8_t i = 0; i < count; i++) {
      tmin = temps_C[i] < tmin ? temps_C[i] : tmin;
      tmax = temps_C[i] > tmax ? temps_C[i] : tmax;
    }
    datalayer_battery->status.temperature_max_dC = (int16_t)(tmax * 10);
    datalayer_battery->status.temperature_min_dC = (int16_t)(tmin * 10);
  }

  /* Power limits: the BMS's own continuous allowance from 0x209 (BMS_PowerCont, 0.1 kW) when it is
     sent, else a conservative 0.3 C charge / 0.5 C discharge. On top of either, taper at the ends
     of the SOC window and cut on the cell voltages and a cold pack. */
  const uint32_t cap = datalayer_battery->info.total_capacity_Wh;
  uint32_t charge_W = cap * 3 / 10;
  uint32_t discharge_W = cap / 2;
  if (power_limits_seen) {
    charge_W = (uint32_t)chg_power_alw_dkW * 100;
    discharge_W = (uint32_t)dischg_power_alw_dkW * 100;
  }
  if (bms_err_lev >= 3 || bms_hv_onoff_sts == 3) {
    // Power down / emergency off / failed HV on, as reported by the BMS (BMS_ERR_LEV, BMS_HVOnOff_STS)
    charge_W = 0;
    discharge_W = 0;
  }
  if (hv_state_ != HvState::On) {
    // Relays open, precharging or about to open: nothing may flow
    charge_W = 0;
    discharge_W = 0;
  }
  if (soc_pptt > 9500) {
    charge_W = charge_W * (10000 - soc_pptt) / 500;
  }
  if (soc_pptt < 1000) {
    discharge_W = discharge_W * soc_pptt / 1000;
  }
  const bool lfp = datalayer_battery->info.chemistry == battery_chemistry_enum::LFP;
  const uint16_t charge_stop_mV = lfp ? LFP_CHARGE_STOP_CELL_MV : 4150;
  const uint16_t discharge_stop_mV = lfp ? LFP_DISCHARGE_STOP_CELL_MV : 3100;
  if (datalayer_battery->status.cell_max_voltage_mV >= charge_stop_mV) {
    charge_W = 0;
  }
  if (datalayer_battery->status.cell_min_voltage_mV <= discharge_stop_mV) {
    discharge_W = 0;
  }
  if (datalayer_battery->status.temperature_min_dC < 0) {
    charge_W = 0;  // No charging of a cold pack
  }
  datalayer_battery->status.max_charge_power_W = charge_W;
  datalayer_battery->status.max_discharge_power_W = discharge_W;

  if (soh_halfpct > 0 && soh_halfpct <= 200) {
    datalayer_battery->status.soh_pptt = (uint16_t)(soh_halfpct * 50);  // BMS_SOH, 0.5 %
    datalayer_battery->status.soh_available = true;
  } else {
    datalayer_battery->status.soh_pptt = 9900;
    datalayer_battery->status.soh_available = false;
  }
  datalayer_battery->status.balancing_status = bms_balance_active ? BALANCING_STATUS_ACTIVE : BALANCING_STATUS_READY;

  if (!contactor_control_enabled && hv_controlled()) {
    // The BMS's relays are the only contactors: the DC bus is live once it reports them closed
    datalayer.system.status.dc_bus_live = (hv_state_ == HvState::On) || (hv_manual_ == HvManual::On && relays_closed());
  }

  if (allows_contactor_closing) {
    // The pack switches its own contactors. External contactors may close once real data arrives.
    *allows_contactor_closing = (pack_voltage_dV > 0) && bms_err_lev < 3;
  }
}

bool VinFastBattery::inverter_alive() const {
  return datalayer.system.status.CAN_inverter_still_alive > 0;
}

bool VinFastBattery::hv_on_requested() const {
  const bool base = !datalayer.system.info.equipment_stop_active && datalayer.system.status.system_status != FAULT;
  switch (hv_mode_) {
    case HvMode::ForceOpen:
      return false;  // manual: hold the relays open
    case HvMode::ForceClose:
      return base;  // bench: close ignoring the inverter (run_hv_sequence still needs BMS + pack voltage)
    case HvMode::AutoSafe:
    default:
      // Close only when an inverter is connected (its frames are arriving) and allows it
      return base && datalayer.system.status.inverter_allows_contactor_closing && inverter_alive();
  }
}

void VinFastBattery::save_hv_mode() {
#ifndef UNIT_TEST
  Preferences prefs;
  if (prefs.begin("vinfast", false)) {
    prefs.putUChar("hvMode", (uint8_t)hv_mode_);
    prefs.end();
  }
#endif
}

void VinFastBattery::apply_hv_mode() {
  if (hv_mode_save_req) {
    hv_mode_save_req = false;
    if (hv_mode_req != hv_mode_) {
      hv_mode_ = hv_mode_req;
      save_hv_mode();
    }
  }
}

void VinFastBattery::set_hv_state(HvState s, unsigned long now) {
  hv_state_ = s;
  hv_state_ms = now;
  hv_main_open_timing = false;
}

/* The HV sequence, as the car does it in vf_limo.asc:
     412.89 s  vehicle frames in the off state, 0x0AA request 0
     413.006   0x0AA request 1 (with 0x117, 0x220, 0x1E2 and the MCU mode in 0x0AB)
     413.138   BMS closes precharge + total-, the link voltage (0x176 b4-5) rises
     413.393   BMS closes main+ at 392.6 V link / 393.2 V pack
     413.438   BMS opens precharge: HV on
     433.567   0x0AA request 0, 433.693 main+ opens, 433.739 total- opens
   The emulator requests HV when the system allows it, waits for main+ and total- to report closed,
   retries a failed precharge after a pause, and before opening waits for the current to fall. */
void VinFastBattery::run_hv_sequence(unsigned long now) {
  apply_hv_mode();
  if (!tx_started) {
    tx_started = true;
    tx_start_ms = now;
  }
  if (rx_176_count != rx_176_count_seen) {
    rx_176_count_seen = rx_176_count;
    last_176_ms = now;
  }
  const bool bms_talking = rx_176_count > 0 && (now - last_176_ms) < HV_BMS_STALE_MS;
  const bool pack_ok = pack_voltage_dV > 0 && bms_err_lev < 3;
  const bool warm = (now - tx_start_ms) >= HV_WARMUP_MS;
#if VINFAST_FORCE_HV_TEST
  const bool want = !datalayer.system.info.equipment_stop_active && bms_talking && warm;  // bench test build
  (void)pack_ok;
#else
  const bool want = hv_on_requested() && bms_talking && pack_ok && warm;
#endif
  const bool closed = relay_main_pos == 2 && relay_total_neg == 2;

  // A relay the BMS reports stuck closed while we asked for off
  if ((relay_main_pos == 3 || relay_total_neg == 3) && !welded_reported) {
    welded_reported = true;
    set_event(EVENT_CONTACTOR_WELDED, relay_main_pos * 10 + relay_total_neg, battery_index);
  }

  // Only the system side (pause button, inverter, fault) resets the attempts, so a BMS that faults on
  // every precharge does not get its precharge resistor cycled forever
#if VINFAST_FORCE_HV_TEST
  const bool system_wants = !datalayer.system.info.equipment_stop_active;
#else
  const bool system_wants = hv_on_requested();
#endif
  if (!system_wants && hv_want_prev) {
    hv_attempts_ = 0;
  }
  hv_want_prev = system_wants;

  switch (hv_state_) {
    case HvState::Off:
      if (want && hv_attempts_ < HV_MAX_ATTEMPTS) {
        hv_attempts_++;
        set_hv_state(HvState::Precharge, now);
      }
      break;
    case HvState::Precharge:
      if (!want) {
        set_hv_state(HvState::Off, now);  // nothing flows yet, drop the request at once
      } else if (closed) {
        clear_event(EVENT_PRECHARGE_FAILURE, battery_index);
        set_hv_state(HvState::On, now);
      } else if (bms_hv_onoff_sts == 3 || now - hv_state_ms >= HV_PRECHARGE_TIMEOUT_MS) {
        set_event(EVENT_PRECHARGE_FAILURE, hv_attempts_, battery_index);
        hv_retry_at_ms = now + HV_RETRY_DELAY_MS;
        set_hv_state(hv_attempts_ >= HV_MAX_ATTEMPTS ? HvState::Lockout : HvState::Retry, now);
      }
      break;
    case HvState::On:
      if (!want) {
        set_hv_state(HvState::Opening, now);  // power is zeroed from now on, let the inverter ramp down
      } else if (!closed) {
        if (!hv_main_open_timing) {
          hv_main_open_timing = true;
          hv_main_open_since_ms = now;
        } else if (now - hv_main_open_since_ms >= HV_UNEXPECTED_OPEN_MS) {
          set_event(EVENT_CONTACTOR_OPEN, relay_main_pos, battery_index);
          hv_retry_at_ms = now + HV_RETRY_DELAY_MS;
          set_hv_state(hv_attempts_ >= HV_MAX_ATTEMPTS ? HvState::Lockout : HvState::Retry, now);
        }
      } else {
        hv_main_open_timing = false;
        if (now - hv_state_ms >= 60000UL) {
          hv_attempts_ = 0;  // a minute of HV on: earlier failures no longer count
        }
      }
      break;
    case HvState::Opening: {
      const int16_t i = pack_current_dA < 0 ? (int16_t)-pack_current_dA : pack_current_dA;
      if (want) {
        set_hv_state(closed ? HvState::On : HvState::Precharge, now);
      } else if (i <= HV_OPEN_CURRENT_DA || now - hv_state_ms >= HV_OPEN_TIMEOUT_MS ||
                 datalayer.system.status.system_status == FAULT) {
        set_hv_state(HvState::Off, now);
      }
      break;
    }
    case HvState::Retry:
      if ((long)(now - hv_retry_at_ms) >= 0) {
        set_hv_state(HvState::Off, now);  // Off starts the next attempt if still wanted
      }
      break;
    case HvState::Lockout:
      // Stays open until the request goes away (pause button, inverter, fault) and comes back
      if (!system_wants) {
        hv_attempts_ = 0;
        set_hv_state(HvState::Off, now);
      }
      break;
  }
  hv_request_out = hv_state_ == HvState::Precharge || hv_state_ == HvState::On || hv_state_ == HvState::Opening;
  // Manual button on the web page overrides the request bit itself (the sequence above keeps running
  // so the page still shows what Auto would do, but it no longer decides what goes on the bus).
  if (hv_manual_ == HvManual::On) {
    hv_request_out = true;
  } else if (hv_manual_ == HvManual::Off) {
    hv_request_out = false;
  }
}

void VinFastBattery::send_table(unsigned long currentMillis) {
  const VinFastTxFrame* table = nullptr;
  const VinFastOffFrame* off_table = nullptr;
  uint8_t count = 0;
  switch (detected_family) {
    case Family::Limo:
      table = TX_LIMO;
      off_table = TX_LIMO_OFF;
      count = sizeof(TX_LIMO) / sizeof(TX_LIMO[0]);
      break;
    case Family::Gen2:
      if (gen2_model_ == Gen2Model::VF67) {
        table = TX_VF67;
        off_table = TX_VF67_OFF;
        count = sizeof(TX_VF67) / sizeof(TX_VF67[0]);
      } else if ((gen2_model_ == Gen2Model::VF9 || gen2_model_ == Gen2Model::VF8) && gen2_hv_enabled) {
        table = TX_GEN2;  // VF8 and VF9 share the challenge-class Gen2 vehicle frames
        off_table = TX_GEN2_OFF;
        count = sizeof(TX_GEN2) / sizeof(TX_GEN2[0]);
      } else {
        return;  // model not known yet, or VF9 without VINFAST_GEN2_HV_EXPERIMENTAL: read only
      }
      break;
    case Family::VF3VF5:
      table = TX_VF3_VF5;
      count = sizeof(TX_VF3_VF5) / sizeof(TX_VF3_VF5[0]);
      break;
    default:
      return;  // nothing is sent until the family is known
  }
  if (count > MAX_TX) {
    count = MAX_TX;
  }
  for (uint8_t i = 0; i < count; i++) {
    const VinFastTxFrame& t = table[i];
    if (currentMillis - last_tx_ms[i] < t.period_ms) {
      continue;
    }
    last_tx_ms[i] = currentMillis;
    CAN_frame f = {.FD = false, .ext_ID = false, .DLC = t.dlc, .ID = t.id, .data = {0}};
    memcpy(f.data.u8, t.data, 8);
    const bool hv_full = hv_manual_ == HvManual::On    ? relays_closed()
                         : hv_manual_ == HvManual::Off ? false
                                                       : (hv_state_ == HvState::On || hv_state_ == HvState::Opening);
    if (off_table) {
      const VinFastOffFrame& o = off_table[i];
      // Limo: the ECU only wakes up once HV is on. Gen2: the VCU wakes up with the HV request.
      const bool awake = detected_family == Family::Gen2 ? hv_request_out : hv_full;
      if (o.hv_only && !awake) {
        continue;
      }
      if (!hv_request_out) {
        memcpy(f.data.u8, o.data, 8);
      }
    }
    if (detected_family == Family::Gen2) {
      if (t.id == 0x104) {
        /* Byte 4 bit 7 follows HV in vf6/vf7/vf9.asc, but by the PT_CAN DBC 0x104 is BAS_Measured_Data
           (12 V battery sensor, XGW_PT -> VCU_PT) and that bit is BCM_LV_Batt_Charging_Req: it only goes
           with HV, the BMS does not read it. Kept so the replayed frame stays consistent. */
        f.data.u8[4] = (uint8_t)((f.data.u8[4] & 0x7F) | (hv_request_out ? 0x80 : 0x00));
      }
      if (t.id == 0x199) {
        /* The real contactor command, as on VF3/VF5: BA_CAN VCU_Sts1 (VCU_BA -> BMS), VCU_BMS_HVOnOff_REQ
           byte 2 bits 3..2, 1 allow / 0 forbid. Without it the Gen2 BMS never precharges. */
        f.data.u8[2] = (uint8_t)((f.data.u8[2] & ~0x0C) | ((hv_request_out ? 1 : 0) << 2));
      }
      if (t.id == 0x219) {
        // VCU_PTControl.VCU_ChargeAllow (bit 54 = byte 6 bit 6): allow charging while HV is requested
        f.data.u8[6] = (uint8_t)((f.data.u8[6] & ~0x40) | (hv_request_out ? 0x40 : 0x00));
      }
    }
    if (detected_family == Family::Limo) {
      if (t.id == 0x0AB) {
        // VCU -> MCU mode byte: 0x0B off, 0x01 while precharging, 0x05 HV on
        f.data.u8[6] = !hv_request_out ? 0x0B : (hv_full ? 0x05 : 0x01);
      }
      if (t.id == 0x0C9 || t.id == 0x0CA) {
        /* MCU frames. 0x0CA b4-5 is the DC link voltage the MCU measures (12 bits, 0.5 V: 0x312 =
           393 V when 0x176 reads 393.2 V), followed by the BMS's own link measurement here so the
           two never disagree. The MCU state follows: b7 0x10 standby, 0x50 once the link is up. */
        const uint16_t v = (uint16_t)(link_voltage_dV / 5);
        const bool link_up = link_voltage_dV > 600 && (uint32_t)link_voltage_dV * 100 >= (uint32_t)pack_voltage_dV * 95;
        f.data.u8[7] = (uint8_t)((f.data.u8[7] & 0x0F) | (link_up ? 0x50 : 0x10));
        if (t.id == 0x0CA) {
          f.data.u8[2] = link_voltage_dV > 600 ? 0x7C : 0xDC;
          f.data.u8[4] = (uint8_t)((f.data.u8[4] & 0xF0) | ((v >> 8) & 0x0F));
          f.data.u8[5] = (uint8_t)(v & 0xFF);
        }
      }
    }
    if (t.id == 0x199 && detected_family == Family::VF3VF5) {
      /* VCU_Sts1 (DBC PT_CAN-BMS_Matrix_V1_92): this is the contactor command.
         VCU_BMS_HVOnOff_REQ, byte 2 bits 3..2: 1 allow (BMS precharges and closes), 0 forbid (opens).
         VCU_Vehicle_Mode, byte 3 bits 7..4: 3 HV activation, 4 driving, 5 HV termination. */
      const bool on = hv_request_out;
      f.data.u8[2] = (uint8_t)((f.data.u8[2] & ~0x0C) | ((on ? 1 : 0) << 2));
      f.data.u8[3] = (uint8_t)((f.data.u8[3] & 0x0F) | ((on ? 4 : 5) << 4));
    }
    if (t.id == 0x0AA && detected_family == Family::Limo) {
      /* Limo has no 0x199. In vf_limo.asc byte 2 bits 3..2 of 0x0AA go 0 -> 1 132 ms before the BMS
         closes precharge + total- (0x375) and back to 0 126 ms before main+ opens, the same field
         layout as VCU_BMS_HVOnOff_REQ. All six Limo logs agree: request 1 = relays closed. */
      f.data.u8[2] = (uint8_t)((f.data.u8[2] & ~0x0C) | ((hv_request_out ? 1 : 0) << 2));
    }
    if (t.counter) {
      f.data.u8[1] = (uint8_t)((f.data.u8[1] & 0xF0) | (tx_counter[i] & 0x0F));
      tx_counter[i] = (uint8_t)((tx_counter[i] + 1) % t.counter);
    }
    if (t.crc) {
      f.data.u8[0] = crc8(&f.data.u8[1], 7);
    }
    transmit_can_frame(&f);
  }
}

void VinFastBattery::transmit_can(unsigned long currentMillis) {
  if (detected_family == Family::Gen2 && gen2_model_ == Gen2Model::Unknown) {
    // A VF9 shows itself within a few frames (0x209 every 20 ms); a quiet start means VF6/VF7
    if (!gen2_timer_started) {
      gen2_timer_started = true;
      gen2_first_ms = currentMillis;
    } else if (currentMillis - gen2_first_ms >= GEN2_MODEL_DETECT_MS) {
      gen2_model_ = Gen2Model::VF67;
    }
  }
  if (hv_controlled()) {
    run_hv_sequence(currentMillis);
  }
  send_table(currentMillis);
  uds_.poll(currentMillis);
}

void VinFastBattery::setup(void) {
  strncpy(datalayer.system.info.battery_protocol, name_for(selected_model), 63);
  datalayer.system.info.battery_protocol[63] = '\0';
  // Until the family is known: a range that covers every VinFast pack in the logs (330-430 V)
  datalayer_battery->info.max_design_voltage_dV = 4300;
  datalayer_battery->info.min_design_voltage_dV = 3000;
  datalayer_battery->info.max_cell_voltage_deviation_mV = MAX_CELL_DEVIATION_MV;
  datalayer_battery->status.soh_available = false;
  datalayer_battery->status.real_bms_status = BMS_ACTIVE;
  uds_.set_sender(&VinFastBattery::uds_send, this);
  if (datalayer_battery == &datalayer.battery) {
    active = this;
#ifndef UNIT_TEST
    Preferences prefs;
    if (prefs.begin("vinfast", true)) {
      charged_Wh = prefs.getUInt("chgWh", 0);
      discharged_Wh = prefs.getUInt("dchgWh", 0);
      hv_mode_ = (HvMode)prefs.getUChar("hvMode", (uint8_t)HvMode::AutoSafe);
      hv_mode_req = hv_mode_;
      prefs.end();
    }
#endif
    saved_charged_Wh = charged_Wh;
    saved_discharged_Wh = discharged_Wh;
  }
  switch (selected_model) {  // a model picked by the user skips the detection
    case Model::Limo:
      set_family(Family::Limo);
      break;
    case Model::VF3VF5:
      set_family(Family::VF3VF5);
      break;
    case Model::VF67:
      set_family(Family::Gen2);
      gen2_model_ = Gen2Model::VF67;
      break;
    case Model::VF9:
      set_family(Family::Gen2);
      gen2_model_ = Gen2Model::VF9;
      break;
    case Model::VF8:
      set_family(Family::Gen2);
      gen2_model_ = Gen2Model::VF8;
      break;
    default:
      break;
  }
}

String VinFastBattery::get_status_html() {
  static const char* const names[] = {"Unknown (waiting for frames)", "VF Limo Green", "VF3 / VF5", "VF6 / VF7 / VF9"};
  static const char* const gen2_names[] = {"", " - model not known yet", " - VF6 / VF7", " - VF9", " - VF8"};
  static const char* const relay_names[] = {"-", "open", "closed", "STUCK CLOSED", "STUCK OPEN", "?", "?", "?"};
  static const char* const hv_names[] = {"HV off", "precharge", "HV on", "FAIL to HV on"};
  static const char* const seq_names[] = {"off",
                                          "PRECHARGING (waiting for main+)",
                                          "ON (relays closed)",
                                          "opening (waiting for current to fall)",
                                          "precharge failed, retrying",
                                          "LOCKED OUT after 3 failed attempts (press pause/resume to retry)"};
  /* On the heap: the web server runs this in the AsyncTCP task, which has only a 4 kB stack
     (CONFIG_ASYNC_TCP_STACK_SIZE). 2 kB here plus snprintf overflowed it -> RESET_PANIC. */
  static const size_t HTML_LEN = 2000;
  std::unique_ptr<char[]> buf(new (std::nothrow) char[HTML_LEN]);
  if (!buf) {
    return String();
  }
  char* html = buf.get();
  snprintf(
      html, HTML_LEN,
#if VINFAST_FORCE_HV_TEST
      "<h4 style='color:red'>BENCH TEST BUILD: HV request forced (pause/resume toggles it)</h4>"
#endif
      "<h4>Platform: %s%s (selected: %s)</h4>"
      "<h4>HV sequence: %s, attempt %u</h4>"
      "<h4>HV request sent (%s): %s</h4>"
      "<h4>Pack %u.%u V / link (inverter side) %u.%u V</h4>"
      "<h4>BMS HV state: %s (HV_Sts %u, Sys_STS %u, ERR_LEV %u)</h4>"
      "<h4>Relays: main+ %s, precharge %s, total- %s</h4>"
      "<h4>SOC (0x214, 0.1%%): %u.%u %% / SOC actual (0x215): %u.%u %% / SOE: %u.%u %%</h4>"
      "<h4>SOH: %u.%u %%</h4>"
      "<h4>Power allowed (0x209): charge %u.%u kW, discharge %u.%u kW</h4>"
      "<h4>Min cell: %u mV (no. %u) / Max cell: %u mV (no. %u) / Delta (0x206): %u mV</h4>"
      "<h4>Max temp probe %u / Min temp probe %u</h4>"
      "<h4>Nominal energy (0x332): %u.%u kWh</h4>"
      "<h4>Charge current allowed (0x126): %u.%u / peak %u.%u A</h4>"
      "<h4>Discharge current allowed (%s): %u.%u / peak %u.%u A</h4>"
      "<h4>CRC errors: %lu</h4>"
      "<h4>Gen2 challenge frames seen: 0x398 %u, 0x399 %u</h4>"
      "<h4>Energy counted by the emulator: charged %lu.%02lu kWh, discharged %lu.%02lu kWh</h4>"
      "<h4><a href='/vinfastuds'>UDS: read DTC / scan DID / RID / IO</a></h4>",
      names[(uint8_t)detected_family], detected_family == Family::Gen2 ? gen2_names[1 + (uint8_t)gen2_model_] : "",
      name_for(selected_model), seq_names[(uint8_t)hv_state_], hv_attempts_,
      detected_family == Family::Limo ? "0x0AA" : "0x199",
      !hv_controlled() ? "not sent (VF9: build with VINFAST_GEN2_HV_EXPERIMENTAL)" : (hv_request_out ? "ON" : "off"),
      pack_voltage_dV / 10, pack_voltage_dV % 10, link_voltage_dV / 10, link_voltage_dV % 10,
      hv_names[bms_hv_onoff_sts & 3], bms_hv_sts, bms_sys_sts, bms_err_lev, relay_names[relay_main_pos & 7],
      relay_names[relay_precharge & 7], relay_names[relay_total_neg & 7], soc_dpct / 10, soc_dpct % 10,
      soc_actual_dpct / 10, soc_actual_dpct % 10, soc_display_halfpct / 2, (soc_display_halfpct % 2) * 5,
      soh_halfpct / 2, (soh_halfpct % 2) * 5, chg_power_alw_dkW / 10, chg_power_alw_dkW % 10, dischg_power_alw_dkW / 10,
      dischg_power_alw_dkW % 10, cell_min_mV, cell_min_no, cell_max_mV, cell_max_no, status_206, temp_max_no,
      temp_min_no, nominal_energy_hWh / 10, nominal_energy_hWh % 10, raw_limit_a[0] / 10, raw_limit_a[0] % 10,
      raw_limit_a[1] / 10, raw_limit_a[1] % 10, detected_family == Family::Limo ? "0x128" : "0x125",
      raw_limit_b[0] / 10, raw_limit_b[0] % 10, raw_limit_b[1] / 10, raw_limit_b[1] % 10,
      (unsigned long)crc_error_count, auth_398_seen, auth_399_seen, (unsigned long)(charged_Wh / 1000),
      (unsigned long)((uint32_t)(charged_Wh / 10) % 100), (unsigned long)(discharged_Wh / 1000),
      (unsigned long)((uint32_t)(discharged_Wh / 10) % 100));
  CheckedHtml content;
  content += html;
  return content.take();
}
