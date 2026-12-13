#include "BMW-I3-BATTERY.h"
#include <Arduino.h>
#include "../communication/can/comm_can.h"
#include "../communication/contactorcontrol/comm_contactorcontrol.h"
#include "../datalayer/datalayer.h"
#include "../datalayer/datalayer_extended.h"
#include "../devboard/utils/common_functions.h"  //For CRC table
#include "../devboard/utils/events.h"
#ifndef SMALL_FLASH_DEVICE
#include "../devboard/utils/logging.h"  //For debug logging
#include "BATTERIES.h"
#endif  // SMALL_FLASH_DEVICE

/* Do not change code below unless you are sure what you are doing */

#ifndef SMALL_FLASH_DEVICE
// BMW i3 60Ah cell characterization data (96 cells in series).
// Voltage in mV, SOC in pptt (10000 = 100%). Descending voltage order.
static const uint16_t bmwi3_voltage_table_60ah[] = {4085, 4073, 4063, 4050, 4029, 4009, 3994, 3980, 3953,
                                                    3923, 3901, 3877, 3855, 3835, 3819, 3802, 3785, 3763,
                                                    3737, 3707, 3684, 3665, 3642, 3603, 3578, 3554, 3542};
static const uint16_t bmwi3_soc_table_60ah[] = {10000, 9800, 9600, 9400, 9000, 8500, 8000, 7500, 7000,
                                                6500,  6000, 5500, 5000, 4500, 4000, 3500, 3000, 2500,
                                                2000,  1500, 1200, 1000, 800,  500,  300,  100,  0};
static constexpr uint8_t BMWI3_TABLE_SIZE_60AH = sizeof(bmwi3_voltage_table_60ah) / sizeof(bmwi3_voltage_table_60ah[0]);

// BMW i3 94Ah cell characterization data (96 cells in series).
// Voltage in mV, SOC in pptt (10000 = 100%). Descending voltage order.
static const uint16_t bmwi3_voltage_table_94ah[] = {4145, 4113, 4092, 4073, 4035, 3990, 3946, 3904, 3863,
                                                    3821, 3776, 3737, 3701, 3669, 3644, 3625, 3608, 3592,
                                                    3575, 3555, 3541, 3529, 3515, 3491, 3478, 3466, 3460};
static const uint16_t bmwi3_soc_table_94ah[] = {10000, 9800, 9600, 9400, 9000, 8500, 8000, 7500, 7000,
                                                6500,  6000, 5500, 5000, 4500, 4000, 3500, 3000, 2500,
                                                2000,  1500, 1200, 1000, 800,  500,  300,  100,  0};
static constexpr uint8_t BMWI3_TABLE_SIZE_94AH = sizeof(bmwi3_voltage_table_94ah) / sizeof(bmwi3_voltage_table_94ah[0]);

// BMW i3 120Ah cell characterization data (96 cells in series).
// Voltage in mV, SOC in pptt (10000 = 100%). Descending voltage order.
static const uint16_t bmwi3_voltage_table_120ah[] = {4200, 4123, 4102, 4081, 4041, 3993, 3946, 3901, 3859,
                                                     3817, 3775, 3733, 3684, 3649, 3625, 3608, 3593, 3579,
                                                     3564, 3546, 3530, 3518, 3504, 3476, 3453, 3438, 3434};
static const uint16_t bmwi3_soc_table_120ah[] = {10000, 9800, 9600, 9400, 9000, 8500, 8000, 7500, 7000,
                                                 6500,  6000, 5500, 5000, 4500, 4000, 3500, 3000, 2500,
                                                 2000,  1500, 1200, 1000, 800,  500,  300,  100,  0};
static constexpr uint8_t BMWI3_TABLE_SIZE_120AH =
    sizeof(bmwi3_voltage_table_120ah) / sizeof(bmwi3_voltage_table_120ah[0]);

static constexpr uint32_t HAVRLA_NO_LIMIT_W = 0xFFFFFFFFUL;

static uint16_t interpolate_soc_from_voltage_mV(int32_t v_mV, const uint16_t* vtab, const uint16_t* stab,
                                                uint8_t tsize) {
  if (v_mV >= (int32_t)vtab[0]) {
    return stab[0];
  }
  if (v_mV <= (int32_t)vtab[tsize - 1]) {
    return stab[tsize - 1];
  }
  for (uint8_t i = 0; i < tsize - 1; i++) {
    if (v_mV <= (int32_t)vtab[i] && v_mV >= (int32_t)vtab[i + 1]) {
      int32_t v_hi = vtab[i];
      int32_t v_lo = vtab[i + 1];
      int32_t s_hi = stab[i];
      int32_t s_lo = stab[i + 1];
      return (uint16_t)(s_lo + (v_mV - v_lo) * (s_hi - s_lo) / (v_hi - v_lo));
    }
  }
  return 0;
}

static uint16_t interpolate_voltage_from_soc_pptt(uint16_t soc_pptt, const uint16_t* vtab, const uint16_t* stab,
                                                  uint8_t tsize) {
  if (soc_pptt >= stab[0]) {
    return vtab[0];
  }
  if (soc_pptt <= stab[tsize - 1]) {
    return vtab[tsize - 1];
  }
  for (uint8_t i = 0; i < tsize - 1; i++) {
    if (soc_pptt <= stab[i] && soc_pptt >= stab[i + 1]) {
      int32_t v_hi = vtab[i];
      int32_t v_lo = vtab[i + 1];
      int32_t s_hi = stab[i];
      int32_t s_lo = stab[i + 1];
      if (s_hi == s_lo) {
        return (uint16_t)v_hi;
      }
      return (uint16_t)(v_lo + ((int32_t)soc_pptt - s_lo) * (v_hi - v_lo) / (s_hi - s_lo));
    }
  }
  return vtab[tsize - 1];
}

// Smoothstep gain: x = 0 -> 0, x >= span -> 1024, with a soft ramp in between
static uint16_t smooth_gain_1024(uint16_t x, uint16_t span) {
  if (span == 0 || x >= span) {
    return 1024;
  }
  uint32_t t = ((uint32_t)x * 1024U) / span;
  uint64_t gain = (uint64_t)t * (uint64_t)t * (uint64_t)(3U * 1024U - 2U * t);  // 3t^2 - 2t^3
  gain /= (1024ULL * 1024ULL);
  return (uint16_t)gain;
}

// W = (dV / 10) * (dA / 10) = dV * dA / 100
static uint32_t havrla_current_to_power_W(uint16_t voltage_dV, uint32_t current_dA) {
  return ((uint32_t)voltage_dV * current_dA + 50U) / 100U;
}

// SOC_Havrla based charge limit near full: from 98.0 % ramp from 30 A down to 1 A at 99.8 %, then hold 1 A.
static uint32_t havrla_soc_charge_power_limit_W(uint16_t soc_pptt, uint16_t voltage_dV) {
  static const uint16_t SOC_LIMIT_START_PPTT = 9800;
  static const uint16_t SOC_LIMIT_ONE_AMP_PPTT = 9980;
  static const uint16_t CHARGE_LIMIT_START_DA = 300;  // 30.0 A
  static const uint16_t CHARGE_LIMIT_END_DA = 10;     // 1.0 A

  if (soc_pptt < SOC_LIMIT_START_PPTT || voltage_dV == 0) {
    return HAVRLA_NO_LIMIT_W;
  }
  uint32_t current_limit_dA = CHARGE_LIMIT_END_DA;
  if (soc_pptt < SOC_LIMIT_ONE_AMP_PPTT) {
    uint32_t progress_pptt = (uint32_t)soc_pptt - SOC_LIMIT_START_PPTT;
    uint32_t span_pptt = SOC_LIMIT_ONE_AMP_PPTT - SOC_LIMIT_START_PPTT;
    uint32_t current_drop_dA = CHARGE_LIMIT_START_DA - CHARGE_LIMIT_END_DA;
    current_limit_dA = CHARGE_LIMIT_START_DA - ((progress_pptt * current_drop_dA + span_pptt / 2U) / span_pptt);
  }
  return havrla_current_to_power_W(voltage_dV, current_limit_dA);
}

// Cell voltage limit ramp. The SOC points select voltages from the matching 60/94/120Ah table.
// current_*_dA is in deciamps (300 = 30.0 A). current_rise_dA_per_min only limits release of the limit.
struct HavrlaCellLimitConfig {
  uint16_t soc_start_pptt;  // table voltage where the ramp starts at current_start_dA
  uint16_t soc_end_pptt;    // table voltage where the ramp reaches current_end_dA (held beyond it)
  uint16_t current_start_dA;
  uint16_t current_end_dA;
  uint16_t current_rise_dA_per_min;
};

// Charge: hold about 1 A for a short settling/CV phase before balancing
static const HavrlaCellLimitConfig HAVRLA_CELL_CHARGE_LIMIT_60AH = {9700, 9980, 150, 10, 10};
static const HavrlaCellLimitConfig HAVRLA_CELL_CHARGE_LIMIT_94AH = {9750, 9980, 250, 10, 10};
static const HavrlaCellLimitConfig HAVRLA_CELL_CHARGE_LIMIT_120AH = {9800, 9980, 300, 10, 10};

// Discharge: 60Ah is the softest pack, 120Ah the stiffest
static const HavrlaCellLimitConfig HAVRLA_CELL_DISCHARGE_LIMIT_60AH = {1200, 1000, 300, 10, 10};
static const HavrlaCellLimitConfig HAVRLA_CELL_DISCHARGE_LIMIT_94AH = {1100, 900, 300, 50, 10};
static const HavrlaCellLimitConfig HAVRLA_CELL_DISCHARGE_LIMIT_120AH = {1100, 500, 300, 10, 20};

// Cell voltage used for limiting: cell max (charge) or cell min (discharge). Falls back to pack voltage / 96
// when cell min/max is not ready or does not agree with the pack voltage.
static uint16_t havrla_limit_cell_voltage_mV(uint16_t cell_min_mV, uint16_t cell_max_mV, uint16_t voltage_dV,
                                             uint8_t number_of_cells, bool use_max) {
  uint16_t pack_avg_cell_mV = (uint16_t)(((uint32_t)voltage_dV * 100U + number_of_cells / 2U) / number_of_cells);
  bool cell_minmax_valid = (cell_min_mV > 2500 && cell_min_mV < 4500 && cell_max_mV > 2500 && cell_max_mV < 4500 &&
                            cell_max_mV >= cell_min_mV && !(cell_min_mV == 3700 && cell_max_mV == 3700));
  bool pack_avg_between_minmax = (pack_avg_cell_mV >= cell_min_mV && pack_avg_cell_mV <= cell_max_mV);
  if (cell_minmax_valid && pack_avg_between_minmax) {
    return use_max ? cell_max_mV : cell_min_mV;
  }
  return pack_avg_cell_mV;
}

// Applies a raw current limit through a filter that tightens immediately but releases upward
// by at most current_rise_dA_per_min. Returns the power limit, or HAVRLA_NO_LIMIT_W when inactive.
static uint32_t havrla_filtered_limit_W(bool raw_limit_active, uint32_t raw_current_limit_dA, uint16_t voltage_dV,
                                        const HavrlaCellLimitConfig* config, bool* filter_initialized,
                                        uint16_t* filtered_current_limit_dA, uint32_t* last_update_ms) {
  uint32_t now_ms = millis();

  if (!*filter_initialized) {
    if (!raw_limit_active) {
      return HAVRLA_NO_LIMIT_W;
    }
    *filtered_current_limit_dA = (uint16_t)raw_current_limit_dA;
    *last_update_ms = now_ms;
    *filter_initialized = true;
    return havrla_current_to_power_W(voltage_dV, *filtered_current_limit_dA);
  }

  uint32_t target_current_dA = raw_limit_active ? raw_current_limit_dA : config->current_start_dA;
  uint32_t filtered_current_dA = *filtered_current_limit_dA;

  if (target_current_dA <= filtered_current_dA) {
    // More restrictive limit: apply immediately, without accumulating release credit
    filtered_current_dA = target_current_dA;
    *last_update_ms = now_ms;
  } else {
    // Less restrictive limit: release only slowly
    uint32_t elapsed_ms = now_ms - *last_update_ms;
    uint32_t max_rise_dA = (uint32_t)(((uint64_t)elapsed_ms * config->current_rise_dA_per_min) / 60000ULL);
    if (max_rise_dA > 0) {
      uint32_t delta_dA = target_current_dA - filtered_current_dA;
      uint32_t step_dA = (delta_dA < max_rise_dA) ? delta_dA : max_rise_dA;
      filtered_current_dA += step_dA;
      if (step_dA >= delta_dA) {
        // Target reached; discard unused time so the next release cannot jump
        *last_update_ms = now_ms;
      } else {
        // Consume only the time that corresponds to the applied step
        *last_update_ms += (uint32_t)((((uint64_t)step_dA * 60000ULL) + config->current_rise_dA_per_min - 1U) /
                                      config->current_rise_dA_per_min);
      }
    }
  }

  if (filtered_current_dA > 65535U) {
    filtered_current_dA = 65535U;
  }
  *filtered_current_limit_dA = (uint16_t)filtered_current_dA;

  // Raw limit inactive and released back to the start current: disable this extra limit again
  if (!raw_limit_active && filtered_current_dA >= config->current_start_dA) {
    *filter_initialized = false;
    *filtered_current_limit_dA = 0;
    *last_update_ms = now_ms;
    return HAVRLA_NO_LIMIT_W;
  }
  return havrla_current_to_power_W(voltage_dV, filtered_current_dA);
}

