#include "safety.h"
#include "../../battery/BATTERIES.h"
#ifndef SMALL_FLASH_DEVICE  // Chargers are left out of the small flash devices
#include "../../charger/CHARGERS.h"
#endif  // SMALL_FLASH_DEVICE
#include "../../communication/contactorcontrol/comm_contactorcontrol.h"
#include "../../datalayer/battery_aggregate.h"
#include "../../datalayer/datalayer.h"
#include "../../devboard/utils/logging.h"
#include "../../inverter/INVERTERS.h"
#include "../utils/events.h"
#include "../utils/ota_confirm_gate.h"
#include "tesla_lfp_soc100.h"

static bool battery_full_event_fired = false;
static bool battery_empty_event_fired = false;

#define MAX_SOH_DEVIATION_PPTT 2500
// Some inverters take a while to boot and start sending CAN. Suppress the
// inverter-missing error during this startup window (measured from power-on).
#define INVERTER_STARTUP_GRACE_MS 300000  // 300 s
#define CELL_CRITICAL_MV 100              // If cells go this much outside design voltage, shut battery down!
#define LOWEST_ALLOWED_CELLVOLTAGE_RECOVERY_CHARGE_MV 2000  //If cells are below this, recovery charge not allowed
#define HYSTERESIS_OFFSET_DV 20
#define CELL_HYSTERESIS_MV 20  // Re-allow charge only once max cell drops this far below limit (avoids chatter at knee)
// With "Balancing at full charge", also per cell for the pack voltage: the BMS needs a rest to tell its bleed time
#define CELL_HYSTERESIS_BALANCING_MV 60

//battery pause status begin
bool emulator_pause_request_ON = false;
bool emulator_pause_CAN_send_ON = false;
bool allowed_to_send_CAN = true;
static uint32_t emulator_restart_request_millis = 0;
static uint32_t pause_requests = 0;  // Every pause request since boot, from whoever made it

//component detection
bool battery_detected = false;
bool battery2_detected = false;
bool battery3_detected = false;
#ifndef SMALL_FLASH_DEVICE
bool charger_detected = false;
#endif  // SMALL_FLASH_DEVICE
bool inverter_detected = false;

battery_pause_status emulator_pause_status = NORMAL;
//battery pause status end

// Shared CAN-aliveness handling for battery 1/2/3 and the charger: latch the
// detected-event on the first counter refresh, raise the missing-event when the
// counter runs out, decrement and clear it otherwise. The inverter has its own
// logic (long-timeout option, startup grace) and is handled separately.
static void check_can_component_alive(uint8_t& still_alive_counter, bool& detected, EVENTS_ENUM_TYPE detected_event,
                                      EVENTS_ENUM_TYPE missing_event, uint8_t missing_event_data) {
  if (!detected) {
    if (still_alive_counter >= CAN_STILL_ALIVE) {
      detected = true;
      set_event(detected_event, 1);
    }
  }
  if (!still_alive_counter) {
    set_event(missing_event, missing_event_data);
  } else {
    --still_alive_counter;
    clear_event(missing_event);
  }
}

/* Temperature limits are global, and so are the three events they raise. Every configured
   battery therefore has to be evaluated in one pass: a per-battery set/clear pair would let a
   healthy pack clear the event another pack just raised (same reasoning as the
   EVENT_CAN_CORRUPTED_WARNING block further down). The worst offender is the one reported.
   The battery number is only attached when more than one battery is configured, so
   single-battery systems keep their existing event text. */
static void check_battery_temperatures(uint32_t currentMillis) {
  /* Each pack owns its own set of events now, so this is a plain per-pack set/clear with no
     cross-pack reasoning: battery 1 and battery 2 can be overheating at the same time and both
     are reported. That was impossible while the three events were shared. */
  const DATALAYER_BATTERY_TYPE* packs[3] = {battery ? &datalayer.battery : nullptr,
                                            battery2 ? &datalayer.battery2 : nullptr,
                                            battery3 ? &datalayer.battery3 : nullptr};

  if (currentMillis < INTERVAL_5_S) {
    // Skip the first 5 seconds after boot, when the batteries are still potentially reporting invalid readings
    return;
  }

  for (uint8_t i = 0; i < 3; i++) {
    if (!packs[i]) {
      continue;  // Pack not configured
    }
    const uint8_t number = i + 1;
    const int16_t max_dC = packs[i]->status.temperature_max_dC;
    const int16_t min_dC = packs[i]->status.temperature_min_dC;
    const int16_t deviation_dC = (int16_t)labs((long)max_dC - (long)min_dC);

    // Battery is overheated!
    if (max_dC > BATTERY_MAXTEMPERATURE) {
      set_event(EVENT_BATTERY_OVERHEAT, max_dC, number);
    } else {
      clear_event(EVENT_BATTERY_OVERHEAT, number);
    }

    // Battery is too cold to operate optimally
    if (min_dC < BATTERY_MINTEMPERATURE) {
      set_event(EVENT_BATTERY_FROZEN, min_dC, number);
    } else {
      clear_event(EVENT_BATTERY_FROZEN, number);
    }

    /* Not latched: the else branch below could never release a latched event, since
       clear_event() only acts on EVENT_STATE_ACTIVE. The warning now follows the pack. */
    if (deviation_dC > BATTERY_MAX_TEMPERATURE_DEVIATION) {
      set_event(EVENT_BATTERY_TEMP_DEVIATION_HIGH, deviation_dC, number);
    } else {
      clear_event(EVENT_BATTERY_TEMP_DEVIATION_HIGH, number);
    }
  }
}

