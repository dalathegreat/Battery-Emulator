#include "comm_inverter_off_grid.h"

// The port this reads exists in the Unified firmware only. The host tests build the logic as well.
#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

#include "../../devboard/utils/events.h"
#include "../../devboard/utils/logging.h"

bool inverter_off_grid_keep_battery = true;

static bool off_grid = false;  // The signal handle_inverter_off_grid() was last given
static bool takeover = false;  // Off grid with the setting on, as the event levels last saw it

bool inverter_is_off_grid() {
  return off_grid;
}

bool inverter_off_grid_takeover() {
  return takeover;
}

void handle_inverter_off_grid(bool signal) {
  // Taken before the event is raised, so its message and the levels already read the new state
  const bool takeover_now = signal && inverter_off_grid_keep_battery;
  const bool takeover_changed = takeover_now != takeover;
  takeover = takeover_now;

  if (signal) {
    // Active while the inverter is off grid, raised again if the events were cleared meanwhile
    if (get_event_pointer(EVENT_INVERTER_OFF_GRID)->state != EVENT_STATE_ACTIVE) {
      set_event(EVENT_INVERTER_OFF_GRID, 0);
    }
  } else {
    if (off_grid) {
      // Raising an event logs its message, clearing one does not
      LOG_SET_NEXT_SEVERITY(5);  // notice
      logging.println("Inverter back on grid");
    }
    clear_event(EVENT_INVERTER_OFF_GRID);
  }
  off_grid = signal;

  /* "Inverter run entirely offgrid" counts an inverter going missing as a warning rather than an
     error. While the takeover holds that applies whatever the setting, so the events already
     active are counted again, both ways. With the setting ticked nothing changes when the
     inverter is back on grid: the takeover only ever adds to it. */
  if (takeover_changed) {
    refresh_event_level();
  }
}

/* How long a new level has to hold before it counts. Rides out contact bounce and the coil of the
   locking relay switching beside the optocoupler, and is nothing against how long an inverter
   runs off grid. */
static const uint32_t OFF_GRID_SETTLE_MS = 1000;

bool OffGridDebounce::update(bool level, uint32_t now_ms, uint32_t return_delay_ms) {
  if (first || level != reading) {
    reading = level;
    reading_since_ms = now_ms;
  }
  const bool returning = asserted && !reading;
  const uint32_t settle_ms = returning && return_delay_ms > OFF_GRID_SETTLE_MS ? return_delay_ms : OFF_GRID_SETTLE_MS;
  if (first || now_ms - reading_since_ms >= settle_ms) {
    asserted = reading;
  }
  first = false;
  return asserted;
}

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#ifdef HW_UNIFIED_S3

#include <Arduino.h>
#include "../../devboard/hal/board_config.h"
#include "../../devboard/hal/hal.h"
#include "../../devboard/hal/io_pins.h"

static bool input_ready = false;
static OffGridDebounce debounce;

void init_inverter_off_grid() {
  const gpio_num_t pin = board_config.inverter_off_grid;
  if (pin == GPIO_NUM_NC || !esp32hal->alloc_pins("Inverter off grid", pin)) {
    return;
  }
  io_pin_mode(pin, board_config.inverter_off_grid_pull);
  input_ready = true;
}

void monitor_inverter_off_grid() {
  if (!input_ready || !io_settled(board_config.inverter_off_grid)) {
    return;
  }
  const bool level = (io_read(board_config.inverter_off_grid) == LOW) == board_config.inverter_off_grid_active_low;
  handle_inverter_off_grid(debounce.update(level, millis(), board_config.inverter_off_grid_return_delay_s * 1000UL));
}

#endif  // HW_UNIFIED_S3