// Charge limit from the highest cell voltage near full (voltage rises towards soc_end_pptt).
// voltage_shift_mV moves the whole ramp (start and end) up by that many mV.
// ramp_start_current_dA above the configured start current extends the ramp downwards with the same slope,
// so the limit starts at that current instead of jumping down to the configured start current.
static uint32_t havrla_cell_charge_limit_W(uint16_t limit_cell_mV, uint16_t voltage_dV, const uint16_t* vtab,
                                           const uint16_t* stab, uint8_t tsize, const HavrlaCellLimitConfig* config,
                                           uint16_t voltage_shift_mV, uint16_t ramp_start_current_dA,
                                           bool* filter_initialized, uint16_t* filtered_current_limit_dA,
                                           uint32_t* last_update_ms) {
  if (voltage_dV == 0 || config->soc_end_pptt <= config->soc_start_pptt ||
      config->current_start_dA <= config->current_end_dA) {
    return HAVRLA_NO_LIMIT_W;
  }
  uint16_t voltage_start_mV =
      interpolate_voltage_from_soc_pptt(config->soc_start_pptt, vtab, stab, tsize) + voltage_shift_mV;
  uint16_t voltage_end_mV =
      interpolate_voltage_from_soc_pptt(config->soc_end_pptt, vtab, stab, tsize) + voltage_shift_mV;

  HavrlaCellLimitConfig ramp_config = *config;
  if (ramp_start_current_dA > config->current_start_dA && voltage_end_mV > voltage_start_mV) {
    // Keep the slope (A per mV) and move the ramp start down until the line reaches ramp_start_current_dA
    uint32_t span_mV = (uint32_t)voltage_end_mV - voltage_start_mV;
    uint32_t config_drop_dA = config->current_start_dA - config->current_end_dA;
    uint32_t extra_mV =
        ((uint32_t)(ramp_start_current_dA - config->current_start_dA) * span_mV + config_drop_dA / 2U) / config_drop_dA;
    if (extra_mV < voltage_start_mV) {
      voltage_start_mV -= (uint16_t)extra_mV;
      ramp_config.current_start_dA = ramp_start_current_dA;
    }
  }
  config = &ramp_config;

  bool raw_limit_active = true;
  uint32_t raw_current_limit_dA = config->current_end_dA;
  if (voltage_end_mV <= voltage_start_mV) {
    raw_limit_active = (limit_cell_mV >= voltage_start_mV);
  } else if (limit_cell_mV < voltage_start_mV) {
    raw_limit_active = false;
  } else if (limit_cell_mV < voltage_end_mV) {
    uint32_t progress_mV = (uint32_t)limit_cell_mV - voltage_start_mV;
    uint32_t span_mV = (uint32_t)voltage_end_mV - voltage_start_mV;
    uint32_t current_drop_dA = config->current_start_dA - config->current_end_dA;
    raw_current_limit_dA = config->current_start_dA - ((progress_mV * current_drop_dA + span_mV / 2U) / span_mV);
  }
  return havrla_filtered_limit_W(raw_limit_active, raw_current_limit_dA, voltage_dV, config, filter_initialized,
                                 filtered_current_limit_dA, last_update_ms);
}

// Discharge limit from the lowest cell voltage near empty (voltage falls towards soc_end_pptt)
static uint32_t havrla_cell_discharge_limit_W(uint16_t limit_cell_mV, uint16_t voltage_dV, const uint16_t* vtab,
                                              const uint16_t* stab, uint8_t tsize, const HavrlaCellLimitConfig* config,
                                              bool* filter_initialized, uint16_t* filtered_current_limit_dA,
                                              uint32_t* last_update_ms) {
  if (voltage_dV == 0 || config->soc_start_pptt <= config->soc_end_pptt ||
      config->current_start_dA <= config->current_end_dA) {
    return HAVRLA_NO_LIMIT_W;
  }
  uint16_t voltage_start_mV = interpolate_voltage_from_soc_pptt(config->soc_start_pptt, vtab, stab, tsize);
  uint16_t voltage_end_mV = interpolate_voltage_from_soc_pptt(config->soc_end_pptt, vtab, stab, tsize);

  bool raw_limit_active = true;
  uint32_t raw_current_limit_dA = config->current_end_dA;
  if (voltage_start_mV <= voltage_end_mV) {
    raw_limit_active = (limit_cell_mV <= voltage_start_mV);
  } else if (limit_cell_mV > voltage_start_mV) {
    raw_limit_active = false;
  } else if (limit_cell_mV > voltage_end_mV) {
    uint32_t progress_mV = (uint32_t)voltage_start_mV - limit_cell_mV;
    uint32_t span_mV = (uint32_t)voltage_start_mV - voltage_end_mV;
    uint32_t current_drop_dA = config->current_start_dA - config->current_end_dA;
    raw_current_limit_dA = config->current_start_dA - ((progress_mV * current_drop_dA + span_mV / 2U) / span_mV);
  }
  return havrla_filtered_limit_W(raw_limit_active, raw_current_limit_dA, voltage_dV, config, filter_initialized,
                                 filtered_current_limit_dA, last_update_ms);
}
#endif  // SMALL_FLASH_DEVICE

static uint8_t calculateCRC(CAN_frame rx_frame, uint8_t length, uint8_t initial_value) {
  uint8_t crc = initial_value;
  for (uint8_t j = 1; j < length; j++) {  //start at 1, since 0 is the CRC
    crc = crc8_table_SAE_J1850_ZER0[(crc ^ static_cast<uint8_t>(rx_frame.data.u8[j])) % 256];
  }
  return crc;
}

uint8_t BmwI3Battery::increment_alive_counter(uint8_t counter) {
  counter++;
  if (counter > ALIVE_MAX_VALUE) {
    counter = 0;
  }
  return counter;
}

#ifndef SMALL_FLASH_DEVICE
static uint32_t sme_be32(const uint8_t* d);
#endif

void BmwI3Battery::initiate_balancing() {
  UserRequestBalancing = REQUESTED;
  UserRequestBalancingMillis = millis();
#ifndef SMALL_FLASH_DEVICE
  const SymDidRead* r = last_balancings();
  session_ref_valid = r != nullptr;
  session_ref_sme_time = r ? sme_be32(&r->data[4]) : 0;
  const uint16_t cell_min = datalayer_battery->status.cell_min_voltage_mV;
  const uint16_t cell_max = datalayer_battery->status.cell_max_voltage_mV;
  session_start_delta_mV = (cell_min > 0 && cell_max >= cell_min) ? (int16_t)(cell_max - cell_min) : -1;
  session_end_delta_mV = -1;
  balancing_session = SESSION_RUNNING;
#endif
}

#ifndef SMALL_FLASH_DEVICE
void BmwI3Battery::start_uds_request(const CAN_frame* request) {
  uds_rx_active = false;
  uds_rx_pending = false;
  transmit_can_frame(request);
}

// Frames from 0x607 carry the tester address 0xF1 in byte 0, then a normal ISO-TP frame. Returns
// true once a whole answer is in uds_rx, but not for 7F xx 78, which only says the answer is coming.
bool BmwI3Battery::collect_uds_answer(const CAN_frame& rx_frame) {
  const uint8_t* d = rx_frame.data.u8;
  if (rx_frame.DLC < 3 || d[0] != 0xF1) {
    return false;
  }
  uint8_t start;
  switch (d[1] >> 4) {
    case 0x0:  // Single frame
      uds_rx_length = d[1] & 0x0F;
      if (uds_rx_length == 0 || uds_rx_length > rx_frame.DLC - 2) {
        return false;
      }
      uds_rx_received = 0;
      uds_rx_active = false;
      start = 2;
      break;
    case 0x1:  // First frame
      uds_rx_length = ((d[1] & 0x0F) << 8) | d[2];
      if (uds_rx_length < 7) {
        return false;
      }
      uds_rx_received = 0;
      uds_rx_active = true;
      start = 3;
      transmit_can_frame(&BMW_6F1_CONTINUE);  // flow control: send the rest
      break;
    case 0x2:  // Consecutive frame
      if (!uds_rx_active) {
        return false;
      }
      start = 2;
      break;
    default:
      return false;
  }
  for (uint8_t i = start; i < rx_frame.DLC && uds_rx_received < uds_rx_length; i++) {
    if (uds_rx_received < UDS_RX_MAX) {
      uds_rx[uds_rx_received] = d[i];
    }
    uds_rx_received++;
  }
  if (uds_rx_received < uds_rx_length) {
    return false;
  }
  uds_rx_active = false;
  if (uds_rx_length >= 3 && uds_rx[0] == 0x7F && uds_rx[2] == 0x78) {
    uds_rx_pending = true;
    uds_pending_ms = millis();
    return false;
  }
  uds_rx_pending = false;
  return true;
}

// Answer to 19 02 09: 59 02 <availability mask>, then 3 bytes code and 1 byte status per DTC
void BmwI3Battery::handle_dtc_answer() {
  DATALAYER_BATTERY_DTC_TYPE& dtc = datalayer_battery->dtc;
  dtc_answer_done = true;
  const uint16_t kept = uds_rx_length < UDS_RX_MAX ? uds_rx_length : UDS_RX_MAX;
  const bool valid = kept >= 3 && uds_rx[0] == 0x59 && uds_rx[1] == 0x02;
  if (valid) {
    crash_flag = false;
    for (uint16_t offset = 3; offset + 3 < kept; offset += 4) {
      const uint32_t code = ((uint32_t)uds_rx[offset] << 16) | ((uint32_t)uds_rx[offset + 1] << 8) | uds_rx[offset + 2];
      if (code == DTC_SME_CRASH_FLAG && uds_rx[offset + 3] != 0) {
        crash_flag = true;
      }
    }
  }
  if (!dtc_for_table) {
    return;  // the crash flag check after startup leaves the DTC table alone
  }
  dtc.dtc_last_read_millis = millis();
  if (!valid) {
    dtc.dtc_read_failed = true;
    return;
  }
  uint8_t count = 0;
  for (uint16_t offset = 3; offset + 3 < kept && count < DATALAYER_BATTERY_DTC_TYPE::MAX_DTC_COUNT; offset += 4) {
    const uint32_t code = ((uint32_t)uds_rx[offset] << 16) | ((uint32_t)uds_rx[offset + 1] << 8) | uds_rx[offset + 2];
    const uint8_t status = uds_rx[offset + 3];
    if (code == 0 && status == 0) {
      continue;
    }
    dtc.dtc_codes[count] = code;
    dtc.dtc_status[count] = status;
    count++;
  }
  dtc.dtc_count = count;
  const uint16_t reported = (uds_rx_length - 3) / 4;
  dtc.dtc_reported_count = reported > count ? reported : count;
  dtc.dtc_read_failed = false;
}

void BmwI3Battery::handle_contactor_release_answer() {
  if (uds_rx_length >= 3 && uds_rx[0] == 0x7F) {
    contactor_release_nrc_code = uds_rx[2];
  } else if (uds_rx_length >= 4 && uds_rx[0] == 0x62 && uds_rx[1] == 0xDD && uds_rx[2] == 0x61) {
    contactor_release = uds_rx[3];
    contactor_release_nrc_code = 0;
  } else {
    return;
  }
  contactor_release_answer_ms = millis();
}

static uint32_t sme_be32(const uint8_t* d) {
  return ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) | ((uint32_t)d[2] << 8) | d[3];
}

const BmwI3Battery::SymDidRead* BmwI3Battery::last_balancings() {
  for (uint8_t i = 0; i < SYM_DID_COUNT; i++) {
    const SymDidRead& r = sym_reads[i];
    if (r.did == 0xDDC9) {
      return (r.read_ms != 0 && r.nrc == 0 && r.stored >= 9) ? &r : nullptr;
    }
  }
  return nullptr;
}

