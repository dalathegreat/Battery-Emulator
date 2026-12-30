#ifndef SMALL_FLASH_DEVICE  // As a new protocol, left out of the small flash devices
#include "GIVENERGY-LV-RS485.h"

#include <algorithm>
#include <cstring>

#include "../battery/BATTERIES.h"
#include "../communication/contactorcontrol/comm_contactorcontrol.h"
#include "../communication/inverter_off_grid/comm_inverter_off_grid.h"
#include "../communication/rs485/comm_rs485.h"
#include "../datalayer/battery_aggregate.h"
#include "../datalayer/datalayer.h"
#include "../devboard/hal/hal.h"
#include "../devboard/safety/safety.h"
#include "../devboard/utils/events.h"
#include "../devboard/utils/logging.h"
#include "INVERTERS.h"

namespace {

// HR17/HR18 hash the battery's clock; any value ticking once a second will do.
constexpr uint32_t CLOCK_SEED = 0x389D0000;

// Reported unless the user sets the serial of the battery this replaces (GIVSERIAL), so that
// GivTCP's Home Assistant entities carry over.
constexpr char DEFAULT_SERIAL[] = "EM2026G001";
constexpr uint16_t FIRMWARE_VERSION = 3022;  // firmware 3011 and later selects HR26/HR27 on a G3
constexpr uint16_t LIMIT_CAP_CA = 9000;      // 90 A: HR25 on a real battery, and the cap for HR26/HR27
// The G3 accepts cell readings strictly between 2200 and 3700 mV and silently drops anything
// outside that, so clamp one step inside those bounds, not onto them.
constexpr uint16_t CELL_MIN_MV = 2201;
constexpr uint16_t CELL_MAX_MV = 3699;
constexpr int CELL_COUNT = 16;

// HR20 alarm bits. The inverter reads bit 2 as "full" (over-voltage) and bit 3 as "empty"
// (under-voltage), and passes the low byte to the app as battery warnings. A real GivEnergy BMS
// (3020 and 3022) also raises bit 0 for a discharge over-current and bits 4 to 7 for over- and
// under-temperature in each direction. The G3 only passes those on, and the module doesn't raise
// them.
constexpr uint16_t ALARM_FULL = 0x0004;
constexpr uint16_t ALARM_EMPTY = 0x0008;

uint16_t clamp_cell(uint16_t mV) {
  return std::min(std::max(mV, CELL_MIN_MV), CELL_MAX_MV);
}

uint16_t limit_cA(uint16_t dA) {
  return static_cast<uint16_t>(std::min<uint32_t>(dA * 10u, LIMIT_CAP_CA));
}

uint16_t saturate16(uint32_t value) {
  return static_cast<uint16_t>(std::min<uint32_t>(value, 0xFFFF));
}

// Battery modules derive Wh from Ah x the measured pack voltage, so convert back with that same
// voltage: cAh = Wh * 1000 / voltage_dV. A zero voltage (not decoded yet) is taken as 51.2 V.
uint32_t wh_to_cAh(uint32_t wh, uint16_t voltage_dV) {
  const uint16_t dV = voltage_dV != 0 ? voltage_dV : 512;
  return static_cast<uint32_t>(static_cast<uint64_t>(wh) * 1000 / dV);
}

// The pack's cell voltages, or, if any is missing, a spread from the
// aggregate min and max so the inverter still sees plausible cells.
void fill_cells(givenergy_lv::Snapshot& s) {
  const uint16_t* cells = datalayer.battery.status.cell_voltages_mV;
  const bool complete = std::all_of(cells, cells + CELL_COUNT, [](uint16_t mV) { return mV != 0; });
  uint32_t sum = 0;
  for (int i = 0; i < CELL_COUNT; i++) {
    uint16_t mV = cells[i];
    if (!complete) {
      mV = i == 0 ? s.cell_max_mV : i == 1 ? s.cell_min_mV : (s.cell_max_mV + s.cell_min_mV) / 2;
    }
    s.cells_mV[i] = clamp_cell(mV);
    sum += s.cells_mV[i];
  }
  s.cell_sum_mV = saturate16(sum);
}

bool event_raised(EVENTS_ENUM_TYPE e) {
  const EVENTS_STATE_TYPE state = get_event_pointer(e)->state;
  return state == EVENT_STATE_ACTIVE || state == EVENT_STATE_ACTIVE_LATCHED;
}

// Pack 1, and packs 2 and 3 while they are on the DC link; nullptr for a pack that isn't.
struct JoinedPacks {
  const DATALAYER_BATTERY_TYPE* pack[3];
};

JoinedPacks joined_packs() {
  return {{&datalayer.battery,
           (battery2 && datalayer.system.status.battery2_allowed_contactor_closing) ? &datalayer.battery2 : nullptr,
           (battery3 && datalayer.system.status.battery3_allowed_contactor_closing) ? &datalayer.battery3 : nullptr}};
}

static_assert(EVENT_BATTERY2_OVERVOLTAGE == EVENT_BATTERY_OVERVOLTAGE + 1 &&
                  EVENT_BATTERY3_OVERVOLTAGE == EVENT_BATTERY_OVERVOLTAGE + 2 &&
                  EVENT_BATTERY2_UNDERVOLTAGE == EVENT_BATTERY_UNDERVOLTAGE + 1 &&
                  EVENT_BATTERY3_UNDERVOLTAGE == EVENT_BATTERY_UNDERVOLTAGE + 2 &&
                  EVENT_CELL_OVER_VOLTAGE_BAT2 == EVENT_CELL_OVER_VOLTAGE + 1 &&
                  EVENT_CELL_OVER_VOLTAGE_BAT3 == EVENT_CELL_OVER_VOLTAGE + 2 &&
                  EVENT_CELL_UNDER_VOLTAGE_BAT2 == EVENT_CELL_UNDER_VOLTAGE + 1 &&
                  EVENT_CELL_UNDER_VOLTAGE_BAT3 == EVENT_CELL_UNDER_VOLTAGE + 2,
              "Per-battery event variants must stay contiguous");
// A per-battery event raised for any joined pack. e is the pack 1 variant; packs 2 and 3 follow it.
bool event_raised_on_a_joined_pack(EVENTS_ENUM_TYPE e) {
  const JoinedPacks joined = joined_packs();
  for (int i = 0; i < 3; i++) {
    if (joined.pack[i] && event_raised(static_cast<EVENTS_ENUM_TYPE>(e + i))) {
      return true;
    }
  }
  return false;
}

}  // namespace

