#include "GROWATT-LV-BATTERY.h"
#include "../battery/BATTERIES.h"
#include "../communication/can/comm_can.h"
#include "../datalayer/datalayer.h"

// Helpers (Growatt LV protocol is big-endian, unlike Pylontech's little-endian)
static inline uint16_t read_u16_be(const CAN_frame& f, int idx) {
  return (uint16_t)((f.data.u8[idx] << 8) | f.data.u8[idx + 1]);
}

static inline int16_t read_s16_be(const CAN_frame& f, int idx) {
  return (int16_t)read_u16_be(f, idx);
}

void GrowattLvBattery::setup(void) {
  strncpy(datalayer.system.info.battery_protocol, Name, 63);
  datalayer.system.info.battery_protocol[63] = '\0';

  datalayer.battery.info.chemistry = LFP;
  datalayer.battery.info.max_design_voltage_dV = MAX_PACK_VOLTAGE_DV;
  datalayer.battery.info.min_design_voltage_dV = MIN_PACK_VOLTAGE_DV;
  datalayer.battery.info.max_cell_voltage_mV = MAX_CELL_VOLTAGE_MV;
  datalayer.battery.info.min_cell_voltage_mV = MIN_CELL_VOLTAGE_MV;

  // Allow contactor closing once the BMS itself reports charge/discharge enabled.
  datalayer.system.status.battery_allows_contactor_closing = false;
}