String BmwI3Battery::balancing_session_text() {
  switch (balancing_session) {
    case SESSION_NONE:
      return String();
    case SESSION_RUNNING:
      return "running";
    default:
      break;
  }
  const SymDidRead* r = last_balancings();
  if (!r || (long)(r->read_ms - session_end_ms) <= 0) {
    return "checking...";  // 0xDDC9 not read again since Stop Balancing
  }
  if (!session_ref_valid) {
    return "unknown, the balancing history was not read before Start";
  }
  if (sme_be32(&r->data[4]) == session_ref_sme_time) {
    return "no balancing recorded";
  }
  const uint32_t seconds = sme_be32(&r->data[0]);
  String text = "successful, balanced ";
  if (seconds < 3600) {
    text += String(seconds / 60) + " min";
  } else {
    text += String(seconds / 3600) + " h " + String((seconds % 3600) / 60) + " min";
  }
  if (session_start_delta_mV >= 0) {
    if (session_end_delta_mV < 0) {
      text += " / checking...";
    } else {
      const int16_t drop = session_start_delta_mV - session_end_delta_mV;
      text += " / " + String(drop < 0 ? "+" : "") + String(drop < 0 ? -drop : drop) + " mV";
    }
  }
  return text;
}

void BmwI3Battery::send_sym_request() {
  sym_reads[sym_index].asked = true;
  BMW_6F1_SYM.data.u8[3] = sym_reads[sym_index].did >> 8;
  BMW_6F1_SYM.data.u8[4] = sym_reads[sym_index].did & 0xFF;
  start_uds_request(&BMW_6F1_SYM);
}

// The answer to the 0x22 request of sym_reads[sym_index]
void BmwI3Battery::handle_sym_response() {
  SymDidRead& r = sym_reads[sym_index];
  const uint16_t kept = uds_rx_length < UDS_RX_MAX ? uds_rx_length : UDS_RX_MAX;
  if (kept >= 3 && uds_rx[0] == 0x7F) {
    r.nrc = uds_rx[2];
  } else if (kept >= 3 && uds_rx[0] == 0x62 && uds_rx[1] == (r.did >> 8) && uds_rx[2] == (r.did & 0xFF)) {
    r.nrc = 0;
    r.length = uds_rx_length - 3;
    r.stored = (kept - 3) < SYM_DATA_MAX ? (kept - 3) : SYM_DATA_MAX;
    memcpy(r.data, &uds_rx[3], r.stored);
  } else {
    return;
  }
  r.read_ms = millis();
}

void BmwI3Battery::soc_cal_set_step(SocCalStep step) {
  soc_cal_step = step;
  soc_cal_step_ms = millis();
}

void BmwI3Battery::soc_cal_fail(SocCalFailure failure) {
  soc_cal_failure = failure;
  soc_cal_set_step(CAL_FAILED);
}

// Timed steps of the SOC calibration. The UDS steps are sent from the 640 ms polling slot.
void BmwI3Battery::run_soc_calibration(unsigned long currentMillis) {
  if (soc_cal_requested) {
    soc_cal_requested = false;
    if (!soc_calibration_running()) {
      soc_cal_failure = CAL_FAIL_NONE;
      soc_cal_nrc = 0;
      soc_cal_before = -1;
      soc_cal_after = -1;
      if (UserRequestBalancing != NONE) {
        soc_cal_fail(CAL_FAIL_BALANCING);
      } else {
        soc_cal_set_step(CAL_STOP_POWER);
      }
    }
  }
  const unsigned long elapsed = currentMillis - soc_cal_step_ms;
  switch (soc_cal_step) {
    case CAL_STOP_POWER:
      if ((battery_current > -SOC_CAL_IDLE_CURRENT_DA && battery_current < SOC_CAL_IDLE_CURRENT_DA) ||
          elapsed >= SOC_CAL_STOP_POWER_MAX_MS) {
        soc_cal_set_step(CAL_OPENING);
      }
      break;
    case CAL_OPENING:
      if (battery_status_disconnecting_switch == 0) {
        soc_cal_set_step(CAL_SETTLE);
      } else if (elapsed >= SOC_CAL_OPEN_TIMEOUT_MS) {
        soc_cal_fail(CAL_FAIL_NOT_OPEN);
      }
      break;
    case CAL_SETTLE:
      if (elapsed >= SOC_CAL_SETTLE_MS) {
        soc_cal_set_step(CAL_READ_BEFORE);
      }
      break;
    case CAL_WAIT:
      if (elapsed >= SOC_CAL_WAIT_MS) {
        soc_cal_set_step(CAL_READ_AFTER);
      }
      break;
    default:
      break;
  }
}

// The answer to the request of the SOC_CAL slot: 62 DD C4 <SOC 0.01 %> <plausibility>, or 6E DD 78
void BmwI3Battery::handle_soc_cal_answer() {
  soc_cal_answered = true;
  if (uds_rx_length >= 3 && uds_rx[0] == 0x7F) {
    soc_cal_nrc = uds_rx[2];
    soc_cal_fail(soc_cal_step == CAL_WRITE ? CAL_FAIL_REFUSED : CAL_FAIL_READ);
    return;
  }
  switch (soc_cal_step) {
    case CAL_READ_BEFORE:
    case CAL_READ_AFTER:
      if (uds_rx_length >= 5 && uds_rx[0] == 0x62 && uds_rx[1] == 0xDD && uds_rx[2] == 0xC4) {
        const int32_t soc = ((int32_t)uds_rx[3] << 8) | uds_rx[4];
        if (soc_cal_step == CAL_READ_BEFORE) {
          soc_cal_before = soc;
          soc_cal_set_step(CAL_WRITE);
        } else {
          soc_cal_after = soc;
          soc_cal_set_step(CAL_DONE);
        }
      } else {
        soc_cal_fail(CAL_FAIL_READ);
      }
      break;
    case CAL_WRITE:
      if (uds_rx_length >= 3 && uds_rx[0] == 0x6E && uds_rx[1] == 0xDD && uds_rx[2] == 0x78) {
        soc_cal_set_step(CAL_WAIT);
      } else {
        soc_cal_fail(CAL_FAIL_REFUSED);
      }
      break;
    default:
      break;
  }
}

static String soc_cal_percent(int32_t soc) {
  if (soc < 0) {
    return "?";
  }
  const int32_t hundredths = soc % 100;
  return String(soc / 100) + (hundredths < 10 ? ".0" : ".") + String(hundredths) + " %";
}

static String soc_cal_hex(uint8_t value) {
  return String(value < 0x10 ? "0" : "") + String(value, HEX);
}

String BmwI3Battery::soc_calibration_text() {
  switch (soc_cal_step) {
    case CAL_IDLE:
      return String();
    case CAL_STOP_POWER:
      return "running: stopping power";
    case CAL_OPENING:
      return "running: opening contactors";
    case CAL_SETTLE:
      return "running: waiting for the rest voltage";
    case CAL_READ_BEFORE:
      return "running: reading SOC";
    case CAL_WRITE:
      return "running: sending recalibration, SOC before " + soc_cal_percent(soc_cal_before);
    case CAL_WAIT:
      return "running: SME recalibrating, SOC before " + soc_cal_percent(soc_cal_before);
    case CAL_READ_AFTER:
      return "running: reading new SOC";
    case CAL_DONE:
      return "done: " + soc_cal_percent(soc_cal_before) + " &rarr; " + soc_cal_percent(soc_cal_after);
    default:
      break;
  }
  switch (soc_cal_failure) {
    case CAL_FAIL_BALANCING:
      return "failed: balancing is active";
    case CAL_FAIL_NOT_OPEN:
      return "failed: contactors did not open";
    case CAL_FAIL_REFUSED:
      return soc_cal_nrc ? "failed: SME refused (7F 2E " + soc_cal_hex(soc_cal_nrc) + ")"
                         : String("failed: unexpected answer from the SME");
    case CAL_FAIL_NO_ANSWER:
      return "failed: no answer from the SME";
    case CAL_FAIL_READ:
      return soc_cal_nrc ? "failed: SOC read refused (7F 22 " + soc_cal_hex(soc_cal_nrc) + ")"
                         : String("failed: unexpected SOC answer");
    default:
      return "failed";
  }
}

#endif  // SMALL_FLASH_DEVICE

void BmwI3Battery::end_balancing() {
  UserRequestBalancing = NONE;
  UserRequestBalancingMillis = 0;
  balancing_mode_active = false;
  can_communication_stopped = false;
  BMW_12F.data.u8[3] = BMW_12F_BYTE3_ACTIVE;  // Restore active state
  cmdState = SOC;
  battery_info_available = false;
#ifndef SMALL_FLASH_DEVICE
  sym_poll_due = true;  // read what the SME logged about the balancing it just did
  if (balancing_session == SESSION_RUNNING) {
    balancing_session = SESSION_ENDED;
    session_end_ms = millis();
  }
#endif
  set_event(EVENT_BALANCING_END, 0, battery_index);
}

