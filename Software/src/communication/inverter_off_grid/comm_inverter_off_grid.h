#ifndef _COMM_INVERTER_OFF_GRID_H_
#define _COMM_INVERTER_OFF_GRID_H_

/* The inverter's off grid signal, read on the inverter_off_grid port of the Unified firmware's
   board config. An inverter with a full backup function drives an output while it runs the house
   off grid, such as the 12 V the Fronius GEN24 puts on IO 0 to lock out the grid contactors, and
   an optocoupler brings that to a GPIO. */

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

// "Skip reset when inverter goes off grid", on unless switched off in the settings.
extern bool inverter_off_grid_skip_reset;

/* Raises EVENT_INVERTER_OFF_GRID while the inverter reports running off grid, and clears it when
   the inverter is back on grid. With the setting on, the off grid spell also skips the periodic
   and MQTT BMS resets, and has the emulator behave as with "Inverter run entirely offgrid" ticked.
   Takes the debounced signal on every pass, so a change of the setting applies on the next one. */
void handle_inverter_off_grid(bool off_grid);

// True while the inverter reports running off grid, whatever the setting.
bool inverter_is_off_grid();

/* True while the inverter is off grid with the setting on: the BMS resets that are not started
   by hand are skipped, and the offgrid behaviour applies whether that setting is ticked or not. */
bool inverter_off_grid_takeover();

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