void GrowattLvBattery::handle_incoming_can_frame(CAN_frame rx_frame) {
  switch (rx_frame.ID) {
    case 0x311: {  // Voltage/current limits + status
      // Only 0x311 refreshes the aliveness counter - see the header comment
      // and issue #3034: it carries the charge/discharge limits, so losing
      // it must raise the normal battery-missing event even if every other
      // frame ID keeps arriving.
      datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
      last_311_millis = millis();

      cvl_dV = read_u16_be(rx_frame, 0);  // 0.1V
      ccl_dA = read_u16_be(rx_frame, 2);  // 0.1A
      dcl_dA = read_u16_be(rx_frame, 4);  // 0.1A
      status_word = read_u16_be(rx_frame, 6);
      have_311 = true;

      // Status bits live in the low byte of the big-endian pair (byte 7):
      // bit 5 = discharge enable, bit 6 = charge enable. This is the
      // authoritative source for enable state once seen, since it arrives
      // with the limits it gates. 0x319's enable bits are only a fallback
      // until the first 0x311 arrives - see the header comment.
      discharge_en = (status_word & 0x0020) != 0;
      charge_en = (status_word & 0x0040) != 0;
      break;
    }

    case 0x312: {  // Protection/warning flags + live pack count
      prot1 = rx_frame.data.u8[0];
      prot2 = rx_frame.data.u8[1];
      warn1 = rx_frame.data.u8[2];
      warn2 = rx_frame.data.u8[3];
      if (rx_frame.data.u8[4] >= 1 && rx_frame.data.u8[4] <= 16) {
        pack_count = rx_frame.data.u8[4];
      }
      have_312 = true;
      break;
    }

    case 0x313: {                             // Pack voltage/current/temperature/SOC/SOH
      pack_v_cV = read_s16_be(rx_frame, 0);   // 0.01V - confirmed against real hardware
      current_dA = read_s16_be(rx_frame, 2);  // + = charging, same sign as datalayer convention
      temp_dC = read_s16_be(rx_frame, 4);
      soc_pct = rx_frame.data.u8[6] > 100 ? 100 : rx_frame.data.u8[6];
      uint8_t soh = (uint8_t)(rx_frame.data.u8[7] & 0x7F);  // bit 7 is a separate flag
      soh_pct = (soh == 0 || soh > 100) ? 100 : soh;
      have_313 = true;
      break;
    }

    case 0x314:  // Remaining/full capacity (0.01Ah), delta-V, cycle count
      remaining_cAh = read_u16_be(rx_frame, 0);
      full_cAh = read_u16_be(rx_frame, 2);
      if (rx_frame.DLC >= 8) {
        datalayer.battery.status.cycle_count = read_u16_be(rx_frame, 6);
      }
      have_314 = true;
      break;

    case 0x319:  // Force-charge request + fallback enable bits + max/min cell voltage
      // Byte 0 per protocol V1.04 Table 5: bit 7 charge enable, bit 6
      // discharge enable, bit 5 request force charge I, bit 4 request force
      // charge II (the spec says to use bit 5 and that bit 4 is NULL), bits
      // 1-0 battery type.
      force_chg_1 = (rx_frame.data.u8[0] & 0x20) != 0;  // bit 5
      force_chg_2 = (rx_frame.data.u8[0] & 0x10) != 0;  // bit 4
      // The enable bits are only used before the first 0x311 arrives; 0x311's
      // status bits are authoritative after that.
      if (!have_311) {
        discharge_en = (rx_frame.data.u8[0] & 0x40) != 0;  // bit 6
        charge_en = (rx_frame.data.u8[0] & 0x80) != 0;     // bit 7
      }
      // Fallback max/min cell voltage (1 mV) - from protocol V1.03 the
      // per-cell frames below are optional, and this carries the same
      // highest/lowest cell voltage directly. See update_values().
      max_cell_mV_319 = read_u16_be(rx_frame, 1);
      min_cell_mV_319 = read_u16_be(rx_frame, 3);
      break;

    case 0x315:  // Cell voltages 1-4 (mV)
      datalayer.battery.status.cell_voltages_mV[0] = read_u16_be(rx_frame, 0);
      datalayer.battery.status.cell_voltages_mV[1] = read_u16_be(rx_frame, 2);
      datalayer.battery.status.cell_voltages_mV[2] = read_u16_be(rx_frame, 4);
      datalayer.battery.status.cell_voltages_mV[3] = read_u16_be(rx_frame, 6);
      break;

    case 0x316:  // Cell voltages 5-8 (mV)
      datalayer.battery.status.cell_voltages_mV[4] = read_u16_be(rx_frame, 0);
      datalayer.battery.status.cell_voltages_mV[5] = read_u16_be(rx_frame, 2);
      datalayer.battery.status.cell_voltages_mV[6] = read_u16_be(rx_frame, 4);
      datalayer.battery.status.cell_voltages_mV[7] = read_u16_be(rx_frame, 6);
      break;

    case 0x317:  // Cell voltages 9-12 (mV)
      datalayer.battery.status.cell_voltages_mV[8] = read_u16_be(rx_frame, 0);
      datalayer.battery.status.cell_voltages_mV[9] = read_u16_be(rx_frame, 2);
      datalayer.battery.status.cell_voltages_mV[10] = read_u16_be(rx_frame, 4);
      datalayer.battery.status.cell_voltages_mV[11] = read_u16_be(rx_frame, 6);
      break;

    case 0x318:  // Cell voltages 13-16 (mV)
      datalayer.battery.status.cell_voltages_mV[12] = read_u16_be(rx_frame, 0);
      datalayer.battery.status.cell_voltages_mV[13] = read_u16_be(rx_frame, 2);
      datalayer.battery.status.cell_voltages_mV[14] = read_u16_be(rx_frame, 4);
      datalayer.battery.status.cell_voltages_mV[15] = read_u16_be(rx_frame, 6);
      break;

    case 0x322: {  // Cell extrema, added to the protocol after V1.04 (it is in V1.08)
      // Bytes 0-1 the highest cell temperature, bytes 2-3 the lowest (0.1 degC, signed)
      const int16_t highest_dC = read_s16_be(rx_frame, 0);
      const int16_t lowest_dC = read_s16_be(rx_frame, 2);
      have_322 = rx_frame.DLC >= 4 && lowest_dC <= highest_dC;
      if (have_322) {
        temp_max_dC_322 = highest_dC;
        temp_min_dC_322 = lowest_dC;
        last_322_millis = millis();
      }
      break;
    }

    // 0x320 (manufacturer/version/date), 0x321 (update status) and the
    // later IDs some GBLI6532 packs also emit (0x323-0x330) are
    // currently ignored - none are needed to drive an inverter safely.
    default:
      break;
  }

  // Once per-cell frames arrive, publish the cell count so the web UI's cell
  // view, MQTT and ESP-NOW show them. A pack that sends only 0x319 has no
  // per-cell data, so the count stays 0 there.
  if (rx_frame.ID >= 0x315 && rx_frame.ID <= 0x318) {
    datalayer.battery.info.number_of_cells = PER_CELL_FRAME_CELLS;
  }
}