#ifndef SMALL_FLASH_DEVICE
void BmwI3Battery::calculate_soc_havrla() {
  if (!battery_awake) {
    return;
  }

  // Determine cell voltage to use (mV)
  uint16_t cell_v_mV;
  uint16_t cell_min = datalayer_battery->status.cell_min_voltage_mV;
  uint16_t cell_max = datalayer_battery->status.cell_max_voltage_mV;
  uint16_t avg_mV = ((uint32_t)battery_volts * 100U) / NUMBER_OF_CELLS;  // dV -> mV per cell

  bool cell_minmax_valid = (cell_min > 2500 && cell_min < 4500 && cell_max > 2500 && cell_max < 4500 &&
                            cell_max >= cell_min && !(cell_min == 3700 && cell_max == 3700));

  if (!cell_minmax_valid) {
    // Cell min/max not known yet; fall back to pack average
    cell_v_mV = avg_mV;
  } else if (avg_mV > 3900) {
    cell_v_mV = cell_max;  // Near full, the most charged cell decides
  } else {
    cell_v_mV = cell_min;  // Near empty, the most discharged cell decides
  }

  // Select lookup table based on detected battery variant.
  const uint16_t* vtab;
  const uint16_t* stab;
  uint8_t tsize;
  if (detectedBattery == BATTERY_120AH) {
    vtab = bmwi3_voltage_table_120ah;
    stab = bmwi3_soc_table_120ah;
    tsize = BMWI3_TABLE_SIZE_120AH;
  } else if (detectedBattery == BATTERY_94AH) {
    vtab = bmwi3_voltage_table_94ah;
    stab = bmwi3_soc_table_94ah;
    tsize = BMWI3_TABLE_SIZE_94AH;
  } else {
    vtab = bmwi3_voltage_table_60ah;
    stab = bmwi3_soc_table_60ah;
    tsize = BMWI3_TABLE_SIZE_60AH;
  }

  // Current correction per cell in mV: (R_pack + R_offset) * I / cells.
  // pack_resistance_uV_per_dA is µV/dA per pack, havrla_correction_offset_mOhm × 100 = µV/dA.
  int32_t total_r_uV_per_dA = (int32_t)pack_resistance_uV_per_dA + (int32_t)havrla_correction_offset_mOhm * 100;
  int32_t correction_mV = (total_r_uV_per_dA * (int32_t)battery_current) / (int32_t)NUMBER_OF_CELLS / 1000;

  // Fade the correction smoothly to zero over the last 0.5 % near 0 % and 100 %.
  // The uncorrected SOC is only used to find out how close to the edges we are.
  static const uint16_t HAVRLA_CORRECTION_FADE_PPTT = 50;
  uint16_t soc_uncorrected = interpolate_soc_from_voltage_mV((int32_t)cell_v_mV, vtab, stab, tsize);
  uint16_t edge_distance_pptt = HAVRLA_CORRECTION_FADE_PPTT;
  if (soc_uncorrected < HAVRLA_CORRECTION_FADE_PPTT) {
    edge_distance_pptt = soc_uncorrected;
  } else if (soc_uncorrected > (10000U - HAVRLA_CORRECTION_FADE_PPTT)) {
    edge_distance_pptt = 10000U - soc_uncorrected;
  }
  correction_mV = (correction_mV * (int32_t)smooth_gain_1024(edge_distance_pptt, HAVRLA_CORRECTION_FADE_PPTT)) / 1024;

  // Open-circuit voltage = measured voltage - I * R. Charging current is positive and lifts the
  // measured voltage, so the correction is subtracted; discharging (negative) adds it back.
  int32_t corrected_v = (int32_t)cell_v_mV - correction_mV;
  uint16_t soc_raw = interpolate_soc_from_voltage_mV(corrected_v, vtab, stab, tsize);

  // Close to the displayed value, move at most about 1 % SOC per minute instead of following
  // the loop rate. Outside that window a faster EWMA lets SOC settle after start-up or big changes.
  static const uint16_t HAVRLA_SLOW_WINDOW_PPTT = 500;   // 5.00 % SOC
  static const uint32_t HAVRLA_SLOW_MS_PER_PPTT = 600;   // 0.01 % every 600 ms = 1 %/min
  static const int16_t HAVRLA_CURRENT_DEADBAND_DA = 10;  // ±1.0 A
  static const int32_t HAVRLA_EWMA_DEN = 20;

  uint32_t now_ms = millis();

  if (!soc_havrla_initialized) {
    soc_havrla_pptt = soc_raw;
    soc_havrla_ewma = (int32_t)soc_raw * HAVRLA_EWMA_DEN;
    soc_havrla_last_slow_update_ms = now_ms;
    soc_havrla_initialized = true;
    DEBUG_PRINTF("[SOC_Havrla] INIT: raw_soc=%u pptt, cell_v=%d mV, corr_v=%ld mV, R=%lu uV/dA\n", soc_raw,
                 (int16_t)cell_v_mV, corrected_v, pack_resistance_uV_per_dA);
    return;
  }

  int32_t displayed_soc = (int32_t)soc_havrla_pptt;
  int32_t diff = (int32_t)soc_raw - displayed_soc;
  int32_t abs_diff = (diff < 0) ? -diff : diff;

  if (abs_diff <= HAVRLA_SLOW_WINDOW_PPTT) {
    // Within ±5 % ignore movement against the current: SOC may not rise while discharging
    // (< -1 A) or fall while charging (> 1 A). Around zero current both directions are allowed.
    bool wrong_direction = (battery_current <= -HAVRLA_CURRENT_DEADBAND_DA && diff > 0) ||
                           (battery_current >= HAVRLA_CURRENT_DEADBAND_DA && diff < 0);

    if (wrong_direction || diff == 0) {
      // Do not build up time credit that would later make SOC jump
      soc_havrla_last_slow_update_ms = now_ms;
      soc_havrla_ewma = displayed_soc * HAVRLA_EWMA_DEN;
      return;
    }

    uint32_t elapsed_ms = now_ms - soc_havrla_last_slow_update_ms;
    int32_t max_step = (int32_t)(elapsed_ms / HAVRLA_SLOW_MS_PER_PPTT);
    if (max_step <= 0) {
      soc_havrla_ewma = displayed_soc * HAVRLA_EWMA_DEN;
      return;
    }

    int32_t step = diff;
    if (step > max_step) {
      step = max_step;
    } else if (step < -max_step) {
      step = -max_step;
    }

    displayed_soc += step;
    if (displayed_soc < 0) {
      displayed_soc = 0;
    } else if (displayed_soc > 10000) {
      displayed_soc = 10000;
    }
    soc_havrla_pptt = (uint16_t)displayed_soc;
    soc_havrla_ewma = displayed_soc * HAVRLA_EWMA_DEN;

    int32_t abs_step = (step < 0) ? -step : step;
    if (abs_step >= max_step) {
      soc_havrla_last_slow_update_ms += (uint32_t)abs_step * HAVRLA_SLOW_MS_PER_PPTT;
    } else {
      // Target reached before the full step was used; do not keep the remaining time
      soc_havrla_last_slow_update_ms = now_ms;
    }
    return;
  }

  if (soc_havrla_ewma < 0) {
    soc_havrla_ewma = (int32_t)soc_raw * HAVRLA_EWMA_DEN;
  } else {
    soc_havrla_ewma += (int32_t)soc_raw - soc_havrla_ewma / HAVRLA_EWMA_DEN;
  }
  int32_t filtered_soc = soc_havrla_ewma / HAVRLA_EWMA_DEN;
  if (filtered_soc < 0) {
    filtered_soc = 0;
  } else if (filtered_soc > 10000) {
    filtered_soc = 10000;
  }
  soc_havrla_pptt = (uint16_t)filtered_soc;
  soc_havrla_last_slow_update_ms = now_ms;
  DEBUG_PRINTF("[SOC_Havrla] UPDATE: raw=%u, final=%u pptt, battery_I=%d dA\n", soc_raw, soc_havrla_pptt,
               battery_current);
}

// SOC is kept internally in pptt, but reported in whole percent. The hysteresis stops it flipping at the
// edges: the next percent shows only once it is really reached, and the previous one is held on the way down.
uint16_t BmwI3Battery::update_soc_report_whole_percent(uint16_t source_soc_pptt) {
  if (source_soc_pptt > 10000U) {
    source_soc_pptt = 10000U;
  }
  if (!soc_report_initialized) {
    // Start conservatively at the lower whole percent (99.99 % -> 99 %)
    soc_report_pptt = (uint16_t)((source_soc_pptt / 100U) * 100U);
    soc_report_initialized = true;
    return soc_report_pptt;
  }
  uint16_t report_percent = (uint16_t)(soc_report_pptt / 100U);
  while (report_percent < 100U && source_soc_pptt >= (uint16_t)((report_percent + 1U) * 100U)) {
    report_percent++;  // e.g. 99 % -> 100 % only at 100.00 %
  }
  while (report_percent > 0U && source_soc_pptt <= (uint16_t)((report_percent - 1U) * 100U)) {
    report_percent--;  // e.g. 100 % -> 99 % only at 99.00 %
  }
  soc_report_pptt = (uint16_t)(report_percent * 100U);
  return soc_report_pptt;
}

// Extra charge/discharge limits. They only lower the BMS limits, never raise them. The cell voltage charge
// limit runs in every SOC_Havrla mode, so it also works when the BMS SOC drifts. The discharge and SOC based
// charge limits only apply while SOC_Havrla is active.
void BmwI3Battery::apply_havrla_power_limits() {
  const uint16_t* vtab;
  const uint16_t* stab;
  uint8_t tsize;
  const HavrlaCellLimitConfig* charge_config;
  const HavrlaCellLimitConfig* discharge_config;
  uint16_t max_cell_mV;

  if (detectedBattery == BATTERY_120AH) {
    vtab = bmwi3_voltage_table_120ah;
    stab = bmwi3_soc_table_120ah;
    tsize = BMWI3_TABLE_SIZE_120AH;
    charge_config = &HAVRLA_CELL_CHARGE_LIMIT_120AH;
    discharge_config = &HAVRLA_CELL_DISCHARGE_LIMIT_120AH;
    max_cell_mV = MAX_CELL_VOLTAGE_120AH;
  } else if (detectedBattery == BATTERY_94AH) {
    vtab = bmwi3_voltage_table_94ah;
    stab = bmwi3_soc_table_94ah;
    tsize = BMWI3_TABLE_SIZE_94AH;
    charge_config = &HAVRLA_CELL_CHARGE_LIMIT_94AH;
    discharge_config = &HAVRLA_CELL_DISCHARGE_LIMIT_94AH;
    max_cell_mV = MAX_CELL_VOLTAGE_94AH;
  } else {
    vtab = bmwi3_voltage_table_60ah;
    stab = bmwi3_soc_table_60ah;
    tsize = BMWI3_TABLE_SIZE_60AH;
    charge_config = &HAVRLA_CELL_CHARGE_LIMIT_60AH;
    discharge_config = &HAVRLA_CELL_DISCHARGE_LIMIT_60AH;
    max_cell_mV = MAX_CELL_VOLTAGE_60AH;
  }

  uint16_t cell_min_mV = datalayer_battery->status.cell_min_voltage_mV;
  uint16_t cell_max_mV = datalayer_battery->status.cell_max_voltage_mV;
  bool havrla_active = (user_selected_bmw_i3_soc_havrla != 0);

  // Near empty: limit from the lowest cell voltage
  if (havrla_active) {
    uint32_t discharge_limit_W = havrla_cell_discharge_limit_W(
        havrla_limit_cell_voltage_mV(cell_min_mV, cell_max_mV, battery_volts, NUMBER_OF_CELLS, false), battery_volts,
        vtab, stab, tsize, discharge_config, &havrla_cell_discharge_limit_filter_initialized,
        &havrla_cell_discharge_limit_filtered_current_dA, &havrla_cell_discharge_limit_last_update_ms);
    if (datalayer_battery->status.max_discharge_power_W > discharge_limit_W) {
      datalayer_battery->status.max_discharge_power_W = discharge_limit_W;
    }
  }

  // Near full: limit from the highest cell voltage. The ramp ends at the user set end-of-charge power
  // (default 400 W, about 1 A like the original ramp) and can be shifted up by the user set ramp shift
  // (default 0 mV). The end power is kept between 0.1 A and just below the ramp start current so the ramp
  // stays valid.
  HavrlaCellLimitConfig end_charge_config = *charge_config;
  if (battery_volts > 0) {
    uint32_t end_dA =
        ((uint32_t)user_selected_bmw_i3_end_charge_power_W * 100U + battery_volts / 2U) / battery_volts;  // W -> dA
    if (end_dA < 1U) {
      end_dA = 1U;
    }
    if (end_dA >= end_charge_config.current_start_dA) {
      end_dA = end_charge_config.current_start_dA - 1U;
    }
    end_charge_config.current_end_dA = (uint16_t)end_dA;
  }
  // The user set ramp shift moves the ramp up, but never past MAX_CELL_VOLTAGE - 10 mV at its end
  uint16_t ramp_end_mV = interpolate_voltage_from_soc_pptt(end_charge_config.soc_end_pptt, vtab, stab, tsize);
  uint16_t highest_ramp_end_mV = max_cell_mV - 10U;
  uint16_t ramp_shift_mV = 0;
  if (ramp_end_mV < highest_ramp_end_mV) {
    ramp_shift_mV = highest_ramp_end_mV - ramp_end_mV;
  }
  if (ramp_shift_mV > user_selected_bmw_i3_charge_ramp_shift_mV) {
    ramp_shift_mV = user_selected_bmw_i3_charge_ramp_shift_mV;
  }
  // The ramp starts at the user set max charge current (when higher than the built-in start current), with the
  // same slope, so the limit falls smoothly instead of jumping down when the ramp starts
  uint32_t charge_limit_W = havrla_cell_charge_limit_W(
      havrla_limit_cell_voltage_mV(cell_min_mV, cell_max_mV, battery_volts, NUMBER_OF_CELLS, true), battery_volts, vtab,
      stab, tsize, &end_charge_config, ramp_shift_mV, datalayer.battery_settings.max_user_set_charge_dA,
      &havrla_cell_charge_limit_filter_initialized, &havrla_cell_charge_limit_filtered_current_dA,
      &havrla_cell_charge_limit_last_update_ms);
  if (datalayer_battery->status.max_charge_power_W > charge_limit_W) {
    datalayer_battery->status.max_charge_power_W = charge_limit_W;
  }

  // Near full: SOC_Havrla based limit
  if (havrla_active) {
    uint32_t soc_charge_limit_W = havrla_soc_charge_power_limit_W(soc_havrla_pptt, battery_volts);
    if (datalayer_battery->status.max_charge_power_W > soc_charge_limit_W) {
      datalayer_battery->status.max_charge_power_W = soc_charge_limit_W;
    }
  }
}
#endif  // SMALL_FLASH_DEVICE