GivEnergyLvRs485Inverter::GivEnergyLvRs485Inverter()
    : reply_snapshot(snapshot_from_datalayer()), pack_voltage_seen(datalayer.battery.status.voltage_dV != 0) {}

bool GivEnergyLvRs485Inverter::setup() {
  if (!rs485_begin(Name, Serial2, baud_rate(), SERIAL_8N1)) {
    logging.println("Failed to initialize RS485 pins!");
    return false;
  }
  return true;
}

void GivEnergyLvRs485Inverter::update_values() {
  // The module answers after two consecutive updates (the constructor counts as the first) that see
  // a non-zero pack voltage, so the battery's other frames have arrived too (see ready). It then
  // stays ready even if a later reading is 0: the FAULT path already zeroes the limits.
  const bool pack_voltage_now = datalayer.battery.status.voltage_dV != 0;
  if (pack_voltage_now && pack_voltage_seen) {
    ready = true;
  }
  pack_voltage_seen = pack_voltage_now;

  reply_snapshot = snapshot_from_datalayer();
  apply_direction_latch(reply_snapshot);

  if (restart_is_pending && millis64() - restart_since_ms >= RESTART_DELAY_MS) {
    restart_is_pending = false;
    if (inverter_off_grid_takeover()) {
      LOG_SET_NEXT_SEVERITY(5);  // notice
      logging.println("GivEnergy: restart called off, inverter is off grid");
      set_event(EVENT_INVERTER_REBOOT_DECLINED, restart_device);
    } else {
      restart_emulator();
    }
  }

  if (incoming_message_counter > 0) {
    incoming_message_counter--;
  }
  if (incoming_message_counter == 0) {
    set_event(EVENT_MODBUS_INVERTER_MISSING, 0);
  } else {
    clear_event(EVENT_MODBUS_INVERTER_MISSING);
  }
}

