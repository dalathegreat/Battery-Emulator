#include "tesla_lfp_soc100.h"
#include <algorithm>
#include "../../battery/BATTERIES.h"
#include "../../communication/inverter_off_grid/comm_inverter_off_grid.h"
#include "../../communication/nvm/comm_nvm.h"
#include "../../datalayer/battery_aggregate.h"
#include "../../datalayer/datalayer.h"
#include "../../datalayer/datalayer_extended.h"
#include "../utils/events.h"
#include "../utils/logging.h"
#include "../utils/millis64.h"
#include "../utils/system_clock.h"
#include "safety.h"

using State = TeslaLfpSoc100State;
using Result = TeslaLfpCheckResult;

bool user_selected_tesla_lfp_balancing_soc100 = false;
bool user_selected_tesla_lfp_balancing_resume = false;
uint8_t user_selected_tesla_lfp_balancing_delta_mV = 10;
uint8_t user_selected_tesla_lfp_balancing_hours = 0;
uint8_t tesla_lfp_balancing_rearm = 0;
TeslaLfpBalancingHistory tesla_lfp_balancing_history = {};
static TeslaLfpBalancingHistory& history = tesla_lfp_balancing_history;

static const uint32_t MINUTE = 60000;
static const uint32_t HOUR = 60 * MINUTE;
static const int32_t FULL_CHARGE_PPTT = 9500;
static const int32_t MIN_BLEED_S = 1800;     // Bleed time that is worth opening the contactors for
static const uint16_t LARGE_DELTA_MV = 100;  // Heavily imbalanced
static const int16_t MOVE_CURRENT_DA = 10;   // The contactors only move below 1.0 A
static const int16_t REST_CURRENT_DA = 5;    // The BMS updates its bleed time below 0.5 A

// All packs in use together
struct Packs {
  int32_t soc_pptt = -1;    // Highest SOC, -1 = no pack heard from yet
  bool state_known = true;  // Every BMS has told lately if it is bleeding
  bool bms_tells = true;    // And the time it needs. Older battery software does not
  bool bleeding = false;    // At least one
  int32_t needed_s = 0;     // Longest bleed time still needed
  uint16_t delta_mV = 0;    // Largest cell delta
  int16_t current_dA = 0;   // Highest current in either direction
  bool cell_limit = false;  // Charging is stopped by a voltage limit, the same conditions as in safety.cpp
  bool pack_limit = false;
  bool balanced = true;  // Every cell delta is small enough. It is always small on the flat voltage curve below 3.45 V
};
static Packs packs;

static State state = State::WaitingForRearm;
static bool own_run = false;        // Started by this feature
static bool may_close = false;      // It has paused and opened, and nobody else asked for either since
static bool low_charge = false;     // Check: started below 95 % SOC
static uint8_t check_below = 0;     // Check: cancelled below this SOC in %
static uint32_t started_ms = 0;     // Of the check, the opening, or the open contactors
static uint32_t steady_ms = 0;      // Check: the bleed time has not changed since, at rest
static uint32_t not_high_ms = 0;    // Check: last time it was no reason to open the contactors
static int32_t first_needed_s = 0;  // Check: the value at the start, it can be hours old. -1 = not known yet
static int32_t last_needed_s = 0;
static bool needed_is_new = false;   // It has changed since the start
static bool low_was_steady = false;  // And has been steady, but too low
static int32_t deciding_s = 0;       // The bleed time that opens the contactors, 0 = the cell delta does
static uint32_t current_ms = 0;      // Last current that is too high to open, or contactors not closed yet
static uint32_t unbalanced_ms = 0;   // Balancing: last time a cell delta was too large
static uint32_t needed_ms = 0;       // Last time the BMS needed more time, or did not tell
static uint32_t bleeding_ms = 0;     // Last time it was bleeding, or did not tell
static uint32_t state_ms = 0;        // Last time it told if it is bleeding
static bool bleeding_seen = false;
static uint16_t bleeding_start_mV = 0;
static bool last_not_started = false;  // The last run ended without any bleeding
static const char* charge_stop = "";   // What has started the check
static uint32_t check_uptime_s = 0;    // Of the last check, and the end of the last run. 0 = before the last restart
static uint32_t run_uptime_s = 0;
static bool unsaved = false;  // The last check or run waits for the clock