void BmwI3Battery::update_values() {  //This function maps all the values fetched via CAN to the battery datalayer
  if (contactor_recovery_force_wakeup_low) {
    digitalWrite(wakeup_pin, LOW);  // Contactor watchdog recovery: pulse wakeup low to reset precharge latch
  } else if (datalayer.system.info.equipment_stop_active == true || UserRequestBalancing == STARTING ||
             UserRequestBalancing == EXECUTING) {
    digitalWrite(wakeup_pin, LOW);         // Turn off wakeup pin
  } else if (millis64() > INTERVAL_1_S) {  // millis64: plain millis() wraps after 49.7 days
    digitalWrite(wakeup_pin, HIGH);        // Wake up the battery
  }

  // When balancing mode has stopped CAN, keep the alive counter refreshed
  // so the safety check (EVENT_CAN_BATTERY_MISSING) does not trigger
  if (UserRequestBalancing == EXECUTING) {
    datalayer_battery->status.CAN_battery_still_alive = CAN_STILL_ALIVE;
    datalayer.system.status.system_status = STANDBY;
    // During balancing sleep, report contactors as open so an old engaged state is not latched.
    datalayer.system.status.contactors_engaged = 0;
    if (!contactor_control_enabled) {
      datalayer.system.status.dc_bus_live = false;
    }
  }

  // Map internal balancing state to datalayer balancing_status
  if (UserRequestBalancing == NONE) {
    datalayer_battery->status.balancing_status = BALANCING_STATUS_READY;
  } else {
    datalayer_battery->status.balancing_status = BALANCING_STATUS_ACTIVE;
  }

  if (!battery_awake) {
    return;
  }

#ifndef SMALL_FLASH_DEVICE
  calculate_soc_havrla();

  if (user_selected_bmw_i3_soc_havrla == 2) {
    // Enable: always use Havrla voltage-based SOC, reported in whole percent
    datalayer_battery->status.real_soc = update_soc_report_whole_percent(soc_havrla_pptt);
  } else if (user_selected_bmw_i3_soc_havrla == 1) {
    // Auto: use Havrla if it differs from BMS SOC by more than 5% (500 pptt), reported in whole percent
    uint16_t bms_soc = battery_display_SOC * 50;
    int32_t diff = (int32_t)soc_havrla_pptt - (int32_t)bms_soc;
    if (diff < 0)
      diff = -diff;
    datalayer_battery->status.real_soc = update_soc_report_whole_percent((diff > 500) ? soc_havrla_pptt : bms_soc);
  } else {
    // Disable: use BMS SOC
    datalayer_battery->status.real_soc = (battery_display_SOC * 50);
  }
#else
  datalayer_battery->status.real_soc = (battery_display_SOC * 50);
#endif  // SMALL_FLASH_DEVICE

  datalayer_battery->status.voltage_dV = battery_volts;  //Unit V+1 (5000 = 500.0V)

  datalayer_battery->status.current_dA = battery_current;

  datalayer_battery->info.total_capacity_Wh = battery_energy_content_maximum_Wh;

  datalayer_battery->status.remaining_capacity_Wh = battery_predicted_energy_charge_condition;

  datalayer_battery->status.soh_pptt = battery_soh * 100;

  if (UserRequestBalancing == NONE) {
    datalayer_battery->status.max_discharge_power_W = battery_BEV_available_power_longterm_discharge;

    datalayer_battery->status.max_charge_power_W = battery_BEV_available_power_longterm_charge;

#ifndef SMALL_FLASH_DEVICE
    apply_havrla_power_limits();
#endif  // SMALL_FLASH_DEVICE
  } else {
    datalayer_battery->status.max_discharge_power_W = 0;

    datalayer_battery->status.max_charge_power_W = 0;
  }
#ifndef SMALL_FLASH_DEVICE
  if (soc_calibration_running()) {  // no current while the contactors open for the SOC calibration
    datalayer_battery->status.max_discharge_power_W = 0;
    datalayer_battery->status.max_charge_power_W = 0;
  }
#endif                                                                          // SMALL_FLASH_DEVICE
  datalayer_battery->status.temperature_min_dC = battery_temperature_min * 10;  // Add a decimal

  datalayer_battery->status.temperature_max_dC = battery_temperature_max * 10;  // Add a decimal

  if (battery_info_available) {
    // Start checking safeties. First up, cellvoltages!
    if (detectedBattery == BATTERY_60AH) {
      datalayer_battery->info.max_design_voltage_dV = MAX_PACK_VOLTAGE_60AH;
      datalayer_battery->info.min_design_voltage_dV = MIN_PACK_VOLTAGE_60AH;
      datalayer_battery->info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_60AH;
      datalayer_battery->info.min_cell_voltage_mV = MIN_CELL_VOLTAGE_60AH;
    } else if (detectedBattery == BATTERY_94AH) {
      datalayer_battery->info.max_design_voltage_dV = MAX_PACK_VOLTAGE_94AH;
      datalayer_battery->info.min_design_voltage_dV = MIN_PACK_VOLTAGE_94AH;
      datalayer_battery->info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_94AH;
      datalayer_battery->info.min_cell_voltage_mV = MIN_CELL_VOLTAGE_94AH;
    } else {  // BATTERY_120AH
      datalayer_battery->info.max_design_voltage_dV = MAX_PACK_VOLTAGE_120AH;
      datalayer_battery->info.min_design_voltage_dV = MIN_PACK_VOLTAGE_120AH;
      datalayer_battery->info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_120AH;
      datalayer_battery->info.min_cell_voltage_mV = MIN_CELL_VOLTAGE_120AH;
    }
  }

  // Perform other safety checks
  if (battery_status_error_locking == 2) {  // HVIL seated?
    set_event(EVENT_HVIL_FAILURE, 0, battery_index);
  } else {
    clear_event(EVENT_HVIL_FAILURE, battery_index);
  }
  if (battery_status_error_disconnecting_switch > 0) {  // Check if contactors are sticking / welded
    set_event(EVENT_CONTACTOR_WELDED, 0, battery_index);
  } else {
    clear_event(EVENT_CONTACTOR_WELDED, battery_index);
  }

  // Map BMW I3 DC switch status to system datalayer
  // battery_status_disconnecting_switch: 0=open, 1=precharge ongoing, 2=contactors engaged, 3=invalid
  switch (battery_status_disconnecting_switch) {
    case 0:  // Contactors open
      datalayer.system.status.contactors_engaged = 0;
      break;
    case 1:  // Precharge ongoing
      datalayer.system.status.contactors_engaged = 3;
      break;
    case 2:  // Contactors engaged
      datalayer.system.status.contactors_engaged = 1;
      break;
    default:  // Invalid signal - treat as open
      datalayer.system.status.contactors_engaged = 0;
      break;
  }
  // I3 drives its own DC switch, so DC is live once its contactors report engaged.
  // Guarded so the GPIO contactor state machine stays authoritative when enabled.
  if (!contactor_control_enabled) {
    datalayer.system.status.dc_bus_live = (datalayer.system.status.contactors_engaged == 1);
  }
}

void BmwI3Battery::handle_incoming_can_frame(CAN_frame rx_frame) {
  switch (rx_frame.ID) {
    case 0x112:  //BMS [10ms] Status Of High-Voltage Battery - 2
      // Set to true unless balancing is going on and battery is supposed to go to sleep
      battery_awake = UserRequestBalancing != EXECUTING;
      datalayer_battery->status.CAN_battery_still_alive =
          CAN_STILL_ALIVE;  //This message is only sent if 30C (Wakeup pin on battery) is energized with 12V
      battery_current = (rx_frame.data.u8[1] << 8 | rx_frame.data.u8[0]) - 8192;  //deciAmps (-819.2 to 819.0A)
      temp_voltage = (rx_frame.data.u8[3] << 8 | rx_frame.data.u8[2]);            //500.0 V
      if (temp_voltage < 10000) {  //Some SMEs have been observed to send 0xFFFF when booting, so ignore those readings
        battery_volts = temp_voltage;
        datalayer_battery->status.voltage_dV =
            battery_volts;  // Update the datalayer as soon as possible with this info
      }
      battery_HVBatt_SOC = ((rx_frame.data.u8[5] & 0x0F) << 8 | rx_frame.data.u8[4]);
      battery_request_open_contactors = (rx_frame.data.u8[5] & 0xC0) >> 6;
      battery_request_open_contactors_instantly = (rx_frame.data.u8[6] & 0x03);
      battery_request_open_contactors_fast = (rx_frame.data.u8[6] & 0x0C) >> 2;
      battery_charging_condition_delta = (rx_frame.data.u8[6] & 0xF0) >> 4;
      battery_DC_link_voltage = rx_frame.data.u8[7];
      break;
    case 0x1FA:  //BMS [1000ms] Status Of High-Voltage Battery - 1
      battery_status_error_isolation_external_Bordnetz = (rx_frame.data.u8[0] & 0x03);
      battery_status_error_isolation_internal_Bordnetz = (rx_frame.data.u8[0] & 0x0C) >> 2;
      battery_request_cooling = (rx_frame.data.u8[0] & 0x30) >> 4;
      battery_status_valve_cooling = (rx_frame.data.u8[0] & 0xC0) >> 6;
      battery_status_error_locking = (rx_frame.data.u8[1] & 0x03);
      battery_status_precharge_locked = (rx_frame.data.u8[1] & 0x0C) >> 2;
      battery_status_disconnecting_switch = (rx_frame.data.u8[1] & 0x30) >> 4;
      battery_status_emergency_mode = (rx_frame.data.u8[1] & 0xC0) >> 6;
      battery_request_service = (rx_frame.data.u8[2] & 0x03);
      battery_error_emergency_mode = (rx_frame.data.u8[2] & 0x0C) >> 2;
      battery_status_error_disconnecting_switch = (rx_frame.data.u8[2] & 0x30) >> 4;
      battery_status_warning_isolation = (rx_frame.data.u8[2] & 0xC0) >> 6;
      battery_status_cold_shutoff_valve = (rx_frame.data.u8[3] & 0x0F);
      battery_temperature_HV = (rx_frame.data.u8[4] - 50);
      battery_temperature_heat_exchanger = (rx_frame.data.u8[5] - 50);
      if (rx_frame.data.u8[6] != 0xFF) {  //Unavailable value during boot on some packs
        battery_temperature_min = (rx_frame.data.u8[6] - 50);
      }
      if (rx_frame.data.u8[7] != 0xFF) {  //Unavailable value during boot on some packs
        battery_temperature_max = (rx_frame.data.u8[7] - 50);
      }
      break;
    case 0x239:                                                                                      //BMS [200ms]
      battery_predicted_energy_charge_condition = (rx_frame.data.u8[2] << 8 | rx_frame.data.u8[1]);  //Wh
      battery_predicted_energy_charging_target = ((rx_frame.data.u8[4] << 8 | rx_frame.data.u8[3]) * 0.02);  //kWh
      break;
    case 0x2BD:  //BMS [100ms] Status diagnosis high voltage - 1
      // Set to true unless balancing is going on and battery is supposed to go to sleep
      battery_awake = UserRequestBalancing != EXECUTING;
      if (!skipCRCCheck) {
        if (calculateCRC(rx_frame, rx_frame.DLC, 0x15) != rx_frame.data.u8[0]) {
          // If calculated CRC does not match transmitted CRC, increase CANerror counter
          datalayer_battery->status.CAN_error_counter++;

          // If the CRC check has never passed before, set the flag to skip future checks. Some SMEs have differing CRC checks.
          if (!CRCCheckPassedPreviously) {
            skipCRCCheck = true;
          }
          break;
        } else {
          // If CRC check passes, update the flag
          CRCCheckPassedPreviously = true;
        }
      }

      // Process the data since CRC check is either passed or skipped
      battery_status_diagnostics_HV = (rx_frame.data.u8[2] & 0x0F);
      break;
    case 0x2F5:  //BMS [100ms] High-Voltage Battery Charge/Discharge Limitations
      battery_max_charge_voltage = (rx_frame.data.u8[1] << 8 | rx_frame.data.u8[0]);
      battery_max_charge_amperage = (((rx_frame.data.u8[3] << 8) | rx_frame.data.u8[2]) - 819.2);
      battery_min_discharge_voltage = (rx_frame.data.u8[5] << 8 | rx_frame.data.u8[4]);
      battery_max_discharge_amperage = (((rx_frame.data.u8[7] << 8) | rx_frame.data.u8[6]) - 819.2);
      break;
    case 0x2FF:  //BMS [100ms] Status Heating High-Voltage Battery
      // Set to true unless balancing is going on and battery is supposed to go to sleep
      battery_awake = UserRequestBalancing != EXECUTING;
      battery_actual_value_power_heating = (rx_frame.data.u8[1] << 4 | rx_frame.data.u8[0] >> 4);
      break;
    case 0x363:  //BMS [1s] Identification High-Voltage Battery
      battery_serial_number =
          (rx_frame.data.u8[3] << 24 | rx_frame.data.u8[2] << 16 | rx_frame.data.u8[1] << 8 | rx_frame.data.u8[0]);
      break;
    case 0x3C2:  //BMS (94AH exclusive) - Status diagnostics OBD 2 powertrain
      battery_status_diagnosis_powertrain_maximum_multiplexer =
          ((rx_frame.data.u8[1] & 0x03) << 4 | rx_frame.data.u8[0] >> 4);
      battery_status_diagnosis_powertrain_immediate_multiplexer = (rx_frame.data.u8[0] & 0xFC) >> 2;
      break;
    case 0x3EB:  //BMS [1s] Status of charging high-voltage storage - 3
      battery_available_power_shortterm_charge = (rx_frame.data.u8[1] << 8 | rx_frame.data.u8[0]) * 3;
      battery_available_power_shortterm_discharge = (rx_frame.data.u8[3] << 8 | rx_frame.data.u8[2]) * 3;
      battery_available_power_longterm_charge = (rx_frame.data.u8[5] << 8 | rx_frame.data.u8[4]) * 3;
      battery_available_power_longterm_discharge = (rx_frame.data.u8[7] << 8 | rx_frame.data.u8[6]) * 3;
      break;
    case 0x40D:  //BMS [1s] Charging status of high-voltage storage - 1
      battery_BEV_available_power_shortterm_charge = (rx_frame.data.u8[1] << 8 | rx_frame.data.u8[0]) * 3;
      battery_BEV_available_power_shortterm_discharge = (rx_frame.data.u8[3] << 8 | rx_frame.data.u8[2]) * 3;
      battery_BEV_available_power_longterm_charge = (rx_frame.data.u8[5] << 8 | rx_frame.data.u8[4]) * 3;
      battery_BEV_available_power_longterm_discharge = (rx_frame.data.u8[7] << 8 | rx_frame.data.u8[6]) * 3;
      break;
    case 0x41C:  //BMS [1s] Operating Mode Status Of Hybrid - 2
      battery_status_cooling_HV = (rx_frame.data.u8[1] & 0x03);
      break;
    case 0x430:  //BMS [1s] - Charging status of high-voltage battery - 2
      battery_prediction_voltage_shortterm_charge = (rx_frame.data.u8[1] << 8 | rx_frame.data.u8[0]);
      battery_prediction_voltage_shortterm_discharge = (rx_frame.data.u8[3] << 8 | rx_frame.data.u8[2]);
      battery_prediction_voltage_longterm_charge = (rx_frame.data.u8[5] << 8 | rx_frame.data.u8[4]);
      battery_prediction_voltage_longterm_discharge = (rx_frame.data.u8[7] << 8 | rx_frame.data.u8[6]);
      break;
    case 0x431:  //BMS [200ms] Data High-Voltage Battery Unit
      battery_status_service_disconnection_plug = (rx_frame.data.u8[0] & 0x0F);
      battery_status_measurement_isolation = (rx_frame.data.u8[0] & 0x0C) >> 2;
      battery_request_abort_charging = (rx_frame.data.u8[0] & 0x30) >> 4;
      battery_prediction_duration_charging_minutes = (rx_frame.data.u8[3] << 8 | rx_frame.data.u8[2]);
      battery_prediction_time_end_of_charging_minutes = rx_frame.data.u8[4];
      battery_energy_content_maximum_Wh = (((rx_frame.data.u8[6] & 0x0F) << 8) | rx_frame.data.u8[5]) * 20;
      if (battery_energy_content_maximum_Wh > 33000) {
        detectedBattery = BATTERY_120AH;
      } else if (battery_energy_content_maximum_Wh > 22050) {
        detectedBattery = BATTERY_94AH;
      } else {
        detectedBattery = BATTERY_60AH;
      }
      break;
    case 0x432:  //BMS [200ms] SOC% info
      battery_request_operating_mode = (rx_frame.data.u8[0] & 0x03);
      battery_target_voltage_in_CV_mode = ((rx_frame.data.u8[1] << 4 | rx_frame.data.u8[0] >> 4)) / 10;
      battery_request_charging_condition_minimum = (rx_frame.data.u8[2] / 2);
      battery_request_charging_condition_maximum = (rx_frame.data.u8[3] / 2);
      battery_display_SOC = rx_frame.data.u8[4];
      break;
    case 0x507:  //BMS [640ms] Network Management - 2 - This message is sent on the bus for sleep coordination purposes
      break;
    case 0x587:  //BMS [5s] Services
      battery_ID2 = rx_frame.data.u8[0];
      break;
    case 0x607:  //BMS - responses to message requests on 0x615
#ifndef SMALL_FLASH_DEVICE
      if (cmdState == READ_DTC_WAIT) {
        if (collect_uds_answer(rx_frame)) {
          handle_dtc_answer();
        }
        break;
      }
      if (cmdState == CONTACTOR_RELEASE) {
        if (collect_uds_answer(rx_frame)) {
          handle_contactor_release_answer();
        }
        break;
      }
      if (cmdState == SYM_INFO) {
        if (collect_uds_answer(rx_frame)) {
          handle_sym_response();
        }
        break;
      }
      if (cmdState == SOC_CAL) {
        if (collect_uds_answer(rx_frame)) {
          handle_soc_cal_answer();
        }
        break;
      }
#endif
      if ((cmdState == CELL_VOLTAGE_CELLNO || cmdState == CELL_VOLTAGE_CELLNO_LAST) && (rx_frame.data.u8[0] == 0xF4)) {
        if (rx_frame.DLC == 6) {
          transmit_can_frame(&BMW_6F4_CELL_CONTINUE);  // tell battery to send the cellvoltage
        }
        if (rx_frame.DLC == 8) {  // We have the full value, map it
          datalayer_battery->status.cell_voltages_mV[current_cell_polled - 1] =
              (rx_frame.data.u8[6] << 8 | rx_frame.data.u8[7]);
        }
      }

      if (rx_frame.DLC > 6 && next_data == 0 && rx_frame.data.u8[0] == 0xf1) {
        uint8_t count = 6;
        while (count < rx_frame.DLC && next_data < 49) {
          message_data[next_data++] = rx_frame.data.u8[count++];
        }
        transmit_can_frame(&BMW_6F1_CONTINUE);  // tell battery to send additional messages

      } else if (rx_frame.DLC > 3 && next_data > 0 && rx_frame.data.u8[0] == 0xf1 &&
                 ((rx_frame.data.u8[1] & 0xF0) == 0x20)) {
        uint8_t count = 2;
        while (count < rx_frame.DLC && next_data < 49) {
          message_data[next_data++] = rx_frame.data.u8[count++];
        }

        switch (cmdState) {
          case CELL_VOLTAGE_MINMAX:
          case CELL_VOLTAGE_MINMAX2:
            if (next_data >= 4) {
              cellvoltage_temp_mV = (message_data[0] << 8 | message_data[1]);
              if (cellvoltage_temp_mV < 4500) {  // Prevents garbage data from being read on bootup
                datalayer_battery->status.cell_min_voltage_mV = cellvoltage_temp_mV;
              }
              cellvoltage_temp_mV = (message_data[2] << 8 | message_data[3]);
              if (cellvoltage_temp_mV < 4500) {  // Prevents garbage data from being read on bootup
                datalayer_battery->status.cell_max_voltage_mV = cellvoltage_temp_mV;
              }
#ifndef SMALL_FLASH_DEVICE
              const uint16_t answer_min = (message_data[0] << 8 | message_data[1]);
              const uint16_t answer_max = (message_data[2] << 8 | message_data[3]);
              if (balancing_session == SESSION_ENDED && session_start_delta_mV >= 0 && session_end_delta_mV < 0 &&
                  answer_min > 0 && answer_max >= answer_min && answer_max < 4500) {
                session_end_delta_mV = answer_max - answer_min;  // first fresh min/max after Stop Balancing
              }
#endif
            }
            break;
          case SOH:
            if (next_data >= 4) {
              battery_soh = message_data[3];
              battery_info_available = true;
            }
            break;
          case SOC:
            if (next_data >= 6) {
              battery_soc = (message_data[0] << 8 | message_data[1]);
              battery_soc_hvmax = (message_data[2] << 8 | message_data[3]);
              battery_soc_hvmin = (message_data[4] << 8 | message_data[5]);
            }
            break;
          default:
            break;
        }
      }
      break;
    default:
      break;
  }
}

