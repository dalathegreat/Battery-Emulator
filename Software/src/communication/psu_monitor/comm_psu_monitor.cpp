#include "comm_psu_monitor.h"

// The ports this reads exist in the Unified firmware only. The host tests build the logic as well.
#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

#include "../../devboard/safety/safety.h"
#include "../../devboard/utils/events.h"
#include "../../devboard/utils/logging.h"

bool psu_pause_on_battery_low = true;

static PsuSignals last_signals;

/* Pausing for the supply is level-triggered: whenever the condition holds and nothing has the
   battery paused, it pauses. Resuming is not: it lifts only the pause it asked for, and only
   while that pause is still its own. A pause anyone else requests on top - a user, MQTT, an
   equipment stop, a BMS reset - takes it over, so mains coming back cannot cut short a stop or a
   reset in progress, and whoever paused resumes. If they resume while the supply is still failing,
   the next pass pauses again. */
static bool paused_for_supply = false;
static uint32_t own_pause_request = 0;  // battery_pause_requests() right after our pause

const PsuSignals& psu_signals() {
  return last_signals;
}

// Active while the condition holds, raised again if events were cleared meanwhile.
static void follow_event(EVENTS_ENUM_TYPE event, bool active) {
  if (!active) {
    clear_event(event);
  } else if (get_event_pointer(event)->state != EVENT_STATE_ACTIVE) {
    set_event(event, 0);
  }
}

void handle_psu_signals(const PsuSignals& signals) {
  const bool ac_fault = signals.has_ac_ok && !signals.ac_ok;
  const bool battery_low = signals.has_bat_low && signals.bat_low;

  // Raising an event logs its message, clearing one does not, so say when the supply recovers
  if (!ac_fault && last_signals.has_ac_ok && !last_signals.ac_ok) {
    LOG_SET_NEXT_SEVERITY(5);  // notice
    logging.println("Power supply: AC mains is back");
  }
  if (!battery_low && last_signals.has_bat_low && last_signals.bat_low) {
    LOG_SET_NEXT_SEVERITY(5);  // notice
    logging.println("Power supply: backup battery no longer low");
  }
  last_signals = signals;

  follow_event(EVENT_SUPPLY_AC_FAULT, ac_fault);
  follow_event(EVENT_SUPPLY_BATTERY_LOW, battery_low);

  // Without an AC OK input there is no telling whether mains is there, so the battery decides alone
  const bool failing = battery_low && (ac_fault || !signals.has_ac_ok);
  const bool recovered = signals.has_ac_ok ? !ac_fault : !battery_low;

  if (paused_for_supply) {
    if (!emulator_pause_request_ON || battery_pause_requests() != own_pause_request) {
      paused_for_supply = false;  // Resumed or paused again by someone else since, theirs to resume
    } else if (recovered || !psu_pause_on_battery_low) {
      LOG_SET_NEXT_SEVERITY(5);  // notice
      logging.println(recovered ? "Power supply: resuming charge/discharge"
                                : "Power supply: pause on low battery switched off, resuming charge/discharge");
      setBatteryPause(false, false, EquipmentStop::UNCHANGED, false);
      paused_for_supply = false;
    }
  }

  if (!paused_for_supply && failing && psu_pause_on_battery_low && !emulator_pause_request_ON) {
    LOG_SET_NEXT_SEVERITY(4);  // warning
    logging.println(signals.has_ac_ok ? "Power supply: backup battery low without AC mains, pausing charge/discharge"
                                      : "Power supply: backup battery low, pausing charge/discharge");
    // As a BMS reset does: zero the allowed currents, keep CAN running, store nothing
    setBatteryPause(true, false, EquipmentStop::UNCHANGED, false);
    paused_for_supply = true;
    own_pause_request = battery_pause_requests();
  }
}

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#ifdef HW_UNIFIED_S3

#include <Arduino.h>
#include "../../devboard/hal/board_config.h"
#include "../../devboard/hal/hal.h"
#include "../../devboard/hal/io_pins.h"

/* How long a new level has to hold before it counts. Rides out contact bounce and the mains
   flickers the supply itself bridges, and is nothing against the minutes a backup battery lasts
   once it reads low. */
static const uint32_t PSU_SIGNAL_SETTLE_MS = 1000;

struct PsuDebounce {
  const PsuInput* input = nullptr;  // nullptr: the board has no such port
  bool first = true;                // not read yet
  bool asserted = false;            // the level that counts
  bool reading = false;             // the level last read
  uint32_t reading_since_ms = 0;
};

static PsuDebounce ac_ok_debounce;
static PsuDebounce bat_low_debounce;

static void init_input(PsuDebounce& debounce, const PsuInput& input, const char* name) {
  if (input.pin == GPIO_NUM_NC || !esp32hal->alloc_pins(name, input.pin)) {
    return;
  }
  io_pin_mode(input.pin, input.pull);
  debounce.input = &input;
}

void init_psu_monitor() {
  init_input(ac_ok_debounce, board_config.psu_ac_ok, "Power supply AC OK");
  init_input(bat_low_debounce, board_config.psu_bat_low, "Power supply Bat. Low");
}

// The first read is taken as it is, so a board starting up during an outage reports it at once. Returns false without
// an input, and while it is on a GPIO expander that has not answered yet.
static bool debounce_input(PsuDebounce& debounce, uint32_t now) {
  if (debounce.input == nullptr || !io_settled(debounce.input->pin)) {
    return false;
  }
  const bool asserted = (io_read(debounce.input->pin) == LOW) == debounce.input->active_low;
  if (debounce.first || asserted != debounce.reading) {
    debounce.reading = asserted;
    debounce.reading_since_ms = now;
  }
  if (debounce.first || now - debounce.reading_since_ms >= PSU_SIGNAL_SETTLE_MS) {
    debounce.asserted = debounce.reading;
  }
  debounce.first = false;
  return true;
}

void monitor_psu() {
  if (ac_ok_debounce.input == nullptr && bat_low_debounce.input == nullptr) {
    return;
  }
  const uint32_t now = millis();
  PsuSignals signals;
  signals.has_ac_ok = debounce_input(ac_ok_debounce, now);
  signals.has_bat_low = debounce_input(bat_low_debounce, now);
  signals.ac_ok = !signals.has_ac_ok || ac_ok_debounce.asserted;
  signals.bat_low = signals.has_bat_low && bat_low_debounce.asserted;
  handle_psu_signals(signals);
}

#endif  // HW_UNIFIED_S3