bool tesla_lfp_soc100_active() {
  return user_selected_tesla_lfp_balancing_soc100 && tesla_lfp_cells() != 0;
}

// The house has no other source: always, by the setting, or as long as the inverter reports running off grid
static bool only_by_hand() {
  return user_selected_inverter_offgrid || inverter_off_grid_takeover();
}

static uint16_t cell_delta_mV(const DATALAYER_BATTERY_STATUS_TYPE& status) {
  // The SOC is 0 until the first frame
  return status.CAN_battery_still_alive == 0 || status.real_soc == 0
             ? 0
             : std::max(0, status.cell_max_voltage_mV - status.cell_min_voltage_mV);
}

static Packs read_packs() {
  Packs all;
  for (const DATALAYER_BATTERY_TYPE* pack : {&datalayer.battery, &datalayer.battery2}) {
    const auto& status = pack->status;
    all.current_dA = std::max<int16_t>(all.current_dA, abs(pack_current_dA(status)));
    if (pack == &datalayer.battery2 && !battery2) {
      break;
    }
    all.state_known &= status.balancing_status != BALANCING_STATUS_UNKNOWN;
    all.bms_tells &= all.state_known && status.balancing_time_s >= 0;
    all.bleeding |= status.balancing_status == BALANCING_STATUS_ACTIVE;
    all.needed_s = std::max(all.needed_s, status.balancing_time_s);
    if (status.CAN_battery_still_alive == 0 || status.real_soc == 0) {  // The SOC is 0 until the first frame
      all.balanced = false;
      continue;
    }
    const uint16_t delta_mV = cell_delta_mV(status);
    all.soc_pptt = std::max<int32_t>(all.soc_pptt, status.real_soc);
    all.delta_mV = std::max(all.delta_mV, delta_mV);
    all.cell_limit |= status.cell_max_voltage_mV >= pack->info.max_cell_voltage_mV;
    all.pack_limit |= status.voltage_dV > pack->info.max_design_voltage_dV;
    all.balanced &= delta_mV <= user_selected_tesla_lfp_balancing_delta_mV && status.cell_min_voltage_mV >= 3450;
  }
  return all;
}

// On the events page, with the cell delta as data. Cleared at once: the main page tells the state
static void log_event(EVENTS_ENUM_TYPE event, uint16_t delta_mV) {
  clear_event(event);  // Can still be active after "Manual LFP balancing"
  set_event(event, delta_mV);
  clear_event(event);
}

// The start and the end exist for each pack
static void log_pack_event(EVENTS_ENUM_TYPE event) {
  log_event(event, cell_delta_mV(datalayer.battery.status));
  if (battery2) {
    log_event((EVENTS_ENUM_TYPE)(event + 1), cell_delta_mV(datalayer.battery2.status));
  }
}

// Somebody has to look at these first: any error, or a warning about something the closing depends on
static bool closing_blocked_by_event() {
  for (int i = 0; i < EVENT_NOF_EVENTS; i++) {
    const EVENTS_STATE_TYPE event_state = get_event_pointer((EVENTS_ENUM_TYPE)i)->state;
    bool blocks = get_event_level((EVENTS_ENUM_TYPE)i) == EVENT_LEVEL_ERROR && i != EVENT_EQUIPMENT_STOP;
    for (int first : {EVENT_12V_LOW, EVENT_CONTACTOR_WELDED, EVENT_BATTERY_FUSE}) {  // Each for up to 3 packs
      blocks |= i >= first && i < first + 3;
    }
    if (blocks && (event_state == EVENT_STATE_ACTIVE || event_state == EVENT_STATE_ACTIVE_LATCHED)) {
      return true;
    }
  }
  return false;
}

// The BMS reports a failed bleed circuit, BMS_a131
static bool bleed_circuit_fault() {
  return datalayer_extended.tesla.BMS_alertMatrixActive[63] || datalayer_extended.tesla_2.BMS_alertMatrixActive[63];
}

void tesla_lfp_soc100_note_pause_request() {
  may_close = false;
}

