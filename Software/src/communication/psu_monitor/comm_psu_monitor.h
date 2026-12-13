#ifndef _COMM_PSU_MONITOR_H_
#define _COMM_PSU_MONITOR_H_

#include <stdint.h>

/* Monitoring of a power supply with a backup battery, such as the Mean Well DRC-40A, through its
   "AC OK" and "Bat. Low" alarm outputs wired to the powersupply_ac_ok and powersupply_bat_low
   ports of the Unified firmware's board config. */

// The supply as last read, after debouncing. An input the board does not have reads as AC
// present and battery OK, so it never raises its event.
struct PsuSignals {
  bool has_ac_ok = false;    // the board config enables a powersupply_ac_ok port
  bool has_bat_low = false;  // the board config enables a powersupply_bat_low port
  bool ac_ok = true;         // AC mains present
  bool bat_low = false;      // backup battery low
};

// "Pause operation when power supply battery is low", on unless switched off in the settings.
extern bool psu_pause_on_battery_low;

/* Raises and clears EVENT_SUPPLY_AC_FAULT and EVENT_SUPPLY_BATTERY_LOW, and, with the setting on,
   pauses charge and discharge once the backup battery is low with AC mains missing, resuming
   when mains is back. Without a powersupply_bat_low port it never pauses. Without a
   powersupply_ac_ok port the battery decides alone: pause while it is low, resume once it no
   longer is. */
void handle_psu_signals(const PsuSignals& signals);

// The signals handle_psu_signals() was last given, for the main page, MQTT and ESP-NOW.
const PsuSignals& psu_signals();

#ifdef HW_UNIFIED_S3
// Claims and sets up the inputs the board config enables. Call once the config has loaded.
void init_psu_monitor();

// Reads and debounces the inputs, then handles them. Call every 10 ms.
void monitor_psu();
#endif  // HW_UNIFIED_S3

#endif  // _COMM_PSU_MONITOR_H_