/* Pack voltage against the pack's own design window, the same for every pack. The joined packs
   share one link, but each has its own window, and the link must stay inside all of them. */
static void check_pack_voltage(DATALAYER_BATTERY_TYPE& pack, uint8_t number) {
  static bool overvoltage_charge_blocked[3] = {false, false, false};
  bool& charge_blocked = overvoltage_charge_blocked[number - 1];
  const bool balancing = tesla_lfp_soc100_active() && !datalayer.battery_settings.user_requests_balancing;
  const int hysteresis_dV = balancing ? CELL_HYSTERESIS_BALANCING_MV * pack.info.number_of_cells / 100 : 0;

  // Battery voltage is over designed max voltage!
  if (pack.status.voltage_dV > pack.info.max_design_voltage_dV) {
    set_event(EVENT_BATTERY_OVERVOLTAGE, pack.status.voltage_dV, number);
    charge_blocked = true;
  } else if (pack.status.voltage_dV <= pack.info.max_design_voltage_dV - hysteresis_dV) {
    clear_event(EVENT_BATTERY_OVERVOLTAGE, number);
    charge_blocked = false;
  }
  if (charge_blocked) {
    pack.status.max_charge_power_W = 0;
  }

  // Battery voltage is under designed min voltage! 0 means not decoded yet: nothing to
  // discharge against, but nothing to report either
  if (pack.status.voltage_dV < pack.info.min_design_voltage_dV) {
    if (pack.status.voltage_is_output_side) {
      clear_event(EVENT_BATTERY_UNDERVOLTAGE, number);  // The contactors are open. The cell voltages are still checked
    } else if (pack.status.voltage_dV > 0) {
      set_event(EVENT_BATTERY_UNDERVOLTAGE, pack.status.voltage_dV, number);
    }
    pack.status.max_discharge_power_W = 0;
  } else {
    clear_event(EVENT_BATTERY_UNDERVOLTAGE, number);
  }
}

/* Cell voltage limits, the same for every pack. Each pack is held to its own limits and raises
   its own events. combine_pack_limits() starts the inverter's limits from the lowest of any joined
   pack, so a zero written here stops the whole installation. That is what it has to do: every
   joined pack takes its share of whatever current the inverter pushes or pulls, so one pack with
   a cell at its limit is enough to stop charging or discharging. Each warning clears when its
   block releases, so it keeps the same hysteresis. The two critical events latch. */
static void check_cell_voltages(DATALAYER_BATTERY_TYPE& pack, uint8_t number) {
  // One charge latch per pack, so one pack releasing its block can never release another's
  static bool overvoltage_charge_blocked[3] = {false, false, false};
  bool& charge_blocked = overvoltage_charge_blocked[number - 1];
  // One discharge latch per pack, for the same reason
  static bool undervoltage_discharge_blocked[3] = {false, false, false};
  bool& discharge_blocked = undervoltage_discharge_blocked[number - 1];

  // Cell overvoltage, further charging not possible. Battery might be imbalanced.
  if (pack.status.cell_max_voltage_mV >= pack.info.max_cell_voltage_mV) {
    set_event(EVENT_CELL_OVER_VOLTAGE, 0, number);
    charge_blocked = true;  // Latch at the ceiling
  } else if (pack.status.cell_max_voltage_mV <
             pack.info.max_cell_voltage_mV -
                 (tesla_lfp_soc100_active() ? CELL_HYSTERESIS_BALANCING_MV : CELL_HYSTERESIS_MV)) {
    charge_blocked = false;                        // Release only once well below the ceiling
    clear_event(EVENT_CELL_OVER_VOLTAGE, number);  // The warning follows the block
  }
  if (charge_blocked) {
    pack.status.max_charge_power_W = 0;
  }
  // Cell CRITICAL overvoltage, critical latching error without automatic reset. Requires user action to inspect battery.
  if (pack.status.cell_max_voltage_mV >= (pack.info.max_cell_voltage_mV + CELL_CRITICAL_MV)) {
    set_event(EVENT_CELL_CRITICAL_OVER_VOLTAGE, 0, number);
  }

  // Cell undervoltage. Further discharge not possible. Battery might be imbalanced.
  if (pack.status.cell_min_voltage_mV <= pack.info.min_cell_voltage_mV) {
    set_event(EVENT_CELL_UNDER_VOLTAGE, 0, number);
    discharge_blocked = true;  // Latch at the floor
  } else if (pack.status.cell_min_voltage_mV > (pack.info.min_cell_voltage_mV + CELL_HYSTERESIS_MV)) {
    discharge_blocked = false;                      // Release only once well above the floor
    clear_event(EVENT_CELL_UNDER_VOLTAGE, number);  // The warning follows the block
  }
  if (discharge_blocked) {
    pack.status.max_discharge_power_W = 0;
  }
  //Cell CRITICAL undervoltage. critical latching error without automatic reset. Requires user action to inspect battery.
  if (pack.status.cell_min_voltage_mV <= (pack.info.min_cell_voltage_mV - CELL_CRITICAL_MV)) {
    set_event(EVENT_CELL_CRITICAL_UNDER_VOLTAGE, 0, number);
  }
}