void GrowattLvBattery::update_values() {
  datalayer.battery.status.voltage_dV = pack_v_cV / 10;  // 0.01V -> 0.1V
  datalayer.battery.status.current_dA = current_dA;

  datalayer.battery.status.real_soc = (uint16_t)soc_pct * 100;
  datalayer.battery.status.soc_whole_percent = true;
  datalayer.battery.status.soh_pptt = (uint16_t)soh_pct * 100;

  // Only 0x311 carries the charge/discharge limits (see header comment and
  // issue #3034), so its own freshness has to gate them independently of the
  // aliveness counter: a BMS that keeps sending every other frame but stops
  // updating 0x311 must not have its last-known limits published forever.
  // Unsigned subtraction is correct across a millis() wrap. Before the first
  // 0x311 ever arrives have_311 is false, so this has no effect - charge_en/
  // discharge_en/ccl_dA/dcl_dA are already at their power-on-safe defaults.
  const bool limits_stale = have_311 && ((millis() - last_311_millis) > LIMITS_STALE_MS);

  // Per-pack ceiling scales with the live pack count from 0x312 - a fixed
  // single-pack ceiling would wrongly halve a 2-pack system's real
  // capability. Belt-and-braces: also zero the limit outright whenever the
  // BMS itself has charge/discharge disabled, since PYLON-LV-CAN's own
  // enable logic is derived from SOC/voltage windows and doesn't consult
  // this driver's enable state directly - the safety guarantee has to come
  // from the current magnitude being genuinely zero, not just from a flag.
  const uint16_t ceiling_dA = (uint16_t)(MAX_CURRENT_PER_PACK_dA * (uint16_t)pack_count);
  const bool charge_ok = charge_en && !limits_stale;
  const bool discharge_ok = discharge_en && !limits_stale;
  datalayer.battery.status.max_charge_current_dA = charge_ok ? (ccl_dA > ceiling_dA ? ceiling_dA : ccl_dA) : 0;
  datalayer.battery.status.max_discharge_current_dA = discharge_ok ? (dcl_dA > ceiling_dA ? ceiling_dA : dcl_dA) : 0;

  // Power fields are separate from the current fields above and not derived
  // from them automatically - the generic safety layer (safety.cpp) zeroes
  // the *current* fields right back to 0 whenever the *power* fields read 0,
  // so leaving these unset silently discarded every current value computed
  // above on every cycle. Every other CAN battery driver in this codebase
  // sets these the same way (current * voltage).
  datalayer.battery.status.max_charge_power_W =
      (int32_t)datalayer.battery.status.max_charge_current_dA * datalayer.battery.status.voltage_dV / 100;
  datalayer.battery.status.max_discharge_power_W =
      (int32_t)datalayer.battery.status.max_discharge_current_dA * datalayer.battery.status.voltage_dV / 100;

  // Wh = Ah * V. remaining_cAh/full_cAh are 0.01Ah, pack_v_cV is 0.01V, so
  // dividing the product by 10000 gives Wh directly. Without this, both
  // fields silently stay at the datalayer's generic 30kWh/0Wh defaults,
  // which have nothing to do with this pack's actual real capacity.
  if (have_314 && have_313) {
    datalayer.battery.info.total_capacity_Wh = ((uint32_t)full_cAh * (uint32_t)pack_v_cV) / 10000;
    datalayer.battery.status.remaining_capacity_Wh = ((uint32_t)remaining_cAh * (uint32_t)pack_v_cV) / 10000;
  }

  // 0x314's full capacity is the full-charge capacity in Growatt's protocol. A Seplos BMS holds it at the
  // pack's rating; on a pack that reports a learned full-charge capacity there, that is published as the rating.
  datalayer.battery.info.rated_capacity_cAh = full_cAh;

  if (have_311) {
    uint16_t cvl = cvl_dV;
    if (cvl > MAX_PACK_VOLTAGE_DV) {
      cvl = MAX_PACK_VOLTAGE_DV;
    }
    if (cvl < MIN_PACK_VOLTAGE_DV) {
      cvl = MIN_PACK_VOLTAGE_DV;
    }
    datalayer.battery.info.max_design_voltage_dV = cvl;
  }

  // 0x313 carries one temperature: the highest cell in protocol V1.04, the average in V1.08. A
  // fresh 0x322 (the same rule as the limits) gives both extremes; without one, 0x313 serves as both.
  const bool extremes_fresh = have_322 && ((millis() - last_322_millis) <= LIMITS_STALE_MS) && !limits_stale;
  datalayer.battery.status.temperature_min_dC = extremes_fresh ? temp_min_dC_322 : temp_dC;
  datalayer.battery.status.temperature_max_dC = extremes_fresh ? temp_max_dC_322 : temp_dC;

  uint16_t cell_max = 0;
  uint16_t cell_min = 0xFFFF;
  for (int i = 0; i < 16; i++) {
    uint16_t mv = datalayer.battery.status.cell_voltages_mV[i];
    if (mv == 0) {
      continue;  // not yet populated
    }
    if (mv > cell_max) {
      cell_max = mv;
    }
    if (mv < cell_min) {
      cell_min = mv;
    }
  }
  // 0x319 carries the highest/lowest cell of every pack in a parallel bank
  // (protocol V1.03 note), while 0x315-0x318 hold only 16 cells - on a bank,
  // the master's own. Take the wider of the two whenever 0x319 is plausible,
  // so the per-cell frames can't hide a slave pack's highest or lowest cell.
  const bool have_319 = max_cell_mV_319 >= CELL_MV_PLAUSIBLE_MIN && max_cell_mV_319 <= CELL_MV_PLAUSIBLE_MAX &&
                        min_cell_mV_319 >= CELL_MV_PLAUSIBLE_MIN && min_cell_mV_319 <= CELL_MV_PLAUSIBLE_MAX;
  if (have_319) {
    if (max_cell_mV_319 > cell_max) {
      cell_max = max_cell_mV_319;
    }
    if (min_cell_mV_319 < cell_min) {
      cell_min = min_cell_mV_319;
    }
  }
  if (cell_max > 0) {
    datalayer.battery.status.cell_max_voltage_mV = cell_max;
    datalayer.battery.status.cell_min_voltage_mV = cell_min;
  }

  // Conservative: only allow contactor closing once the BMS itself has
  // reported live status with no protection flag set. Not conditioned on
  // charge_en/discharge_en together - a BMS legitimately enables only one
  // direction near the SOC extremes, which isn't a fault.
  datalayer.system.status.battery_allows_contactor_closing = have_311 && (prot1 == 0) && (prot2 == 0);
}

void GrowattLvBattery::transmit_can(unsigned long currentMillis) {
  if (currentMillis - previousMillis1000 < INTERVAL_1_S) {
    return;
  }
  previousMillis1000 = currentMillis;

  transmit_can_frame(&BMS_301);
}