void GivEnergyLvRs485Inverter::receive() {
  const uint32_t now = millis();
  if (reply_len > 0) {
    if (now - request_ms < TURNAROUND_MS) {
      return;
    }
    send_reply();
  }

  while (Serial2.available() > 0) {
    const int byte = Serial2.read();
    if (byte < 0) {
      break;
    }
    request[request_len++] = static_cast<uint8_t>(byte);
    if (request_len < givenergy_lv::REQUEST_LEN) {
      continue;
    }
    if (givenergy_lv::is_request(request)) {
      request_len = 0;
      handle_request(now);
      return;  // the reply goes out on a later call, after the turnaround
    }
    // Not a request (noise, or the tail of a frame): slide the window on a byte.
    std::memmove(request, request + 1, givenergy_lv::REQUEST_LEN - 1);
    request_len = givenergy_lv::REQUEST_LEN - 1;
  }
}

void GivEnergyLvRs485Inverter::handle_request(uint32_t now_ms) {
  // A valid request means the inverter is alive on the bus even before the module is ready to
  // answer it: don't let a slow battery module get the inverter reported missing.
  incoming_message_counter = RS485_HEALTHY;
  if (!inverter_detected) {
    inverter_detected = true;
    set_event(EVENT_MODBUS_INVERTER_DETECTED, 1);
  }
  if (request[1] == 6) {
    const uint16_t reg = static_cast<uint16_t>(request[2] << 8 | request[3]);
    const uint16_t value = static_cast<uint16_t>(request[4] << 8 | request[5]);
    logging.printf("GivEnergy: inverter wrote %u to register %u of device %u\n", static_cast<unsigned>(value),
                   static_cast<unsigned>(reg), static_cast<unsigned>(request[0]));
    // Acted on even before the module is ready: a restart then is harmless.
    if (request[0] <= RESTART_MAX_DEVICE && reg == RESTART_REGISTER) {
      handle_restart_write(request[0], value);
    }
  }
  if (!ready) {
    return;  // no real snapshot yet: stay silent rather than answer with placeholder values
  }
  reply_snapshot.clock_hash = CLOCK_SEED + now_ms / 1000;
  reply_len = givenergy_lv::build_reply(request, reply_snapshot, reply);
  request_ms = now_ms;
}

void GivEnergyLvRs485Inverter::send_reply() {
  // No flush(): a 61-byte reply takes ~64 ms at 9600 baud, and blocking core_loop for that
  // long on every poll starves the CAN receive and trips EVENT_TASK_OVERRUN.
  Serial2.write(reply, reply_len);
  reply_len = 0;
}

// A GivEnergy inverter writes HR4 = 1, about ten times over 2.4 s, when its own HR201 has been set
// from outside. Repeated HR4 = 1 writes share the first deadline. HR4 = 0 cancels it. The delay
// matches the real battery, which keeps answering polls with its usual values for about 20 s and
// then does an ordinary reset. Without the user's consent, or while the inverter is off grid, the
// request is only reported.
void GivEnergyLvRs485Inverter::handle_restart_write(uint8_t device, uint16_t value) {
  if (value == 0) {
    if (restart_is_pending) {
      logging.println("GivEnergy: inverter cancelled its restart request (HR4 = 0)");
      restart_is_pending = false;
    }
    return;
  }
  if (value != 1 || restart_is_pending || restart_count > 0) {
    return;  // the rest of a burst, or a restart already under way
  }
  const uint64_t now_ms = millis64();
  const bool off_grid = inverter_off_grid_takeover();
  if (!user_selected_accept_inverter_reboot || off_grid) {
    if (!restart_declined || now_ms - last_declined_ms >= RESTART_BURST_GAP_MS) {
      if (off_grid) {
        LOG_SET_NEXT_SEVERITY(5);  // notice
        logging.println("GivEnergy: restart asked for by the inverter declined, inverter is off grid");
      }
      // Raised as an event rather than only logged, as in BYD-MODBUS: the inverter believes it
      // asked for something that never happened.
      set_event(EVENT_INVERTER_REBOOT_DECLINED, device);
    }
    restart_declined = true;
    last_declined_ms = now_ms;
    return;
  }
  logging.printf("GivEnergy: inverter asked the battery to restart (HR4 = 1); restarting in %u s\n",
                 static_cast<unsigned>(RESTART_DELAY_MS / 1000));
  restart_is_pending = true;
  restart_since_ms = now_ms;
  restart_device = device;
}