/* Spread between the highest and the lowest cell. Each pack owns its own event, so this is a
   plain per-pack set/clear: while the event was shared, a healthy pack cleared the warning
   another pack had just raised in the same pass. */
static void check_cell_deviation(const DATALAYER_BATTERY_TYPE& pack, uint8_t number) {
  const uint16_t deviation_mV = std::abs(pack.status.cell_max_voltage_mV - pack.status.cell_min_voltage_mV);
  if (deviation_mV > pack.info.max_cell_voltage_deviation_mV) {
    set_event(EVENT_CELL_DEVIATION_HIGH, (deviation_mV / 20), number);
  } else {
    clear_event(EVENT_CELL_DEVIATION_HIGH, number);
  }
}

/* Whether the BMS of a pack on the DC link reports the pack full, or empty, whatever its SOC reads.
   A pack held out of the link cannot stop the installation, the same rule the aggregate applies to
   SOC and limits. Pack 1 is always on it. */
static void bms_reports_full_or_empty(bool& full, bool& empty) {
  full = datalayer.battery.status.bms_reports_full;
  empty = datalayer.battery.status.bms_reports_empty;
  const DATALAYER_BATTERY_TYPE* joined[2] = {
      (battery2 && datalayer.system.status.battery2_allowed_contactor_closing) ? &datalayer.battery2 : nullptr,
      (battery3 && datalayer.system.status.battery3_allowed_contactor_closing) ? &datalayer.battery3 : nullptr};
  for (const DATALAYER_BATTERY_TYPE* pack : joined) {
    if (pack) {
      full = full || pack->status.bms_reports_full;
      empty = empty || pack->status.bms_reports_empty;
    }
  }
}

/* Only a pack's own integration can tell whether the SOC it reports is plausible, so every pack
   is asked, and the one that answers no is the one named in the event. */
static void check_soc_plausibility(Battery* integration, const DATALAYER_BATTERY_TYPE& pack, uint8_t number) {
  if (!integration->soc_plausible()) {
    set_event(EVENT_SOC_PLAUSIBILITY_ERROR, pack.status.real_soc, number);
  }
}

/* Check that the inverter respects the charge/discharge limits a pack hands it. Every joined pack
   carries its own share of the current and has limits of its own, so each pack is checked on its
   own current, keeps its own failure counts and raises its own events.
   Skipped entirely while a pause is requested or a fault is active: those zero the
   limits instantly, but the inverter only reads the new values on its next
   poll and then still needs time to ramp down, so comparing during that window
   blames it for a limit it cannot have seen yet. Counters and events are reset on
   the way in, so the pause never leaves a stale alert behind.
   The limits are unsigned, so cast before comparing against the signed power. */
static void check_limits_respected(Battery* integration, const DATALAYER_BATTERY_TYPE& pack, uint8_t number) {
  static uint8_t charge_limit_failures[3] = {0, 0, 0};
  static uint8_t discharge_limit_failures[3] = {0, 0, 0};
  uint8_t& charge_failures = charge_limit_failures[number - 1];
  uint8_t& discharge_failures = discharge_limit_failures[number - 1];

  if (emulator_pause_request_ON || emulator_pause_status != NORMAL || datalayer.system.status.system_status == FAULT) {
    charge_failures = 0;
    discharge_failures = 0;
    clear_event(EVENT_CHARGE_LIMIT_EXCEEDED, number);
    clear_event(EVENT_DISCHARGE_LIMIT_EXCEEDED, number);
    return;
  }

  /* A driver that publishes a mean current would average short excursions away before
     the comparison below ever sees them, so ask the pack for the extremes of its own
     window instead. The default implementation returns that pack's published current,
     which is what this check used before, so nothing changes for drivers that do not
     override it. */
  int16_t peak_charge_dA = 0;
  int16_t peak_discharge_dA = 0;
  integration->safety_current_range_dA(peak_charge_dA, peak_discharge_dA);
#ifndef SMALL_FLASH_DEVICE
  // A current sensor fitted in place of the battery's own measures what actually flows. It stands
  // in for pack 1 only, when pack 1 is the whole installation. Its reading is a one second mean
  // already, so it has no extremes of its own to hand over.
  if (number == 1 && shunt_measures_battery1()) {
    peak_charge_dA = peak_discharge_dA = shunt_current_dA();
  }
#endif  // SMALL_FLASH_DEVICE
  const int32_t charge_power_W = current_dA_to_power_W(peak_charge_dA, pack.status.voltage_dV);
  const int32_t discharge_power_W = current_dA_to_power_W(peak_discharge_dA, pack.status.voltage_dV);

  // Inverter is charging with more power than the pack wants!
  if (charge_power_W > (int32_t)(pack.status.max_charge_power_W + 2000)) {
    if (charge_failures > MAX_CHARGE_DISCHARGE_LIMIT_FAILURES) {
      set_event(EVENT_CHARGE_LIMIT_EXCEEDED, 0, number);  // Alert when 2kW over requested max
    } else {
      charge_failures++;
    }
  } else {  // Also taken when idle at 0W, so a stopped inverter always clears the alert
    clear_event(EVENT_CHARGE_LIMIT_EXCEEDED, number);
    charge_failures = 0;
  }

  // Inverter is pulling too much power from the pack!
  if (-discharge_power_W > (int32_t)(pack.status.max_discharge_power_W + 2000)) {
    if (discharge_failures > MAX_CHARGE_DISCHARGE_LIMIT_FAILURES) {
      set_event(EVENT_DISCHARGE_LIMIT_EXCEEDED, 0, number);  // Alert when 2kW over requested max
    } else {
      discharge_failures++;
    }
  } else {  // Also taken when idle at 0W, so a stopped inverter always clears the alert
    clear_event(EVENT_DISCHARGE_LIMIT_EXCEEDED, number);
    discharge_failures = 0;
  }
}