// The same as the buttons on the main page. The request of this feature itself does not cancel the closing
static void pause_and(EquipmentStop stop) {
  const bool keep = may_close;
  setBatteryPause(true, false, stop);
  may_close = keep;
}

static uint32_t uptime_s() {
  return millis64() / 1000;
}

static void remember_check(Result result) {
  history.result = result;
  check_uptime_s = uptime_s();
  unsaved = true;
}

// Only once for a check: the first call decides
static void remember_run(bool finished, Result without_bleeding = Result::NotStarted) {
  if (history.result != Result::Needed) {
    return;
  }
  finished |= packs.balanced;
  if (bleeding_seen) {
    history.result = finished ? Result::Balanced : Result::NotFinished;
    history.run_start_mV = bleeding_start_mV;
    history.run_end_mV = packs.delta_mV;
    run_uptime_s = uptime_s();
  } else {
    // When the BMS has not told since the opening if it is bleeding, only the cell delta is known
    history.result = !finished ? without_bleeding : state_ms == started_ms ? Result::Balanced : Result::NotNeeded;
  }
  unsaved = true;
}

// Without a clock the time is not known after a restart, so there is nothing to store
static void save_when_clock_valid() {
  if (!unsaved || !clock_valid) {
    return;
  }
  const uint32_t start_utc_s = clock_utc_s() - uptime_s();
  history.check_utc_s = check_uptime_s ? start_utc_s + check_uptime_s : history.check_utc_s;
  history.run_end_utc_s = run_uptime_s ? start_utc_s + run_uptime_s : history.run_end_utc_s;
  unsaved = false;
  store_settings_tesla_lfp_balancing_history();
}

static void set_rearm(uint8_t percent) {
  if (tesla_lfp_balancing_rearm != percent) {
    tesla_lfp_balancing_rearm = percent;
    store_settings_tesla_lfp_balancing_rearm();
  }
}

// No longer a full charge: the SOC has dropped by 4 %, and below 95 %
static uint8_t discharged_below() {
  return packs.soc_pptt < 0 ? 95 : std::clamp<int32_t>(packs.soc_pptt / 100 - 4, 1, 95);
}

// Contactors opened by the user at a low SOC are no run
static void note_run() {
  if (own_run || packs.soc_pptt < 0 || packs.soc_pptt >= FULL_CHARGE_PPTT) {
    set_rearm(discharged_below());
  }
}

static void end_run() {
  note_run();
  remember_run(false);
  may_close = false;
  state = State::WaitingForRearm;
}

// Back to normal use, unless somebody else has asked for a pause or a stop
static void end_pause() {
  if (may_close && emulator_pause_request_ON) {
    setBatteryPause(false, false, EquipmentStop::UNCHANGED);
  }
  end_run();
}

static void start_check(uint32_t now) {
  charge_stop = packs.soc_pptt >= 10000 ? "SOC 100% reached, checking for up to 30 min if it is needed"
                : packs.cell_limit      ? "cell limit reached, pulsing allowed for up to 30 min"
                                        : "battery voltage limit reached, pulsing allowed for up to 30 min";
  started_ms = steady_ms = now;
  check_below = discharged_below();
  low_charge = packs.soc_pptt < FULL_CHARGE_PPTT;
  first_needed_s = -1;
  needed_is_new = low_was_steady = false;
  own_run = true;
  state = State::Pulsing;
}

static void start_opening(uint32_t now, int32_t needed_s) {
  started_ms = now;
  deciding_s = needed_s;
  may_close = true;
  bleeding_seen = false;
  remember_check(Result::Needed);
  state = State::WaitingForPause;
}

static void start_balancing(uint32_t now) {
  note_run();
  started_ms = unbalanced_ms = needed_ms = bleeding_ms = state_ms = now;
  bleeding_seen = last_not_started = false;
  state = State::Balancing;
}

static void not_needed() {
  note_run();
  remember_check(Result::NotNeeded);
  state = State::NotNeeded;
}

