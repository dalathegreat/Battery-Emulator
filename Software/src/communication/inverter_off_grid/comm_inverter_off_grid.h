#ifndef _COMM_INVERTER_OFF_GRID_H_
#define _COMM_INVERTER_OFF_GRID_H_

/* The inverter's off grid signal, read on the inverter_off_grid port of the Unified firmware's
   board config. An inverter with a full backup function drives an output while it runs the house
   off grid, such as the 12 V the Fronius GEN24 puts on IO 0 to lock out the grid contactors, and
   an optocoupler brings that to a GPIO. */

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

#include <stdint.h>

// "Keep battery available when inverter goes off grid", on unless switched off in the settings.
extern bool inverter_off_grid_keep_battery;

/* Raises EVENT_INVERTER_OFF_GRID while the inverter reports running off grid, and clears it when
   the inverter is back on grid. With the setting on, the off grid spell also holds back what would
   take the battery from the house, see inverter_off_grid_takeover(). Takes the debounced signal on
   every pass, so a change of the setting applies on the next one. */
void handle_inverter_off_grid(bool off_grid);

// True while the inverter reports running off grid, whatever the setting.
bool inverter_is_off_grid();

/* True while the inverter is off grid with the setting on. The BMS resets and restarts not started
   on the web page, the BYD Atto 3 balancing cycle and the MQTT discharge limit hold back then, and
   the offgrid behaviour applies whether that setting is ticked or not. */
bool inverter_off_grid_takeover();

/* Debounces the input, its level true while it reports off grid. A new level counts once it has held
   for a second, and the return to on grid only once it has held for the port's return_delay, where
   that is longer. The first level read is taken as it is, so a board starting up during an outage
   reports it at once. */
class OffGridDebounce {
 public:
  bool update(bool level, uint32_t now_ms, uint32_t return_delay_ms);

 private:
  bool first = true;
  bool asserted = false;  // The level that counts
  bool reading = false;   // The level last read
  uint32_t reading_since_ms = 0;
};

#else

// The other boards have no such input, so to them the inverter is never off grid.
inline bool inverter_is_off_grid() {
  return false;
}
inline bool inverter_off_grid_takeover() {
  return false;
}

#endif  // HW_UNIFIED_S3 || UNIT_TEST

#ifdef HW_UNIFIED_S3
// Claims and sets up the input the board config enables. Call once the config has loaded.
void init_inverter_off_grid();

// Reads and debounces the input, then handles it. Call every 10 ms.
void monitor_inverter_off_grid();
#endif  // HW_UNIFIED_S3

#endif  // _COMM_INVERTER_OFF_GRID_H_