/* EVENT_SOH_DIFFERENCE is one event for the installation, so every pair of packs, battery 2 with
   battery 3 included, is compared before it is set or cleared. Compared pack by pack, a battery 3
   within range cleared the warning battery 2 had just raised. 9900 is the power-on default, not a
   reading, so a pack still holding it is not compared, and with nothing compared the event is
   left as is. */
static void check_soh_difference(void) {
  const DATALAYER_BATTERY_TYPE* packs[3] = {&datalayer.battery, battery2 ? &datalayer.battery2 : nullptr,
                                            battery3 ? &datalayer.battery3 : nullptr};
  bool compared = false;
  bool too_large = false;
  for (uint8_t i = 0; i < 3; i++) {
    for (uint8_t j = i + 1; j < 3; j++) {
      if (!packs[i] || !packs[j] || packs[i]->status.soh_pptt == 9900 || packs[j]->status.soh_pptt == 9900) {
        continue;
      }
      compared = true;
      if (std::abs(packs[i]->status.soh_pptt - packs[j]->status.soh_pptt) > MAX_SOH_DEVIATION_PPTT) {
        too_large = true;
      }
    }
  }
  if (too_large) {
    set_event(EVENT_SOH_DIFFERENCE, (uint8_t)(MAX_SOH_DEVIATION_PPTT / 100));
  } else if (compared) {
    clear_event(EVENT_SOH_DIFFERENCE);
  }
}

/* Expire remote-set limits. Wrap-safe subtraction: the naive
   "currentMillis > timestamp + timeout" comparison both overflows near the 49.7-day
   millis() wrap (fresh limits expire immediately) and inverts after it (stale limits
   persist up to another 49.7 days) */
void update_remote_limit_expiry(uint32_t currentMillis) {
  if ((currentMillis - datalayer.battery_settings.remote_set_timestamp) >
      datalayer.battery_settings.remote_set_timeout) {
    datalayer.battery_settings.remote_settings_limit_charge = false;
    datalayer.battery_settings.remote_settings_limit_discharge = false;
    datalayer.battery_settings.max_remote_set_charge_dA = 0;
    datalayer.battery_settings.max_remote_set_discharge_dA = 0;
  }
}