// The BMS does not update the bleed time while a current flows, so it only counts when it is new since the start of the
// check. High in two reports, they come every 30 s: open. It sinks while the contactors stay closed, although the need is
// the same. A low value can still rise, so it has 30 minutes, and 15 more while it moves. In a heavily imbalanced pack it
// may not change at all: it stays at the highest value, or the BMS cannot tell yet. There the cell delta decides, as it
// does with older battery software
static void update_check(uint32_t now) {
  if (!packs.bms_tells || packs.needed_s != last_needed_s || packs.current_dA >= REST_CURRENT_DA) {
    steady_ms = now;
  }
  if (packs.bms_tells) {
    last_needed_s = packs.needed_s;
    first_needed_s = first_needed_s < 0 ? packs.needed_s : first_needed_s;
    needed_is_new |= packs.needed_s != first_needed_s;
  }
  const uint32_t checked_ms = now - started_ms;
  const bool steady = now - steady_ms >= 3 * MINUTE;
  const bool large_delta = packs.delta_mV >= LARGE_DELTA_MV;
  const bool high =
      packs.bms_tells && packs.needed_s >= MIN_BLEED_S && !packs.balanced && (needed_is_new || (steady && large_delta));
  if (high) {
    if (now - not_high_ms >= 45000) {
      start_opening(now, packs.needed_s);
    }
    return;
  }
  not_high_ms = now;
  low_was_steady |= needed_is_new && steady;
  if (checked_ms < 30 * MINUTE) {
    return;
  }
  if (packs.bms_tells && (needed_is_new || (steady && packs.needed_s < MIN_BLEED_S && !large_delta))) {
    if (steady || (checked_ms >= 45 * MINUTE && low_was_steady)) {
      not_needed();
    } else if (checked_ms >= 45 * MINUTE) {
      state = State::Armed;  // Too low, but still moving: check again at the next stop
    }
  } else if (checked_ms >= 33 * MINUTE) {
    if (!low_charge && (large_delta || (!packs.bms_tells && packs.delta_mV >= 50))) {
      start_opening(now, 0);
    } else if (!low_charge && first_needed_s < 0 && packs.needed_s < MIN_BLEED_S &&
               packs.current_dA < REST_CURRENT_DA) {
      not_needed();  // The BMS has not told any time, and the cell delta is small
    } else {
      state = State::Armed;  // Nothing known, for example with a current: check again at the next stop
    }
  }
}

static uint32_t left_ms(uint32_t hours, uint32_t passed_ms) {
  return hours * HOUR - std::min(hours * HOUR, passed_ms);
}

// Time until the contactors are closed, however far the balancing is: at once when the inverter goes off grid, after the
// hours the user has set, or 12 hours after the last word of a silent BMS. UINT32_MAX = only when it has ended
static uint32_t closing_in_ms(uint32_t now) {
  const uint32_t hours = user_selected_tesla_lfp_balancing_hours;
  if (!may_close || !user_selected_tesla_lfp_balancing_resume) {
    return UINT32_MAX;
  } else if (only_by_hand()) {
    return 0;
  } else if (hours == 0 && packs.state_known) {
    return UINT32_MAX;
  }
  return hours != 0 ? left_ms(hours, now - started_ms) : left_ms(12, now - state_ms);
}

// The same as the "Close Contactors" button, but the pause stays on until they are closed. Decided once: an error that
// clears later must not close the contactors at an unexpected time
static bool close_contactors(uint32_t now) {
  may_close = may_close && user_selected_tesla_lfp_balancing_resume && emulator_pause_request_ON &&
              packs.current_dA < MOVE_CURRENT_DA && !bleed_circuit_fault() && !closing_blocked_by_event();
  if (may_close) {
    pause_and(EquipmentStop::RESUME);
    current_ms = now;
    state = State::Closing;
  } else if (user_selected_tesla_lfp_balancing_resume) {
    log_event(EVENT_BALANCING_NOT_CLOSED, packs.delta_mV);
  }
  return may_close;
}