const char* BmwI3Battery::get_contactor_watchdog_string() {
  if (cw_state == CW_RECOVERY_OPEN_LOW) {
    return "Recovering";
  }
  if (cw_recovery_attempts >= MAX_CONTACTOR_RECOVERY_ATTEMPTS) {
    return "Failed (gave up)";
  }
  return "Monitoring";
}

// Watchdog: if a contactor close is being commanded but the battery never reports "engaged"
// within CONTACTOR_ENGAGE_TIMEOUT_MS (typically because it latched "Error precharge blocked"),
// pulse the wakeup pin low while sending an open command on CAN, then wakeup high and resume
// the close command. This power-cycle resets the battery's precharge error latch.
void BmwI3Battery::monitor_contactor_engagement(unsigned long currentMillis) {
  // Contactors are intentionally open during balancing and SOC calibration - disarm the watchdog.
  bool intentionally_open = UserRequestBalancing != NONE;
#ifndef SMALL_FLASH_DEVICE
  intentionally_open = intentionally_open || soc_cal_holds_contactors_open();
#endif
  if (intentionally_open) {
    cw_state = CW_MONITOR;
    cw_close_request_start = 0;
    cw_recovery_attempts = 0;
    cw_gave_up_event_sent = false;
    contactor_recovery_force_open = false;
    contactor_recovery_force_wakeup_low = false;
    return;
  }

  // inverter_wants_close is the inverter's actual close request - use it to detect a genuine
  // withdraw (re-arm condition). emitting_close keys off the actually last-sent BMW_10B nibble:
  // startup, FAULT, master-not-ready and our own recovery pulse all force 0x00, so the 5s timer
  // only runs while we are truly commanding close. The two are kept separate so the transient
  // forced-open during/after a recovery pulse does not reset the attempt counter.
  bool inverter_wants_close = datalayer.system.status.inverter_allows_contactor_closing;
  bool emitting_close = (BMW_10B.data.u8[1] & 0xF0) == 0x10;
  bool engaged = (battery_status_disconnecting_switch == 2);

  // Success: contactor engaged - clear everything and re-arm.
  if (engaged) {
    cw_state = CW_MONITOR;
    cw_close_request_start = 0;
    cw_recovery_attempts = 0;
    cw_gave_up_event_sent = false;
    contactor_recovery_force_open = false;
    contactor_recovery_force_wakeup_low = false;
    return;
  }

  switch (cw_state) {
    case CW_MONITOR:
      contactor_recovery_force_open = false;
      contactor_recovery_force_wakeup_low = false;
      if (!inverter_wants_close) {
        // Inverter withdrew the close request - re-arm for next time.
        cw_close_request_start = 0;
        cw_recovery_attempts = 0;
        cw_gave_up_event_sent = false;
        break;
      }
      if (!emitting_close) {
        // Inverter still wants close but we are temporarily holding open (startup / FAULT /
        // master-not-ready / just after a recovery pulse). Pause the timer but keep attempts.
        cw_close_request_start = 0;
        break;
      }
      if (cw_recovery_attempts >= MAX_CONTACTOR_RECOVERY_ATTEMPTS) {
        if (!cw_gave_up_event_sent) {
          // All recovery attempts exhausted and the battery still won't report engaged.
          set_event(EVENT_CONTACTOR_WATCHDOG_FAILED, cw_recovery_attempts, battery_index);
          cw_gave_up_event_sent = true;
        }
        break;  // Gave up; wait for the inverter to withdraw the request (or engage) to re-arm.
      }
      if (cw_close_request_start == 0) {
        cw_close_request_start = currentMillis ? currentMillis : 1;
      } else if (currentMillis - cw_close_request_start >= CONTACTOR_ENGAGE_TIMEOUT_MS) {
        // Timed out waiting for engage - start the recovery pulse.
        set_event(EVENT_CONTACTOR_WATCHDOG_ACTIVE, cw_recovery_attempts, battery_index);
        cw_recovery_attempts++;
        cw_state = CW_RECOVERY_OPEN_LOW;
        cw_recovery_phase_start = currentMillis;
        contactor_recovery_force_open = true;
        contactor_recovery_force_wakeup_low = true;
        digitalWrite(wakeup_pin, LOW);  // Immediate, don't wait for next update_values()
      }
      break;

    case CW_RECOVERY_OPEN_LOW:
      contactor_recovery_force_open = true;
      contactor_recovery_force_wakeup_low = true;
      digitalWrite(wakeup_pin, LOW);
      if (currentMillis - cw_recovery_phase_start >= RECOVERY_WAKEUP_LOW_MS) {
        // Pulse done: wake the battery back up and let the close command resume.
        contactor_recovery_force_open = false;
        contactor_recovery_force_wakeup_low = false;
        digitalWrite(wakeup_pin, HIGH);
        cw_close_request_start = 0;  // Restart the 5s monitor for the fresh close attempt
        cw_state = CW_MONITOR;
      }
      break;
  }
}