void update_machineryprotection(uint32_t currentMillis) {
  //Check if we start to get low on memory
  static uint8_t hysteresisHeapSeconds = 0;
  if (datalayer.system.info.CPU_free_heap < 62000) {
    hysteresisHeapSeconds++;
    if (hysteresisHeapSeconds > 5) {  //Trigger after X seconds of low heap, to prevent false positives during spikes
      set_event(EVENT_LOW_HEAP_MEMORY, (datalayer.system.info.CPU_free_heap / 1000));
    }
  } else {
    clear_event(EVENT_LOW_HEAP_MEMORY);
    hysteresisHeapSeconds = 0;
  }

  // Check health status of CAN interfaces
  if (datalayer.system.info.can_native_send_fail) {
    set_event(EVENT_CAN_NATIVE_BUFFER_FULL, 0);
    datalayer.system.info.can_native_send_fail = false;
  } else {
    clear_event(EVENT_CAN_NATIVE_BUFFER_FULL);
  }
  if (datalayer.system.info.can_native_bus_error) {
    set_event(EVENT_CAN_NATIVE_BUS_ERROR, 0);
    datalayer.system.info.can_native_bus_error = false;
  } else {
    clear_event(EVENT_CAN_NATIVE_BUS_ERROR);
  }
  if (datalayer.system.info.can_2515_send_fail) {
    set_event(EVENT_CANMCP2515_BUFFER_FULL, 0);
    datalayer.system.info.can_2515_send_fail = false;
  } else {
    clear_event(EVENT_CANMCP2515_BUFFER_FULL);
  }
  if (datalayer.system.info.can_2515_bus_error) {
    set_event(EVENT_CANMCP2515_BUS_ERROR, 0);
    datalayer.system.info.can_2515_bus_error = false;
  } else {
    clear_event(EVENT_CANMCP2515_BUS_ERROR);
  }
  if (datalayer.system.info.can_2518_send_fail) {
    set_event(EVENT_CANFD_BUFFER_FULL, 0);
    datalayer.system.info.can_2518_send_fail = false;
  } else {
    clear_event(EVENT_CANFD_BUFFER_FULL);
  }
  if (datalayer.system.info.can_2518_bus_error) {
    set_event(EVENT_CANFD_BUS_ERROR, 0);
    datalayer.system.info.can_2518_bus_error = false;
  } else {
    clear_event(EVENT_CANFD_BUS_ERROR);
  }
  if (datalayer.system.info.can_2518_2_send_fail) {
    set_event(EVENT_CANFD_2_BUFFER_FULL, 0);
    datalayer.system.info.can_2518_2_send_fail = false;
  } else {
    clear_event(EVENT_CANFD_2_BUFFER_FULL);
  }
  if (datalayer.system.info.can_2518_2_bus_error) {
    set_event(EVENT_CANFD_2_BUS_ERROR, 0);
    datalayer.system.info.can_2518_2_bus_error = false;
  } else {
    clear_event(EVENT_CANFD_2_BUS_ERROR);
  }

  // Start checking that the battery is within reason. Incase we see any funny business, raise an event!
  // Don't check any battery issues if battery is not configured
  if (battery) {
    update_tesla_lfp_soc100(currentMillis);  // "Balancing at full charge"

    // Pause function is on OR we have a critical fault event active
    if (emulator_pause_request_ON || (datalayer.system.status.system_status == FAULT)) {
      datalayer.battery.status.max_discharge_power_W = 0;
      datalayer.battery.status.max_charge_power_W = 0;
    }

    // Temperature checks for every configured battery are done together in
    // check_battery_temperatures(), called further down.

    check_pack_voltage(datalayer.battery, 1);
    check_cell_voltages(datalayer.battery, 1);

    //If user is requesting charge to stop at a specific voltage
    static bool charge_blocked = false;
    static bool discharge_blocked = false;
    // Nothing to compare until pack 1 has decoded a voltage; the latches keep their state
    if (datalayer.battery_settings.user_set_voltage_limits_active && datalayer.battery.status.voltage_dV > 0) {
      // --- Charge limiting with hysteresis ---
      if (datalayer.battery.status.voltage_dV >= datalayer.battery_settings.max_user_set_charge_voltage_dV) {
        charge_blocked = true;  // Latch: block charging once target is hit
      } else if (datalayer.battery.status.voltage_dV <
                 (datalayer.battery_settings.max_user_set_charge_voltage_dV - HYSTERESIS_OFFSET_DV)) {
        charge_blocked = false;  // Only release when voltage drops well below target
      }
      if (charge_blocked) {
        datalayer.battery.status.max_charge_power_W = 0;
      }

      // --- Discharge limiting with hysteresis ---
      if (datalayer.battery.status.voltage_dV <= datalayer.battery_settings.max_user_set_discharge_voltage_dV) {
        discharge_blocked = true;
      } else if (datalayer.battery.status.voltage_dV >
                 (datalayer.battery_settings.max_user_set_discharge_voltage_dV + HYSTERESIS_OFFSET_DV)) {
        discharge_blocked = false;
      }
      if (discharge_blocked) {
        datalayer.battery.status.max_discharge_power_W = 0;
      }
    }

    /* Full and empty are about the installation and name no pack. They follow the SOC the inverter
       is sent, which with a single battery is pack 1's own, and a BMS on the DC link reporting its
       pack full or empty. Raised here only, so no pack can clear what another one raised. Pack 1's
       limit caps what the inverter is allowed, so zeroing it stops the whole installation. */
    bool bms_full = false;
    bool bms_empty = false;
    bms_reports_full_or_empty(bms_full, bms_empty);

    // Battery is fully charged. Dont allow any more power into it
    // Normally the BMS will send 0W allowed, but this acts as an additional layer of safety
    if (datalayer.aggregate.reported_soc >= 10000 || datalayer.aggregate.real_soc >= 10000 ||
        bms_full)  //Either Scaled OR Real SOC% value is 100.00%, or the BMS says so
    {
      if (!battery_full_event_fired) {
        set_event(EVENT_BATTERY_FULL, 0);
        battery_full_event_fired = true;
      }
      datalayer.battery.status.max_charge_power_W = 0;
    } else {
      clear_event(EVENT_BATTERY_FULL);
      battery_full_event_fired = false;
    }

    // Battery is empty. Do not allow further discharge.
    // Normally the BMS will send 0W allowed, but this acts as an additional layer of safety
    if (datalayer.system.status.system_status == ACTIVE) {
      if (datalayer.aggregate.reported_soc == 0 || datalayer.aggregate.real_soc == 0 ||
          bms_empty) {  //Either Scaled OR Real SOC% value is 0.00%, or the BMS says so, time to stop
        if (!battery_empty_event_fired) {
          set_event(EVENT_BATTERY_EMPTY, 0);
          battery_empty_event_fired = true;
        }
        datalayer.battery.status.max_discharge_power_W = 0;
      } else {
        clear_event(EVENT_BATTERY_EMPTY);
        battery_empty_event_fired = false;
      }
    }

    /* Battery is extremely degraded, not fit for secondlifestorage! Judged on the SOH the inverter
       is sent, which is the weakest pack's. With a single battery that is pack 1's own, as before. */
    if (datalayer.aggregate.soh_pptt < 2500) {
      set_event(EVENT_SOH_LOW, datalayer.aggregate.soh_pptt);
    } else {
      clear_event(EVENT_SOH_LOW);
    }

    check_soc_plausibility(battery, datalayer.battery, 1);
    check_cell_deviation(datalayer.battery, 1);
    check_limits_respected(battery, datalayer.battery, 1);

    // Check that the BMS has been seen and is still sending CAN messages.
    // If we go 60s without messages we raise an error
    check_can_component_alive(datalayer.battery.status.CAN_battery_still_alive, battery_detected,
                              EVENT_CAN_BATTERY_DETECTED, EVENT_CAN_BATTERY_MISSING, can_config.battery);
  }

  if (inverter && inverter->interface_type() == InverterInterfaceType::Can) {

    //Check if we have ever seen the inverter
    if (!inverter_detected) {
      // >= not ==: some drivers refresh the counter above CAN_STILL_ALIVE for a
      // longer timeout (SMA x3, Sofar x2), which would never match equality
      if (datalayer.system.status.CAN_inverter_still_alive >= CAN_STILL_ALIVE) {
        inverter_detected = true;
        set_event(EVENT_CAN_INVERTER_DETECTED, 1);
      }
    }

    // Check if the inverter is still sending CAN messages. If we go 60s without messages we raise a warning
    if (!datalayer.system.status.CAN_inverter_still_alive) {
      // Inverters that are slow to boot get a startup grace window before we fault.
      // millis64: with plain millis() this comparison goes false again for 5 minutes
      // after the 49.7-day wrap, re-suppressing detection of a new inverter-comms loss
      if (!inverter->needs_can_startup_grace() || millis64() > INVERTER_STARTUP_GRACE_MS) {
        set_event(EVENT_CAN_INVERTER_MISSING, can_config.inverter);
      }
    } else {
      // Inverter frames received recently - clear any previously raised missing-event
      // regardless of which timeout mode is active
      clear_event(EVENT_CAN_INVERTER_MISSING);
      // If the inverter is a slow starter, only decrement the counter every third second,
      // tripling the timeout (60 s -> 180 s) to give it more time to start up before we
      // report it as missing
      if (user_selected_inverter_long_CAN_timeout) {
        static uint8_t slow_start_counter = 0;
        slow_start_counter++;
        if (slow_start_counter > 2) {  // Counts 1, 2, 3: the decrement runs on every third pass
          datalayer.system.status.CAN_inverter_still_alive--;
          slow_start_counter = 0;
        }
      } else {  //Normal 60s timeout for regular inverters
        datalayer.system.status.CAN_inverter_still_alive--;
      }
    }
  }

#ifndef SMALL_FLASH_DEVICE
  if (charger) {
    // Assuming chargers are all CAN here.
    // Check that the charger has been seen and is still sending CAN messages.
    // If we go 60s without messages we raise a warning
    check_can_component_alive(datalayer.charger.CAN_charger_still_alive, charger_detected, EVENT_CAN_CHARGER_DETECTED,
                              EVENT_CAN_CHARGER_MISSING, charger->interface());
  }
#endif  // SMALL_FLASH_DEVICE

  // Additional Double-Battery safeties are checked here
  if (battery2) {
    // Check if the Battery 2 BMS is still sending CAN messages. If we go 60s without messages we raise a warning

    // Pause function is on
    if (emulator_pause_request_ON) {
      datalayer.battery2.status.max_discharge_power_W = 0;
      datalayer.battery2.status.max_charge_power_W = 0;
    }

    // Check that the Battery 2 BMS has been seen and is still sending CAN messages
    check_can_component_alive(datalayer.battery2.status.CAN_battery_still_alive, battery2_detected,
                              EVENT_CAN_BATTERY2_DETECTED, EVENT_CAN_BATTERY2_MISSING, can_config.battery_double);

    /* Only once the pack has been heard on the bus. Until then it holds its power-on defaults,
       3700 mV cells, which are not measurements: a pack whose cell ceiling is below that (LFP at
       3650 mV) would latch an overvoltage before it ever spoke. Same gate the aggregate uses. */
    if (battery2_detected) {
      check_pack_voltage(datalayer.battery2, 2);
      check_cell_voltages(datalayer.battery2, 2);
      check_soc_plausibility(battery2, datalayer.battery2, 2);
      check_cell_deviation(datalayer.battery2, 2);
      check_limits_respected(battery2, datalayer.battery2, 2);
    }
  }

  // Additional Triple-Battery safeties are checked here
  if (battery3) {
    // Check if the Battery 3 BMS is still sending CAN messages. If we go 60s without messages we raise a warning

    // Pause function is on
    if (emulator_pause_request_ON) {
      datalayer.battery3.status.max_discharge_power_W = 0;
      datalayer.battery3.status.max_charge_power_W = 0;
    }

    // Check that the Battery 3 BMS has been seen and is still sending CAN messages
    check_can_component_alive(datalayer.battery3.status.CAN_battery_still_alive, battery3_detected,
                              EVENT_CAN_BATTERY3_DETECTED, EVENT_CAN_BATTERY3_MISSING, can_config.battery_triple);

    // Only once the pack has been heard on the bus, see battery 2 above
    if (battery3_detected) {
      check_pack_voltage(datalayer.battery3, 3);
      check_cell_voltages(datalayer.battery3, 3);
      check_soc_plausibility(battery3, datalayer.battery3, 3);
      check_cell_deviation(datalayer.battery3, 3);
      check_limits_respected(battery3, datalayer.battery3, 3);
    }
  }

  check_soh_difference();

  // Temperature limits are shared by all batteries, so all of them are checked in one pass
  check_battery_temperatures(currentMillis);

  // Too many malformed CAN messages received! EVENT_CAN_CORRUPTED_WARNING is shared by
  // all batteries; evaluate them together so one battery's clean state can no longer
  // clear another battery's active warning. Event data = first offending channel.
  bool can_corrupted = false;
  uint8_t corrupted_channel = can_config.battery;
  if (battery && datalayer.battery.status.CAN_error_counter > MAX_CAN_FAILURES) {
    can_corrupted = true;
  }
  if (battery2 && !can_corrupted && datalayer.battery2.status.CAN_error_counter > MAX_CAN_FAILURES) {
    can_corrupted = true;
    corrupted_channel = can_config.battery_double;
  }
  if (battery3 && !can_corrupted && datalayer.battery3.status.CAN_error_counter > MAX_CAN_FAILURES) {
    can_corrupted = true;
    corrupted_channel = can_config.battery_triple;
  }
  if (can_corrupted) {
    set_event(EVENT_CAN_CORRUPTED_WARNING, corrupted_channel);
  } else {
    clear_event(EVENT_CAN_CORRUPTED_WARNING);
  }

  //Safeties verified, Zero charge/discharge ampere values incase any safety wrote the W to 0
  if (datalayer.battery.status.max_discharge_power_W == 0) {
    datalayer.battery.status.max_discharge_current_dA = 0;
  }
  if (datalayer.battery.status.max_charge_power_W == 0) {
    datalayer.battery.status.max_charge_current_dA = 0;
  }
  /* Forced recovery charge. Its life cycle is kept here, while the small charge current it allows is
     applied by update_aggregate_limits(), after every filter. Written into pack 1's current here,
     as it used to be, it was overwritten on the way to the inverter. */
  if (datalayer.battery_settings.user_requests_forced_charging_recovery_mode) {
    // If this is the start of the emergency recovery charge period, capture the current time
    if (datalayer.battery_settings.recovery_charge_start_time_ms == 0) {
      datalayer.battery_settings.recovery_charge_start_time_ms = currentMillis;
      set_event(EVENT_RECOVERY_START, 0);
    } else {
      clear_event(EVENT_RECOVERY_START);
    }

    // Check if the elapsed time exceeds the max recovery charge time
    if (currentMillis - datalayer.battery_settings.recovery_charge_start_time_ms >=
        datalayer.battery_settings.recovery_charge_max_time_ms) {
      datalayer.battery_settings.user_requests_forced_charging_recovery_mode = false;
      set_event(EVENT_RECOVERY_END, 0);
    } else {
      clear_event(EVENT_RECOVERY_END);
    }

    /* Check if any cell is too low to safely start recovery. If so, abort! The lowest cell of every
       pack that is talking, not just pack 1's: the charge reaches each pack on the DC link, and a
       pack about to join has to be safe to charge as well. */
    if (datalayer.aggregate.cell_min_voltage_mV < LOWEST_ALLOWED_CELLVOLTAGE_RECOVERY_CHARGE_MV) {
      datalayer.battery_settings.user_requests_forced_charging_recovery_mode = false;
      set_event(EVENT_RECOVERY_END, 255);
    }
  }
  /* Timed out, aborted or stopped by the user: the next start gets a full period of its own. A stop
     or an abort used to leave the old start time behind, so a later start ended at once. */
  if (!datalayer.battery_settings.user_requests_forced_charging_recovery_mode) {
    datalayer.battery_settings.recovery_charge_start_time_ms = 0;
  }

  /* Decrement the forced balancing timer incase user requested it. User requested balancing is
     driven from datalayer.battery.settings, which is pack 1 only, so the events are raised
     against pack 1. Driver reported balancing names its own pack via battery_index. */
  if (datalayer.battery_settings.user_requests_balancing) {
    // If this is the start of the balancing period, capture the current time
    if (datalayer.battery_settings.balancing_start_time_ms == 0) {
      datalayer.battery_settings.balancing_start_time_ms = currentMillis;
      set_event(EVENT_BALANCING_START, 0, 1);
    } else {
      clear_event(EVENT_BALANCING_START, 1);
    }

    // Check if the elapsed time exceeds the balancing time
    if (currentMillis - datalayer.battery_settings.balancing_start_time_ms >=
        datalayer.battery_settings.balancing_max_time_ms) {
      datalayer.battery_settings.user_requests_balancing = false;
      datalayer.battery_settings.balancing_start_time_ms = 0;  // Reset the start time
      set_event(EVENT_BALANCING_END, 0, 1);
    } else {
      clear_event(EVENT_BALANCING_END, 1);
    }
  }
}