// Contactors open: follow the BMS until it is done, or the cell delta is small enough
static void update_balancing(uint32_t now) {
  if (packs.state_known) {
    state_ms = now;
  } else {
    bleeding_ms = now;  // It may well be bleeding
  }
  if (packs.bleeding) {
    if (!bleeding_seen) {
      log_pack_event(EVENT_BALANCING_START);
      bleeding_start_mV = packs.delta_mV;
      if (history.result != Result::Needed && packs.soc_pptt >= FULL_CHARGE_PPTT) {
        remember_check(Result::Needed);  // Opened by the user at full charge
      }
    }
    bleeding_seen = true;
    bleeding_ms = now;
    if (state != State::Finished) {
      state = State::Balancing;
    }
  }
  const bool nothing_needed = packs.bms_tells && packs.needed_s == 0;
  if (!nothing_needed) {
    needed_ms = now;
  }
  if (!packs.balanced) {
    unbalanced_ms = now;
  }
  const uint32_t quiet_ms = now - bleeding_ms;  // The BMS rests 5 min between its 16 min bleed periods

  // Not started: a rest of 4 hours. In one pack the BMS corrected its SOC to 100 % after 3 h 40 min
  if (state == State::NotStarted && may_close &&
      (closing_in_ms(now) == 0 || (packs.state_known && now - started_ms >= 4 * HOUR))) {
    last_not_started = close_contactors(now);
  } else if (state != State::Balancing) {
    return;
  } else if (closing_in_ms(now) == 0) {  // Goes on at the next full charge
    if (close_contactors(now)) {
      if (bleeding_seen) {
        log_pack_event(EVENT_BALANCING_END);
      }
      remember_run(false, Result::NotFinished);
    }
  } else if (now - unbalanced_ms >= 5 * MINUTE || (nothing_needed && quiet_ms >= (bleeding_seen ? 6 : 10) * MINUTE) ||
             (bleeding_seen && (now - needed_ms > HOUR || (!packs.bms_tells && quiet_ms >= HOUR)))) {
    if (bleeding_seen) {
      log_pack_event(EVENT_BALANCING_END);
    }
    remember_run(true);
    state = State::Finished;
    close_contactors(now);
  } else if (!bleeding_seen && quiet_ms >= 10 * MINUTE) {
    state = State::NotStarted;
    log_event(EVENT_BALANCING_NOT_STARTED, packs.delta_mV);
  } else if (bleeding_seen && quiet_ms >= HOUR) {
    state = State::Stopped;
    log_event(EVENT_BALANCING_STOPPED_EARLY, packs.delta_mV);
    close_contactors(now);
  }
}

void update_tesla_lfp_soc100(uint32_t now) {
  packs = read_packs();
  const bool open = datalayer.system.info.equipment_stop_active;
  const bool manual = datalayer.battery_settings.user_requests_balancing;  // "Manual LFP balancing" keeps them closed
  // A run lower down does not take the place of the one at full charge
  if (packs.soc_pptt >= std::max<int32_t>(FULL_CHARGE_PPTT, tesla_lfp_balancing_rearm * 100 + 900) ||
      (packs.soc_pptt >= 0 && packs.soc_pptt < tesla_lfp_balancing_rearm * 100)) {
    set_rearm(0);
  }
  save_when_clock_valid();
  if (!tesla_lfp_soc100_active()) {
    if (state == State::WaitingForOpen || state == State::Closing) {
      end_pause();  // Switched off in between
    }
    remember_run(false);
    state = State::WaitingForRearm;
    return;
  }

  const State before = state;
  switch (state) {
    case State::WaitingForRearm:
      if (open && packs.bleeding) {  // Opened by the user, or a reboot while balancing: only show the progress
        own_run = may_close = false;
        start_balancing(now);
      } else if (packs.soc_pptt >= 0 && tesla_lfp_balancing_rearm == 0) {
        state = State::Armed;
      }
      break;

    case State::Armed:
      own_run = false;
      if (open) {
        if (packs.soc_pptt >= FULL_CHARGE_PPTT) {
          end_run();  // No check straight after the user has closed them
        }
      } else if (!manual && !only_by_hand() &&
                 (packs.soc_pptt >= 10000 || (packs.soc_pptt >= 5000 && (packs.cell_limit || packs.pack_limit)))) {
        start_check(now);
      }
      break;

    case State::Pulsing:
      if (open) {
        end_run();
      } else if (manual || only_by_hand() || (packs.soc_pptt >= 0 && packs.soc_pptt < check_below * 100)) {
        state = State::Armed;
      } else {
        update_check(now);
      }
      break;

    case State::NotNeeded:
      if (open) {
        end_run();
      } else if (tesla_lfp_balancing_rearm == 0) {
        state = State::Armed;
      }
      break;

    case State::WaitingForPause:
      if (only_by_hand()) {
        end_run();
      } else if (now - started_ms >= 5000) {
        may_close = may_close && !emulator_pause_request_ON;  // The pause of somebody else is not ours to end
        if (!emulator_pause_request_ON) {
          pause_and(EquipmentStop::UNCHANGED);
        }
        current_ms = now;
        state = State::WaitingForOpen;
      }
      break;

    case State::WaitingForOpen:
      if (packs.current_dA >= MOVE_CURRENT_DA) {
        current_ms = now;
      }
      if (open) {  // By somebody else
        may_close = false;
        start_balancing(now);
      } else if (!emulator_pause_request_ON) {  // The user wants to use the battery
        end_run();
      } else if (only_by_hand()) {
        end_pause();
      } else if (now - started_ms >= 20000 && now - current_ms >= 3000) {
        pause_and(EquipmentStop::STOP);
        start_balancing(now);
      } else if (now - started_ms >= 5 * MINUTE) {
        end_pause();
        log_event(EVENT_BALANCING_CANCELLED, packs.delta_mV);
      }
      break;

    case State::Closing:
      if (open || !may_close || !emulator_pause_request_ON) {  // The user has pressed a button and decides from here
        end_run();
      } else if (!datalayer.system.status.dc_bus_live) {
        current_ms = now;
      } else if (now - current_ms >= 5000) {
        end_pause();
      }
      break;

    default:  // Contactors open
      if (open) {
        update_balancing(now);
      } else {  // Closed by the user
        if (state == State::Balancing && bleeding_seen) {
          log_pack_event(EVENT_BALANCING_END);
        }
        end_run();
      }
      break;
  }
  if (state != before) {
    logging.println(get_tesla_lfp_soc100_status_text().c_str());  // The same as on the main page
  }
}