void BmwI3Battery::transmit_can(unsigned long currentMillis) {

  // Handle balancing mode request - simulates real car shutdown sequence from discharge log
  // (timed from balancing start = 0x3E9 byte2 -> 0x41, the charge-finished signal):
  // t=0s:   0x12F byte3 begins sequence DD->6D->5D->5C->4C->3C->2C->1C->1A (~5s)
  // t=54s:  0x10B contactor opens (byte1 high nibble 1->0)
  // t=96s:  All CAN communication stops (battery goes to sleep)
  if (UserRequestBalancing != NONE && !balancing_mode_active) {
    balancing_mode_active = true;
    balancing_start_time = currentMillis;
    can_communication_stopped = false;
    cmdState = OFF;
  } else if (UserRequestBalancing == NONE && balancing_mode_active) {
    // Resume: already handled in end_balancing(), just ensure flags are consistent
    balancing_mode_active = false;
    can_communication_stopped = false;
  }

  // Run balancing shutdown sequence (0x12F byte3 transition)
  if (balancing_mode_active && !can_communication_stopped) {
    unsigned long elapsed_time = currentMillis - balancing_start_time;

    // Update 0x12F byte3 based on elapsed time
    BMW_12F.data.u8[3] = BMW_12F_BYTE3_ACTIVE;  // Start value (DD)
    for (int i = BALANCING_12F_STEPS - 1; i >= 0; i--) {
      if (elapsed_time >= balancing_12F_times[i]) {
        BMW_12F.data.u8[3] = balancing_12F_values[i];
        break;
      }
    }

    // Transition states based on elapsed time
    if (UserRequestBalancing == REQUESTED && elapsed_time >= 20000) {
      UserRequestBalancing = STARTING;
    }
    if (UserRequestBalancing == STARTING && elapsed_time >= INTERVAL_30_S) {
      UserRequestBalancing = EXECUTING;
      set_event(EVENT_BALANCING_START, 0, battery_index);
    }

    // Stop all CAN communication after ~96s (battery sleeps), ~42s after contactors open
    if (elapsed_time >= BALANCING_CAN_STOP_DELAY_MS) {
      can_communication_stopped = true;
      battery_awake = false;  // Battery is sleeping, must re-detect on wakeup via 0x112
    }
  }

  // Don't send any CAN when communication is stopped (battery sleeping)
  if (can_communication_stopped) {
    return;
  }

  // Keep transmitting during the whole balancing shutdown sequence even after
  // battery_awake flips false at EXECUTING - the real car keeps sending 0x10B
  // (with contactors open) and all keepalive frames until CAN stops at ~96s.
  if (battery_awake || balancing_mode_active) {
    // Watchdog: recover the battery if it refuses to engage the contactor (e.g. precharge error)
    monitor_contactor_engagement(currentMillis);

#ifndef SMALL_FLASH_DEVICE
    // Capture 50ms voltage/current snapshots (used for resistance estimation)
    if (currentMillis - previousMillis50 >= INTERVAL_50_MS) {
      previousMillis50 = currentMillis;
      last_current_dA_50ms = battery_current;
      last_volts_dV_50ms = battery_volts;
    }
#endif  // SMALL_FLASH_DEVICE

    // Send 20ms message
    if (currentMillis - previousMillis20 >= INTERVAL_20_MS) {
      previousMillis20 = currentMillis;

      // Contactor control: open ~54 seconds after balancing start (charge-finished signal)
      // Until then, contactors stay closed (matches real car discharge log)
      bool contactors_should_open =
          balancing_mode_active && (currentMillis - balancing_start_time >= BALANCING_CONTACTOR_DELAY_MS);

      if (contactors_should_open) {
        BMW_10B.data.u8[1] = 0x00;  // Open contactors - balancing shutdown sequence
      } else if (contactor_recovery_force_open) {
        BMW_10B.data.u8[1] = 0x00;  // Open contactors - watchdog recovery pulse (precharge reset)
#ifndef SMALL_FLASH_DEVICE
      } else if (soc_cal_holds_contactors_open()) {
        BMW_10B.data.u8[1] = 0x00;  // Open contactors - SOC calibration
#endif
      } else if (datalayer.system.status.system_status == FAULT) {
        BMW_10B.data.u8[1] = 0x00;  // Keep contactors open - fault condition
      } else if (startup_counter_contactor < 160) {
        startup_counter_contactor++;
        BMW_10B.data.u8[1] = 0x00;  // Keep contactors open during startup
      } else if (contactor_closing_allowed && !(*contactor_closing_allowed)) {
        BMW_10B.data.u8[1] = 0x00;  // Keep contactors open - master (primary battery) not ready
      } else if (datalayer.system.status.inverter_allows_contactor_closing) {
        BMW_10B.data.u8[1] = 0x10;  // Close contactors
      } else {
        BMW_10B.data.u8[1] = 0x00;  // Keep contactors open
      }

      BMW_10B.data.u8[1] = ((BMW_10B.data.u8[1] & 0xF0) + alive_counter_20ms);
      BMW_10B.data.u8[0] = calculateCRC(BMW_10B, 3, 0x3F);

      alive_counter_20ms = increment_alive_counter(alive_counter_20ms);

      BMW_13E_counter++;
      BMW_13E.data.u8[4] = BMW_13E_counter;

      if (allows_contactor_closing) {
        *allows_contactor_closing = !contactors_should_open;
      }
      transmit_can_frame(&BMW_10B);  // Always send 10B - content (0x00/0x10) controlled by logic above

      // Send 100ms CAN Message
    } else if (currentMillis - previousMillis100 >= INTERVAL_100_MS) {
      previousMillis100 = currentMillis;

      // Always operate the BMW i3 in Charge/Calibration mode (0x35).
      BMW_12F.data.u8[5] = 0x35;  // Charge/Calibration mode

      BMW_12F.data.u8[1] = ((BMW_12F.data.u8[1] & 0xF0) + alive_counter_100ms);
      BMW_12F.data.u8[0] = calculateCRC(BMW_12F, 8, 0x60);

      alive_counter_100ms = increment_alive_counter(alive_counter_100ms);

      transmit_can_frame(&BMW_108);  // Actual Charging Electronics Data
      transmit_can_frame(&BMW_12F);

#ifndef SMALL_FLASH_DEVICE
      // Internal resistance estimation (ΔV/ΔI EWMA)
      if (battery_awake && battery_info_available && battery_volts >= 2500 && battery_volts <= 4200) {
        int32_t dI = (int32_t)last_current_dA_50ms - (int32_t)prev_I_100ms_dA;

        if (rstep_cooldown_ticks > 0) {
          rstep_cooldown_ticks--;
        } else if (!rstep_armed) {
          // Detect load step: current changed by at least RSTEP_MIN_DELTA_I_DA
          if (dI > RSTEP_MIN_DELTA_I_DA || dI < -RSTEP_MIN_DELTA_I_DA) {
            DEBUG_PRINTF("[Resistance] LOAD STEP DETECTED: dI=%ld dA, V_before=%u dV, I_before=%d dA\n", dI,
                         prev_V_100ms_dV, prev_I_100ms_dA);
            rstep_I_before_dA = prev_I_100ms_dA;
            rstep_V_before_dV = prev_V_100ms_dV;
            rstep_post_delay_ticks = RSTEP_POST_DELAY_TICKS;
            rstep_armed = 1;
          }
        } else {
          // Armed: waiting for voltage to settle after step
          if (rstep_post_delay_ticks > 0) {
            rstep_post_delay_ticks--;
          } else {
            int32_t step_dI = (int32_t)last_current_dA_50ms - (int32_t)rstep_I_before_dA;
            int32_t step_dV = (int32_t)last_volts_dV_50ms - (int32_t)rstep_V_before_dV;
            if (step_dI != 0 && step_dV != 0) {
              // R = |ΔV| / |ΔI|; voltage in dV, current in dA. 1 Ω = 100000 µV/dA.
              int32_t abs_dI = (step_dI < 0) ? -step_dI : step_dI;
              int32_t abs_dV = (step_dV < 0) ? -step_dV : step_dV;
              int32_t r_sample = (int32_t)((100000LL * (int64_t)abs_dV) / (int64_t)abs_dI);  // µV/dA
              // Sanity check: drop out-of-range samples
              if (r_sample >= R_MIN_UV_PER_DA && r_sample <= R_MAX_UV_PER_DA) {
                if (!r_est_inited) {
                  // Seed the EWMA from the default resistance, not from the first sample
                  r_est_ewma_uV_per_dA = (int32_t)pack_resistance_uV_per_dA * R_EWMA_DEN;
                  r_est_inited = 1;
                  DEBUG_PRINTF("[Resistance] INIT EWMA: r_sample=%ld uV/dA (%.1f mΩ)\n", r_sample, r_sample / 100.0f);
                }
                // EWMA with accumulator scaled by R_EWMA_DEN; even the first sample only nudges it
                r_est_ewma_uV_per_dA += r_sample - (r_est_ewma_uV_per_dA / R_EWMA_DEN);
                pack_resistance_uV_per_dA = (uint32_t)(r_est_ewma_uV_per_dA / R_EWMA_DEN);
                DEBUG_PRINTF("[Resistance] UPDATE EWMA: new_sample=%.1f, ewma=%.1f mΩ\n", r_sample / 100.0f,
                             pack_resistance_uV_per_dA / 100.0f);
              } else {
                DEBUG_PRINTF("[Resistance] SAMPLE OUT OF RANGE: r_sample=%ld uV/dA (min=%ld, max=%ld)\n", r_sample,
                             R_MIN_UV_PER_DA, R_MAX_UV_PER_DA);
              }
            }
            rstep_armed = 0;
            rstep_cooldown_ticks = RSTEP_COOLDOWN_TICKS;
          }
        }
        prev_I_100ms_dA = last_current_dA_50ms;
        prev_V_100ms_dV = last_volts_dV_50ms;
      }
#endif  // SMALL_FLASH_DEVICE

      // Send 200ms CAN Message
    } else if (currentMillis - previousMillis200 >= INTERVAL_200_MS) {
      previousMillis200 = currentMillis;

      BMW_19B.data.u8[1] = ((BMW_19B.data.u8[1] & 0xF0) + alive_counter_200ms);
      BMW_19B.data.u8[0] = calculateCRC(BMW_19B, 8, 0x6C);

      alive_counter_200ms = increment_alive_counter(alive_counter_200ms);

      // Set BMW_3E9 byte0/byte1 based on battery type, byte2 based on balancing state
      switch (detectedBattery) {
        case BATTERY_94AH:
          BMW_3E9.data.u8[0] = 0x0B;
          BMW_3E9.data.u8[1] = 0x81;
          break;
        case BATTERY_120AH:
          BMW_3E9.data.u8[0] = 0xD8;
          BMW_3E9.data.u8[1] = 0xA4;
          break;
        default:  // BATTERY_60AH
          BMW_3E9.data.u8[0] = 0x08;
          BMW_3E9.data.u8[1] = 0x52;
          break;
      }
      // byte2 = Chg_Status_Info (high nibble) | Charge_Req (low nibble), per DBC AEMsg3E9:
      // byte3/byte4 carry Chg_Readiness (byte3 bit0-1) and Charging_Pwr (byte3 bit4-7 + byte4, *25 W).
      if (balancing_mode_active) {
        BMW_3E9.data.u8[2] = 0x41;  // Charge_complete + PlugCharge (we start the shutdown/balancing)
        BMW_3E9.data.u8[3] = 0x00;
        BMW_3E9.data.u8[4] = 0x00;
      } else {
        BMW_3E9.data.u8[2] = 0x21;  // Charge_active + PlugCharge (always in charging / calibration mode)
        // Charging_Pwr: a fixed 2000 W, so the battery always sees an active charging session with power,
        // also while idle or discharging (the measured power would report 0 W then).
        // 12-bit field at 25 W/bit spread over byte3 bit4-7 (low nibble) + byte4 (high 8 bits).
        // byte3 bit0-1 keeps Chg_Readiness=Ready (0x1).
        const uint16_t charge_pwr_raw = CHARGING_PWR_REPORTED_W / 25;  // 25 W per bit
        BMW_3E9.data.u8[3] = 0x01 | ((charge_pwr_raw & 0x0F) << 4);    // Chg_Readiness=Ready + Charging_Pwr low nibble
        BMW_3E9.data.u8[4] = (charge_pwr_raw >> 4) & 0xFF;             // Charging_Pwr high bits
      }

      transmit_can_frame(&BMW_3E9);  // Load Status
      transmit_can_frame(&BMW_19B);
    }
    // Send 500ms CAN Message
    if (currentMillis - previousMillis500 >= INTERVAL_500_MS) {
      previousMillis500 = currentMillis;

      BMW_30B.data.u8[1] = ((BMW_30B.data.u8[1] & 0xF0) + alive_counter_500ms);
      BMW_30B.data.u8[0] = calculateCRC(BMW_30B, 8, 0xBE);

      alive_counter_500ms = increment_alive_counter(alive_counter_500ms);

      transmit_can_frame(&BMW_19E);  // Subsystems Control
      transmit_can_frame(&BMW_30B);

      // Send 640ms CAN Message
    } else if (currentMillis - previousMillis640 >= INTERVAL_640_MS) {
      previousMillis640 = currentMillis;

      transmit_can_frame(&BMW_512);  // Keep BMS alive
      transmit_can_frame(&BMW_5F8);

      if (UserRequestDTCreset) {
        cmdState = CLEAR_DTC;
        UserRequestDTCreset = false;
      }
#ifndef SMALL_FLASH_DEVICE
      // A DTC read goes ahead of the normal polling, unless an SME answer is still coming
      if (UserRequestDTCread && cmdState != OFF && cmdState != CLEAR_DTC && cmdState != READ_DTC_WAIT &&
          cmdState != SYM_INFO && cmdState != SOC_CAL && !uds_answer_pending(currentMillis)) {
        cmdState = READ_DTC;
        UserRequestDTCread = false;
      }
      run_soc_calibration(currentMillis);
      // A SOC calibration request takes one slot, or until its answer when the SME said it is coming,
      // then polling goes on where it was
      if (cmdState == SOC_CAL && !uds_answer_pending(currentMillis)) {
        if (!soc_cal_answered) {
          soc_cal_fail(CAL_FAIL_NO_ANSWER);
        }
        cmdState = (CmdState)soc_cal_resume_state;
      }
      if (soc_cal_wants_uds() && cmdState != OFF && cmdState != CLEAR_DTC && cmdState != READ_DTC_WAIT &&
          cmdState != CONTACTOR_RELEASE && cmdState != SYM_INFO && cmdState != SOC_CAL &&
          !uds_answer_pending(currentMillis)) {
        soc_cal_resume_state = cmdState;
        soc_cal_answered = false;
        start_uds_request(soc_cal_step == CAL_WRITE ? &BMW_6F1_SOC_RECAL : &BMW_6F1_SOC_RAW);
        cmdState = SOC_CAL;
      }
#endif

      next_data = 0;
      switch (cmdState) {
        case SOC:
          transmit_can_frame(&BMW_6F1_CELL);
          cmdState = CELL_VOLTAGE_MINMAX;
          break;
        case CELL_VOLTAGE_MINMAX:
          transmit_can_frame(&BMW_6F1_SOH);
          cmdState = SOH;
          break;
        case CELL_VOLTAGE_MINMAX2:
          BMW_6F4_CELL_VOLTAGE_CELLNO.data.u8[6] = current_cell_polled;
          transmit_can_frame(&BMW_6F4_CELL_VOLTAGE_CELLNO);
          cmdState = CELL_VOLTAGE_CELLNO;
          break;
        case SOH:
          transmit_can_frame(&BMW_6F1_CELL_VOLTAGE_AVG);
          cmdState = CELL_VOLTAGE_CELLNO;
          current_cell_polled = 0;

          break;
        case CELL_VOLTAGE_CELLNO:
          current_cell_polled++;
          if (current_cell_polled > 96) {
            cmdState = CELL_VOLTAGE_CELLNO_LAST;
          } else if (current_cell_polled % 6 == 0) {
            transmit_can_frame(&BMW_6F1_CELL);
            cmdState = CELL_VOLTAGE_MINMAX2;
          } else {
            cmdState = CELL_VOLTAGE_CELLNO;

            BMW_6F4_CELL_VOLTAGE_CELLNO.data.u8[6] = current_cell_polled;
            transmit_can_frame(&BMW_6F4_CELL_VOLTAGE_CELLNO);
          }
          break;
        case CELL_VOLTAGE_CELLNO_LAST:
#ifndef SMALL_FLASH_DEVICE
          if (contactor_release_due ||
              currentMillis - contactor_release_last_poll_ms >= CONTACTOR_RELEASE_POLL_INTERVAL_MS) {
            contactor_release_due = false;
            contactor_release_last_poll_ms = currentMillis;
            start_uds_request(&BMW_6F1_CONTACTOR_RELEASE);
            cmdState = CONTACTOR_RELEASE;
            break;
          }
          if (crash_check_due) {
            crash_check_due = false;
            dtc_for_table = false;
            dtc_answer_done = false;
            start_uds_request(&BMW_6F1_READ_DTC);
            cmdState = READ_DTC_WAIT;
            break;
          }
          if (sym_poll_due) {
            sym_index = 0;
            sym_round_ms = millis();
            send_sym_request();
            cmdState = SYM_INFO;
            break;
          }
#endif
          transmit_can_frame(&BMW_6F1_SOC);
          cmdState = SOC;
          break;
        case CONTACTOR_RELEASE:
        case READ_DTC_WAIT:
#ifndef SMALL_FLASH_DEVICE
          if (uds_answer_pending(currentMillis)) {
            break;  // the SME is still working on it
          }
          if (cmdState == READ_DTC_WAIT && !dtc_answer_done && dtc_for_table) {
            datalayer_battery->dtc.dtc_last_read_millis = currentMillis;
            datalayer_battery->dtc.dtc_read_failed = true;
          }
#endif
          transmit_can_frame(&BMW_6F1_SOC);
          cmdState = SOC;
          break;
        case SYM_INFO:  // one balancing history read per 640 ms slot, then back to normal polling
#ifndef SMALL_FLASH_DEVICE
          if (uds_answer_pending(currentMillis)) {
            break;  // the SME is still working on the last one
          }
          if (++sym_index < SYM_DID_COUNT) {
            send_sym_request();
            break;
          }
          sym_poll_due = false;
          for (uint8_t i = 0; i < SYM_DID_COUNT; i++) {
            if (sym_reads[i].read_ms == 0 || (long)(sym_reads[i].read_ms - sym_round_ms) < 0) {
              sym_poll_due = true;  // no answer this round, try again
            }
          }
#endif
          transmit_can_frame(&BMW_6F1_SOC);
          cmdState = SOC;
          break;
        case READ_DTC:
#ifndef SMALL_FLASH_DEVICE
          dtc_for_table = true;
          dtc_answer_done = false;
          start_uds_request(&BMW_6F1_READ_DTC);
          cmdState = READ_DTC_WAIT;
#else
          cmdState = SOC;
#endif
          break;
        case CLEAR_DTC:
          transmit_can_frame(&BMW_6F1_CLEAR_DTC);
          cmdState = SOC;  //jump back to normal polling
          break;
        case SOC_CAL:  // this slot is the SOC calibration request's
          break;
        case OFF:
          break;
        default:
          //Should never end up here
          cmdState = SOC;
          break;
      }

      // Send 1000ms CAN Message
    } else if (currentMillis - previousMillis1000 >= INTERVAL_1_S) {
      previousMillis1000 = currentMillis;
      //BMW_328 byte0-3 = Second Counter (T_SEC_COU_REL) time_second_counter_relative
      // This signal shows the time in seconds since the system time was started (typically in the factory)
      BMW_328_seconds++;  // Used to increment seconds
      BMW_328.data.u8[0] = (uint8_t)(BMW_328_seconds & 0xFF);
      BMW_328.data.u8[1] = (uint8_t)((BMW_328_seconds >> 8) & 0xFF);
      BMW_328.data.u8[2] = (uint8_t)((BMW_328_seconds >> 16) & 0xFF);
      BMW_328.data.u8[3] = (uint8_t)((BMW_328_seconds >> 24) & 0xFF);
      //BMW_328 byte 4-5 = Day Counter (T_DAY_COU_ABSL) time_day_counter_absolute
      //This value goes from 1 ... 65543
      // Day 1 = 1.1.2000 ... Day 65543 = year 2179
      BMS_328_seconds_to_day++;
      if (BMS_328_seconds_to_day > 86400) {
        BMW_328_days++;
        BMS_328_seconds_to_day = 0;
      }
      BMW_328.data.u8[4] = (uint8_t)(BMW_328_days & 0xFF);
      BMW_328.data.u8[5] = (uint8_t)((BMW_328_days >> 8) & 0xFF);

      BMW_3F9.data.u8[1] = ((BMW_3F9.data.u8[1] & 0xF0) + alive_counter_1000ms);
      BMW_3F9.data.u8[0] = calculateCRC(BMW_3F9, 8, 0x38);

      BMW_3A7.data.u8[1] = ((BMW_3A7.data.u8[1] & 0xF0) + alive_counter_1000ms);
      BMW_3A7.data.u8[0] = calculateCRC(BMW_3A7, 8, 0x05);

      alive_counter_1000ms = increment_alive_counter(alive_counter_1000ms);

      transmit_can_frame(&BMW_3E8);  //Order comes from CAN logs
      transmit_can_frame(&BMW_328);
      transmit_can_frame(&BMW_3F9);
      transmit_can_frame(&BMW_2E2);
      transmit_can_frame(&BMW_41D);
      transmit_can_frame(&BMW_3D0);
      transmit_can_frame(&BMW_3CA);
      transmit_can_frame(&BMW_3A7);

      BMW_3E8.data.u8[0] = 0xF1;  // First 3E8 message byte0 we send is unique, once we sent initial value send this

      // Send 1000ms CAN Message
    } else if (currentMillis - previousMillis1000Part2 >= INTERVAL_1_S) {
      previousMillis1000Part2 = currentMillis;

      BMW_1D0.data.u8[1] = ((BMW_1D0.data.u8[1] & 0xF0) + alive_counter_1000ms);
      BMW_1D0.data.u8[0] = calculateCRC(BMW_1D0, 8, 0xF9);

      BMW_3EC.data.u8[1] = ((BMW_3EC.data.u8[1] & 0xF0) + alive_counter_1000ms);
      BMW_3EC.data.u8[0] = calculateCRC(BMW_3EC, 8, 0x53);

      transmit_can_frame(&BMW_2CA);
      transmit_can_frame(&BMW_3FB);
      transmit_can_frame(&BMW_418);
      transmit_can_frame(&BMW_1D0);
      transmit_can_frame(&BMW_3EC);
      transmit_can_frame(&BMW_192);
      transmit_can_frame(&BMW_13E);
      transmit_can_frame(&BMW_433);

      BMW_433.data.u8[1] = 0x01;  // First 433 message byte1 we send is unique, once we sent initial value send this

      // Send 5000ms CAN Message
    } else if (currentMillis - previousMillis5000 >= INTERVAL_5_S) {
      previousMillis5000 = currentMillis;

      BMW_3FC.data.u8[1] = ((BMW_3FC.data.u8[1] & 0xF0) + alive_counter_5000ms);
      BMW_3C5.data.u8[0] = ((BMW_3C5.data.u8[0] & 0xF0) + alive_counter_5000ms);

      transmit_can_frame(&BMW_3FC);  //Order comes from CAN logs
      transmit_can_frame(&BMW_3C5);
      transmit_can_frame(&BMW_3A0);
      transmit_can_frame(&BMW_592_0);
      transmit_can_frame(&BMW_592_1);

      alive_counter_5000ms = increment_alive_counter(alive_counter_5000ms);

      if (BMW_380_counter < 3) {
        transmit_can_frame(&BMW_380);  // This message stops after 3 times on startup
        BMW_380_counter++;
      }

      // Send 10000ms CAN Message
    } else if (currentMillis - previousMillis10000 >= INTERVAL_10_S) {
      previousMillis10000 = currentMillis;

      transmit_can_frame(&BMW_3E5);  //Order comes from CAN logs
      transmit_can_frame(&BMW_3E4);
      transmit_can_frame(&BMW_37B);

      BMW_3E5.data.u8[0] = 0xFD;  // First 3E5 message byte0 we send is unique, once we sent initial value send this
    }
  } else {
    previousMillis20 = currentMillis;
    previousMillis100 = currentMillis;
    previousMillis200 = currentMillis;
    previousMillis500 = currentMillis;
    previousMillis640 = currentMillis;
    previousMillis1000 = currentMillis;
    previousMillis1000Part2 = currentMillis;
    previousMillis5000 = currentMillis;
    previousMillis10000 = currentMillis;
  }
}

void BmwI3Battery::setup(void) {  // Performs one time setup at startup
  if (!esp32hal->alloc_pins(Name, wakeup_pin)) {
    return;
  }

  strncpy(datalayer.system.info.battery_protocol, Name, 63);
  datalayer.system.info.battery_protocol[63] = '\0';

  //Before we have started up and detected which battery is in use, use the widest limits
  datalayer_battery->info.max_design_voltage_dV = MAX_PACK_VOLTAGE_120AH;
  datalayer_battery->info.min_design_voltage_dV = MIN_PACK_VOLTAGE_60AH;
  datalayer_battery->info.max_cell_voltage_deviation_mV = MAX_CELL_DEVIATION_MV;

  if (allows_contactor_closing) {
    *allows_contactor_closing = true;
  }
  datalayer_battery->info.number_of_cells = NUMBER_OF_CELLS;

  pinMode(wakeup_pin, OUTPUT);
  digitalWrite(wakeup_pin, LOW);  // Set pin to low, prepare to wakeup later on!
}