// Set or clear any events that are based on state flags. This can be called to
// ensure that the events stay active even after clears.
void sync_state_events() {
  set_or_clear_event(EVENT_EQUIPMENT_STOP, datalayer.system.info.equipment_stop_active, 1);
  set_or_clear_event(EVENT_PAUSE_BEGIN, emulator_pause_request_ON, 1);
}

//battery pause status begin
void setBatteryPause(bool pause_battery, bool pause_CAN, EquipmentStop equipment_stop, bool store_settings) {
  DEBUG_PRINTF("Battery pause sequence %d %d %d %d\n", pause_battery, pause_CAN, equipment_stop, store_settings);

  if (pause_battery || equipment_stop == STOP) {
    tesla_lfp_soc100_note_pause_request();
  }

  // First handle equipment stop / resume
  if (equipment_stop == STOP && !datalayer.system.info.equipment_stop_active) {
    datalayer.system.info.equipment_stop_active = true;
    if (store_settings) {
      store_settings_equipment_stop();
    }
  } else if (equipment_stop == RESUME && datalayer.system.info.equipment_stop_active) {
    datalayer.system.info.equipment_stop_active = false;
    if (store_settings) {
      store_settings_equipment_stop();
    }
  }

  emulator_pause_CAN_send_ON = pause_CAN;

  if (pause_battery) {
    pause_requests++;
    emulator_pause_request_ON = true;
    emulator_pause_status = PAUSING;
    datalayer.battery.status.max_discharge_power_W = 0;
    datalayer.battery.status.max_charge_power_W = 0;
    if (battery2) {
      datalayer.battery2.status.max_discharge_power_W = 0;
      datalayer.battery2.status.max_charge_power_W = 0;
    }
    if (battery3) {
      datalayer.battery3.status.max_discharge_power_W = 0;
      datalayer.battery3.status.max_charge_power_W = 0;
    }

  } else {
    emulator_pause_request_ON = false;
    emulator_pause_CAN_send_ON = false;
    emulator_pause_status = RESUMING;
  }

  sync_state_events();  // Apply any pause/equipment-stop

  if (!pause_battery) {
    // PAUSE_END is a one-shot notice for the log
    set_event(EVENT_PAUSE_END, 0);
    clear_event(EVENT_PAUSE_END);
  }

  //immediate check if we can send CAN messages
  update_pause_state();
}