TeslaLfpSoc100State get_tesla_lfp_soc100_state() {
  return state;
}

bool tesla_lfp_soc100_warning() {
  return state == State::NotStarted || (last_not_started && (state == State::WaitingForRearm || state == State::Armed));
}

// The BMS counts the time per cell. One cell is bled about 3/8 of the time: every other second for 16 min, then 5 min rest
static uint32_t clock_time_ms(int32_t bleed_s) {
  return (uint32_t)bleed_s * 8000 / 3;
}

static std::string clock_time(int32_t bleed_s) {
  const uint32_t minutes = clock_time_ms(bleed_s) / MINUTE;
  return bleed_s == UINT16_MAX ? "more than 48 h"  // The BMS cannot send more
         : minutes >= 58       ? "about " + std::to_string((minutes + 30) / 60) + " h"
                               : "about " + std::to_string(minutes < 5 ? 5 : (minutes + 2) / 5 * 5) + " min";
}

static std::string closing_text(uint32_t left_ms) {
  return "contactors close in " + std::to_string(left_ms / HOUR) + " h " + std::to_string(left_ms % HOUR / MINUTE) +
         " min";
}

std::string get_tesla_lfp_soc100_status_text() {
  const uint32_t now = millis();
  const uint32_t closing_ms = closing_in_ms(now);
  const std::string closing = closing_ms == UINT32_MAX ? "" : ", " + closing_text(closing_ms);
  switch (state) {
    case State::WaitingForRearm:
    case State::Armed:
      if (only_by_hand()) {
        return "Balancing: only by hand, inverter is offgrid";
      }
      return std::string(last_not_started            ? "Balancing: did not start last time. Next try"
                         : tesla_lfp_balancing_rearm ? "Balancing: next check"
                                                     : "Balancing: waiting for full charge") +
             (tesla_lfp_balancing_rearm ? " after the SOC has been below " + std::to_string(tesla_lfp_balancing_rearm) +
                                              "%" + (tesla_lfp_balancing_rearm <= 91 ? ", or at full charge" : "")
              : last_not_started        ? " at full charge"
                                        : "");
    case State::Pulsing:
      return std::string("Balancing: ") + (now - started_ms < 30 * MINUTE ? charge_stop
                                           : packs.bms_tells ? "waiting for the bleed time estimate of the battery"
                                                             : "checking if it is needed");
    case State::NotNeeded:
      return "Balancing: not needed";
    case State::WaitingForPause:
    case State::WaitingForOpen:
      return deciding_s > 0 ? "Balancing needed, " + clock_time(deciding_s) + ". Opening contactors"
                            : "Balancing: opening contactors";
    case State::Balancing:
      if (!bleeding_seen) {
        return packs.state_known ? "Balancing: waiting for the battery to start"
               : closing.empty() ? "Balancing: contactors open, no balancing data from the battery"
                                 : "Balancing: no balancing data from the battery" + closing;
      }
      return !packs.bms_tells                                       ? "Balancing: active" + closing
             : packs.needed_s == 0 || now - unbalanced_ms >= MINUTE ? "Balancing: active, almost done"
             : closing_ms < clock_time_ms(packs.needed_s)
                 ? "Balancing: active" + closing
                 : "Balancing: active, " + clock_time(packs.needed_s) + " left";
    case State::NotStarted:
      return "Balancing: did not start. " +
             (bleed_circuit_fault() ? "The battery reports a bleed circuit fault (BMS_a131)"
              : may_close && user_selected_tesla_lfp_balancing_resume
                  ? "BMS is resting, " + closing_text(packs.state_known
                                                          ? std::min(left_ms(4, now - started_ms), closing_ms)
                                                          : closing_ms)
                  : "Let the BMS rest or do SOC Reset, then re-charge");
    case State::Finished:
    case State::Stopped:
      return std::string("Balancing: ") + (state == State::Finished ? "finished" : "stopped before it was finished") +
             (closing_blocked_by_event() ? ". Check the events before you close the contactors"
                                         : ". You can close the contactors");
    case State::Closing:
      return "Balancing: closing contactors";
  }
  return "";
}