void GivEnergyLvRs485Inverter::restart_emulator() {
  restart_count++;
  LOG_SET_NEXT_SEVERITY(5);  // notice
  logging.println("The emulator is restarting as requested by the inverter");
#ifndef UNIT_TEST
  // Not in the host tests, which check that the restart was asked for without restarting.
  hold_pins_across_reset();
  graceful_restart();  // Pauses charge/discharge and opens contactors before the restart
#endif
}

// HR19's direction bits: 2 charging, 3 discharging, following the sign of the current with no
// deadband; a real battery never sends 0 or 1. The G3 only tests whether both direction bits are
// clear, so the direction itself has no known effect on the inverter. At zero current keep the
// previous direction. Start in discharge.
void GivEnergyLvRs485Inverter::apply_direction_latch(givenergy_lv::Snapshot& s) {
  if (s.current_cA > 0) {
    direction = DIRECTION_CHARGING;
  } else if (s.current_cA < 0) {
    direction = DIRECTION_DISCHARGING;
  }
  s.status = static_cast<uint16_t>((s.status & ~DIRECTION_MASK) | direction);
}

givenergy_lv::Snapshot GivEnergyLvRs485Inverter::snapshot_from_datalayer() {
  const DATALAYER_AGGREGATE_TYPE& agg = datalayer.aggregate;
  givenergy_lv::Snapshot s{};
  // The settings page's input pattern only lets a valid serial through, but nothing checks one
  // saved another way, so it is checked here: nothing longer may reach s.serial.
  const char* serial = user_selected_givenergy_lv_serial.c_str();
  std::strcpy(s.serial, givenergy_lv::valid_serial(serial) ? serial : DEFAULT_SERIAL);
  s.firmware = FIRMWARE_VERSION;

  const uint32_t scaled_cAh = wh_to_cAh(agg.reported_total_capacity_Wh, agg.voltage_dV);
  s.capacity_Ah = saturate16(scaled_cAh / 100);
  s.status = 0x00CC;  // bits 2, 3, 6 and 7, always set on a real battery in normal running
  // Bits 0 and 1 are the direction. Zero current gives 3 here; apply_direction_latch() then keeps
  // the previous direction.
  s.status |= agg.current_dA > 0 ? DIRECTION_CHARGING : DIRECTION_DISCHARGING;
  s.soc_pct = agg.reported_soc / 100;
  s.voltage_cV = agg.voltage_dV * 10;
  s.current_cA = static_cast<int16_t>(std::min(std::max(agg.current_dA * 10, -32000), 32000));
  s.temperature_C = agg.temperature_max_dC / 10;
  // HR25 only matters to a G3 below firmware 3011 (which uses it instead of HR26/HR27). A real
  // battery holds it at 90 A while it cuts HR26/HR27, so only a fault zeroes it.
  if (datalayer.system.status.system_status != FAULT) {
    s.limit_cA = LIMIT_CAP_CA;
    s.charge_limit_cA = limit_cA(agg.max_charge_current_dA);
    s.discharge_limit_cA = limit_cA(agg.max_discharge_current_dA);
  }

  const int16_t t_max = agg.temperature_max_dC;
  const int16_t t_min = agg.temperature_min_dC;
  const int16_t sensors[5] = {t_max, t_min, t_min, t_max, static_cast<int16_t>((t_max + t_min) / 2)};
  std::copy(sensors, sensors + 5, s.sensor_temps_dC);

  const uint8_t cells = datalayer.battery.info.number_of_cells;
  s.cell_count = (cells >= 1 && cells <= CELL_COUNT) ? cells : CELL_COUNT;
  s.pack_voltage_mV = saturate16(agg.voltage_dV * 100u);
  s.current_mA = agg.current_dA * 100;
  // HR11 carries the Wh-derived figure. When one pack reports its rated capacity, the design
  // capacity is that rating, the calibrated capacity is the rating times SOH (100% with no reading)
  // times the SOC window's span (1 while SOC scaling is off, and the span battery_aggregate.cpp
  // scales the energy by), and the remaining capacity is the calibrated capacity times the reported
  // SOC. None of the three goes through watt-hours, so they agree and don't move with the voltage.
  // Other batteries and multi-pack installations send the Wh-derived figures.
  const uint32_t rated_cAh = datalayer.battery.info.rated_capacity_cAh;
  if (rated_cAh != 0 && datalayer.system.info.configured_batteries < 2) {
    s.design_capacity_cAh = rated_cAh;
    const uint64_t soh_pptt = datalayer.battery.status.soh_available ? datalayer.battery.status.soh_pptt : 10000u;
    const int32_t bottom = datalayer.battery_settings.min_percentage;
    const int32_t top = soc_window_top();
    // Like scale_into_soc_window(), a window with no width scales nothing
    const uint64_t span =
        (datalayer.battery_settings.soc_scaling_active && top > bottom) ? (uint32_t)(top - bottom) : 10000u;
    s.full_capacity_cAh = (uint32_t)(rated_cAh * soh_pptt * span / 100000000u);
    s.remaining_cAh =
        std::min(s.full_capacity_cAh, (uint32_t)((uint64_t)s.full_capacity_cAh * agg.reported_soc / 10000u));
  } else {
    s.design_capacity_cAh = scaled_cAh;
    s.full_capacity_cAh = scaled_cAh;
    s.remaining_cAh = wh_to_cAh(agg.reported_remaining_capacity_Wh, agg.voltage_dV);
  }
  s.cycles = datalayer.battery.status.cycle_count;
  s.block2_soc_pct = s.soc_pct;
  s.block2_word28 = 0x0E10;

  s.cell_max_mV = clamp_cell(agg.cell_max_voltage_mV);
  s.cell_min_mV = clamp_cell(agg.cell_min_voltage_mV);
  fill_cells(s);
  s.temp_max_dC = t_max;
  s.temp_min_dC = t_min;

  // HR20 alarm bits: on the G3, bit 2 (over-voltage) drops the charge bound to 0 outside a
  // calibration, and to about 180 W during one; bit 3 (under-voltage) cuts discharge to 10%. Neither
  // faults or latches, but the app shows bit 2 as a BMS over-voltage for as long as it is held. A
  // zero limit alone does less: outside a calibration the G3 still passes about 1 A of charge with
  // HR26 = 0, until its own full block stops it 30 s later, and about 2 A of discharge with HR27 = 0,
  // and during a calibration it treats any limit below 8 A as 8 A.
  // Bits 2 and 3 go out for a voltage cause: the user's charge-voltage ceiling (bit 2), and the
  // safety layer's pack and cell over- and under-voltage events. Those events come with a zero
  // limit, but a forced recovery charge sets a charge limit over it, so they are checked as well.
  const bool fault = datalayer.system.status.system_status == FAULT;
  const bool user_ceiling_reached = datalayer.battery_settings.user_set_voltage_limits_active &&
                                    agg.voltage_dV >= datalayer.battery_settings.max_user_set_charge_voltage_dV;
  const bool over_voltage = user_ceiling_reached || event_raised_on_a_joined_pack(EVENT_BATTERY_OVERVOLTAGE) ||
                            event_raised_on_a_joined_pack(EVENT_CELL_OVER_VOLTAGE);
  const bool under_voltage = event_raised_on_a_joined_pack(EVENT_BATTERY_UNDERVOLTAGE) ||
                             event_raised_on_a_joined_pack(EVENT_CELL_UNDER_VOLTAGE);
  const bool battery_stops_discharge = agg.max_discharge_current_dA == 0;
  // Bit 2 for a voltage cause or a fault only, as on a real GivEnergy BMS. A zero charge limit goes
  // out as HR26 = 0 alone: a BMS that latches full refuses charge until the pack has discharged a
  // little, which can take hours, and bit 2 held that long is a false over-voltage in the app.
  if (over_voltage || fault) {
    s.alarms |= ALARM_FULL;
  }
  // Bit 3 for a zero discharge limit as well, so the G3 draws nothing at all.
  if (under_voltage || fault || battery_stops_discharge) {
    s.alarms |= ALARM_EMPTY;
  }
  return s;
}

#endif  // SMALL_FLASH_DEVICE