uint32_t battery_pause_requests() {
  return pause_requests;
}

void graceful_restart() {
  // Pause charge/discharge, and then restart the ESP32 within 5s (as soon as the power stops).

  set_event(EVENT_RESTARTING, 0);

  /* An intentional restart must not throw away a fresh update. The board was
     well enough to be asked for one, which is the health this needs; without
     this, restarting inside the 42 s window - the very thing a user does after
     an update - would silently revert it. Armed at the REQUEST rather than at
     the reboot, because the pause below buys 5-10 s, which is what lets the
     write happen where every other runtime flash write happens instead of from
     the 1 ms tick. */
  ota_confirm_request();

  // Stop charge/discharge so we don't damage the contactors
  setBatteryPause(true, false, EquipmentStop::UNCHANGED, false);

  uint32_t now = millis();
  emulator_restart_request_millis = now > 0 ? now : 1;
}

void update_restart_progress() {
  // If is a restart has been requested, check the time and restart if the
  // conditions are met.

  if (emulator_restart_request_millis > 0) {
    uint32_t now = millis();
    uint32_t elapsed = now - emulator_restart_request_millis;
    // Restart after 5s if the emulator has paused. Always restart after 10s.
    if ((elapsed > INTERVAL_5_S && emulator_pause_status == PAUSED) || elapsed > INTERVAL_10_S) {
      open_contactors_before_restart();
      ESP.restart();
    }
  }
}