// "3 d 18 h ago, 32 to 10 mV". By the uptime, or by the clock when it was before the last restart
static std::string ago(uint32_t then_uptime_s, uint32_t then_utc_s, const char* never, const std::string& result) {
  if (!tesla_lfp_soc100_active() || (then_uptime_s == 0 && then_utc_s == 0 && !clock_valid)) {
    return "";  // Without a clock a restart may have lost it
  } else if (then_uptime_s == 0 && (then_utc_s == 0 || !clock_valid)) {
    return then_utc_s == 0 ? never : "waiting for the time from the inverter";
  }
  const uint32_t then_s = then_uptime_s != 0 ? then_uptime_s : then_utc_s;
  const uint32_t now_s = then_uptime_s != 0 ? uptime_s() : clock_utc_s();
  const uint32_t minutes = now_s > then_s ? (now_s - then_s) / 60 : 0;
  const uint32_t hours = minutes / 60;
  return (hours < 24 ? std::to_string(hours) + " h " + std::to_string(minutes % 60) + " min ago, "
                     : std::to_string(hours / 24) + " d " + std::to_string(hours % 24) + " h ago, ") +
         result;
}

std::string get_tesla_lfp_last_balanced_text() {
  if (state == State::Balancing && bleeding_seen && history.result == Result::Needed) {
    return "running now, from " + std::to_string(bleeding_start_mV) + "&nbsp;mV";
  }
  return ago(run_uptime_s, history.run_end_utc_s, "no run yet",
             std::to_string(history.run_start_mV) + "&nbsp;to&nbsp;" + std::to_string(history.run_end_mV) + "&nbsp;mV");
}

std::string get_tesla_lfp_last_check_text() {
  static const char* const RESULTS[] = {
      "", "needed", "not&nbsp;needed", "balanced", "not&nbsp;finished", "did&nbsp;not&nbsp;start"};
  return ago(check_uptime_s, history.check_utc_s, "no check yet", RESULTS[(uint32_t)history.result % 6]);
}

void reset_tesla_lfp_soc100() {
  state = State::WaitingForRearm;
  own_run = may_close = bleeding_seen = last_not_started = needed_is_new = low_was_steady = unsaved = false;
  deciding_s = check_uptime_s = run_uptime_s = 0;
  last_needed_s = 0;
}