/// @brief handle emulator pause status and CAN sending allowed
void update_pause_state() {
  bool previous_allowed_to_send_CAN = allowed_to_send_CAN;

  if (emulator_pause_status == NORMAL) {
    allowed_to_send_CAN = true;
  }

  // Pack 1's through pack_current_dA(): a current sensor fitted in place of its own stands in
  int16_t battery_current_dA = pack_current_dA(datalayer.battery.status);
  int16_t battery2_current_dA = datalayer.battery2.status.current_dA;  // Should be 0 if no battery2
  int16_t battery3_current_dA = datalayer.battery3.status.current_dA;  // Should be 0 if no battery3
  static const int16_t CURRENT_THRESHOLD_dA = 18;                      // 1.8A in deciAmps

  // in some inverters this values are not accurate, so we need to check if we are consider 1.8 amps as the limit
  if (emulator_pause_request_ON && emulator_pause_status == PAUSING && abs(battery_current_dA) < CURRENT_THRESHOLD_dA &&
      abs(battery2_current_dA) < CURRENT_THRESHOLD_dA && abs(battery3_current_dA) < CURRENT_THRESHOLD_dA) {
    emulator_pause_status = PAUSED;
  }

  if (!emulator_pause_request_ON && emulator_pause_status == RESUMING) {
    emulator_pause_status = NORMAL;
    allowed_to_send_CAN = true;
  }

  allowed_to_send_CAN = (!emulator_pause_CAN_send_ON || emulator_pause_status == NORMAL);

  if (previous_allowed_to_send_CAN && !allowed_to_send_CAN) {
    DEBUG_PRINTF("Safety: Pausing CAN sending\n");
    //completely force stop the CAN communication
    stop_can();
  } else if (!previous_allowed_to_send_CAN && allowed_to_send_CAN) {
    //resume CAN communication
    DEBUG_PRINTF("Safety: Resuming CAN sending\n");
    restart_can();
  }
}

std::string get_emulator_pause_status() {
  switch (emulator_pause_status) {
    case NORMAL:
      return "RUNNING";
    case PAUSING:
      return "PAUSING";
    case PAUSED:
      return "PAUSED";
    case RESUMING:
      return "RESUMING";
    default:
      return "UNKNOWN";
  }
}
//battery pause status
