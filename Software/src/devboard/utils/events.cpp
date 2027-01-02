#include "events.h"
#include <Arduino.h>
#include <string.h>  // memchr, for the notice_events lookup
#include <algorithm>
#include <atomic>
#include "../../battery/Battery.h"
#include "../../communication/inverter_off_grid/comm_inverter_off_grid.h"
#include "../../datalayer/datalayer.h"
#include "../../devboard/hal/hal.h"
#include "../../devboard/safety/safety.h"
#include "../../devboard/utils/logging.h"

typedef struct {
  EVENTS_STRUCT_TYPE entries[EVENT_NOF_EVENTS];
  EVENTS_LEVEL_TYPE level;
} EVENT_TYPE;

/* Local variables */
static EVENT_TYPE events;
static const char* EVENTS_ENUM_TYPE_STRING[] = {EVENTS_ENUM_TYPE(GENERATE_STRING)};
static const char* EVENTS_LEVEL_TYPE_STRING[] = {EVENTS_LEVEL_TYPE(GENERATE_STRING)};
static const char* EMULATOR_STATUS_STRING[] = {EMULATOR_STATUS(GENERATE_STRING)};

// Timed "ignore CAN errors" window per interface. Uses the 64-bit clock so there is no wraparound.
static uint64_t can_errors_ignore_until_ms[NO_CAN_INTERFACE] = {0};

/* Local function prototypes */
static void set_event_internal(EVENTS_ENUM_TYPE event, int16_t data, bool latched);

/* Offgrid downgrade.
 *
 * Some events describe the loss of something an offgrid system never had.
 * The inverter going missing is a genuine fault when it is the grid-tied
 * sink, and is normal when the system is meant to run standalone - and today
 * it raises system_status to FAULT, which gates precharge and so blocks a
 * black start outright.
 *
 * Downgraded here rather than by editing the table in init_events(), so the
 * declared severity stays readable in one place and the exception is a short,
 * auditable list. Applied at every point the level is READ, so what gets
 * aggregated, logged and shown on the events page is the effective level -
 * not a FAULT that merely displays as a warning.
 *
 * Extending this is a matter of adding an event id: the mechanism assumes
 * nothing about which events belong here. */
static const EVENTS_ENUM_TYPE OFFGRID_DOWNGRADED_EVENTS[] = {
    EVENT_CAN_INVERTER_MISSING,
    EVENT_MODBUS_INVERTER_MISSING,
};

/* The downgrade applies with "Inverter run entirely offgrid" ticked, and on the Unified firmware
   also while the inverter reports running off grid on its inverter_off_grid input, unless "Keep
   battery available when inverter goes off grid" is switched off. Either one is enough, so the inverter
   coming back on grid never lifts the downgrade the setting asks for. */
static bool offgrid_downgrade_active() {
  return user_selected_inverter_offgrid || inverter_off_grid_takeover();
}

static EVENTS_LEVEL_TYPE effective_level(EVENTS_ENUM_TYPE event) {
  EVENTS_LEVEL_TYPE level = events.entries[event].level;
  if (!offgrid_downgrade_active() || level <= EVENT_LEVEL_WARNING) {
    return level;
  }
  for (EVENTS_ENUM_TYPE downgraded : OFFGRID_DOWNGRADED_EVENTS) {
    if (event == downgraded) {
      return EVENT_LEVEL_WARNING;
    }
  }
  return level;
}
static bool can_error_ignored(EVENTS_ENUM_TYPE event);
static void update_event_level(void);
static void update_bms_status(void);

// Map a Battery-Emulator event level to an RFC 5424 syslog severity.
static uint8_t event_level_to_syslog(EVENTS_LEVEL_TYPE lvl) {
  switch (lvl) {
    case EVENT_LEVEL_ERROR:
      return 3;  // err
    case EVENT_LEVEL_WARNING:
      return 4;  // warning
    case EVENT_LEVEL_UPDATE:
      return 5;  // notice
    case EVENT_LEVEL_INFO:
      return 6;  // info
    case EVENT_LEVEL_DEBUG:
      return 7;  // debug
    default:
      return 6;
  }
}

/* Operational milestones that a syslog server should show at its default verbosity:
   one-shot-per-boot lifecycle transitions and deliberate operator actions.

   This is deliberately NOT expressed by raising the event's EVENTS_LEVEL_TYPE.
   EVENT_LEVEL_UPDATE is the only level that already maps to notice, but it is a state
   level, not a logging level: update_bms_status() turns it into system_status = UPDATING,
   which drives the LED pattern, the web UI status and inverter behaviour. Marking, say,
   EVENT_MQTT_CONNECT as UPDATE would park the emulator in UPDATING forever.

   Stored as a flat uint8_t table so it costs one byte per entry and a single memchr,
   rather than the ~8 bytes of compare-and-branch per case a switch would emit. */
static_assert(EVENT_NOF_EVENTS <= 256, "notice_events[] indexes events as uint8_t");
static const uint8_t notice_events[] = {
    // Peer detection - latched in check_can_component_alive(), so one line per boot
    EVENT_CAN_BATTERY_DETECTED,
    EVENT_CAN_BATTERY2_DETECTED,
    EVENT_CAN_BATTERY3_DETECTED,
    EVENT_CAN_INVERTER_DETECTED,
    EVENT_MODBUS_INVERTER_DETECTED,
    EVENT_CAN_CHARGER_DETECTED,
    // Connectivity - the "down" halves are listed so a syslog view never shows an
    // unterminated session. Wi-Fi/battery/inverter loss is already >= warning.
    EVENT_MQTT_CONNECT,
    EVENT_MQTT_DISCONNECT,
    EVENT_WIFI_DISCONNECT,
    // Deliberate state changes. PAUSE_BEGIN is already warning; without PAUSE_END the
    // pause window never appears to close.
    EVENT_PAUSE_END,
    EVENT_WIFI_AP_PROVISION_TIMEOUT,
    EVENT_WIFI_AP_PASSWORD_DEFAULT,
    EVENT_PERIODIC_BMS_RESET,
    EVENT_BMS_RESET_REQ_SUCCESS,
    EVENT_BMS_RESET_REQ_SUCCESS_BAT2,
    EVENT_BMS_RESET_REQ_SUCCESS_BAT3,
    // Grid outage - the end of it is logged as a notice where the inverter comes back on grid
    EVENT_INVERTER_OFF_GRID,
    // Reset cause - fires exactly once per boot and answers "why did it come back".
    // The WDT/panic/lockup causes are already warning.
    EVENT_RESET_UNKNOWN,
    EVENT_RESET_POWERON,
    EVENT_RESET_EXT,
    EVENT_RESET_SW,
    EVENT_RESET_DEEPSLEEP,
    EVENT_RESET_SDIO,
    EVENT_RESET_USB,
    EVENT_RESET_JTAG,
    EVENT_RESET_EFUSE,
    EVENT_RESET_PWR_GLITCH,
};

// Syslog severity for an event: its level, raised to notice for the milestones above.
// The sev > 5 test means the table can only ever raise severity, so re-levelling an
// event to warning or error later cannot be silently undone here.
static uint8_t event_syslog_severity(EVENTS_ENUM_TYPE event) {
  uint8_t sev = event_level_to_syslog(effective_level(event));
  if (sev > 5 && memchr(notice_events, (uint8_t)event, sizeof(notice_events)) != nullptr) {
    sev = 5;  // notice
  }
  return sev;
}

/* Initialization function */
/* Assign one level to all three variants of a per-battery event. The variants are contiguous
   by construction (see the static_asserts further down), so the triplet takes one line. */
static void set_battery_event_level(EVENTS_ENUM_TYPE base, EVENTS_LEVEL_TYPE level) {
  events.entries[base].level = level;
  events.entries[base + 1].level = level;
  events.entries[base + 2].level = level;
}

void init_events(void) {
  for (uint16_t i = 0; i < EVENT_NOF_EVENTS; i++) {
    events.entries[i].data = 0;
    events.entries[i].timestamp = 0;
    events.entries[i].occurences = 0;
    events.entries[i].MQTTpublished = false;  // Not published by default
  }

  events.entries[EVENT_CANMCP2518FD_INIT_FAILURE].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CANMCP2515_INIT_FAILURE].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CAN_NATIVE_BUFFER_FULL].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CANFD_BUFFER_FULL].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CANFD_2_BUFFER_FULL].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CANMCP2515_BUFFER_FULL].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_TASK_OVERRUN].level = EVENT_LEVEL_INFO;
  set_battery_event_level(EVENT_THERMAL_RUNAWAY, EVENT_LEVEL_ERROR);
  events.entries[EVENT_CAN_CORRUPTED_WARNING].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CAN_NATIVE_BUS_ERROR].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CANMCP2515_BUS_ERROR].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CANFD_BUS_ERROR].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CANFD_2_BUS_ERROR].level = EVENT_LEVEL_WARNING;
  /* Use set_battery_event_level() when all battery variants have the same severity.
     Use events.entries[] directly when the severity differs between battery 1/2/3,
     or when the event has no per-battery variants. */

  /* Not set_battery_event_level(): losing the main pack stops the system, losing a secondary
     one does not, so EVENT_CAN_BATTERY_MISSING is an error and its 2/3 variants are warnings. */
  events.entries[EVENT_CAN_BATTERY_DETECTED].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_CAN_BATTERY2_DETECTED].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_CAN_BATTERY3_DETECTED].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_CAN_BATTERY_MISSING].level = EVENT_LEVEL_ERROR;
  events.entries[EVENT_CAN_BATTERY2_MISSING].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CAN_BATTERY3_MISSING].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_CAN_CHARGER_MISSING].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_CAN_CHARGER_DETECTED].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_CAN_INVERTER_MISSING].level = EVENT_LEVEL_ERROR;
  events.entries[EVENT_CAN_INVERTER_DETECTED].level = EVENT_LEVEL_INFO;
  set_battery_event_level(EVENT_CONTACTOR_WELDED, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_CONTACTOR_OPEN, EVENT_LEVEL_WARNING);
  // Not an error: an error makes the emulator open the contactors, and the pack may still close them by itself
  set_battery_event_level(EVENT_CONTACTORS_NOT_CLOSED, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_WATER_INGRESS, EVENT_LEVEL_ERROR);
  set_battery_event_level(EVENT_CHARGE_LIMIT_EXCEEDED, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_DISCHARGE_LIMIT_EXCEEDED, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_12V_LOW, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_SOC_PLAUSIBILITY_ERROR, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_SOC_UNAVAILABLE, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_STALE_VALUE, EVENT_LEVEL_ERROR);
  set_battery_event_level(EVENT_KWH_PLAUSIBILITY_ERROR, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BALANCING_START, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BALANCING_END, EVENT_LEVEL_INFO);
  events.entries[EVENT_BATTERY_EMPTY].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_BATTERY_FULL].level = EVENT_LEVEL_INFO;
  set_battery_event_level(EVENT_BATTERY_FUSE, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_BATTERY_FROZEN, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BATTERY_CAUTION, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BATTERY_CHG_STOP_REQ, EVENT_LEVEL_ERROR);
  set_battery_event_level(EVENT_BATTERY_DISCHG_STOP_REQ, EVENT_LEVEL_ERROR);
  set_battery_event_level(EVENT_BATTERY_CHG_DISCHG_STOP_REQ, EVENT_LEVEL_ERROR);
  set_battery_event_level(EVENT_BATTERY_OVERHEAT, EVENT_LEVEL_ERROR);
  set_battery_event_level(EVENT_BATTERY_OVERVOLTAGE, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_BATTERY_UNDERVOLTAGE, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_BATTERY_VALUE_UNAVAILABLE, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_BATTERY_ISOLATION, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_BATTERY_SOC_RECALIBRATION, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BYD_AUTO_SOC_CALIBRATION, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BYD_CHARGE_TERMINATED, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BYD_CONTACTOR_MISMATCH, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_BYD_CONTACTOR_FORCE_OPEN, EVENT_LEVEL_ERROR);
  set_battery_event_level(EVENT_BYD_CONTACTOR_OPEN_REQ, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BYD_CONTACTOR_CLOSE_REQ, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BYD_CONTACTOR_CLOSE_BLOCKED, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BATTERY_SOC_RESET_SUCCESS, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BATTERY_SOC_RESET_FAIL, EVENT_LEVEL_INFO);
  events.entries[EVENT_VOLTAGE_DIFFERENCE_BAT2].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_VOLTAGE_DIFFERENCE_BAT3].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_SOH_DIFFERENCE].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_SOH_LOW].level = EVENT_LEVEL_ERROR;
  set_battery_event_level(EVENT_HVIL_FAILURE, EVENT_LEVEL_ERROR);
  events.entries[EVENT_LOW_HEAP_MEMORY].level = EVENT_LEVEL_INFO;
  set_battery_event_level(EVENT_CONTACTOR_WATCHDOG_ACTIVE, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_CONTACTOR_WATCHDOG_FAILED, EVENT_LEVEL_WARNING);
  events.entries[EVENT_AUTOMATIC_PRECHARGE_FAILURE].level = EVENT_LEVEL_ERROR;
  set_battery_event_level(EVENT_INTERNAL_OPEN_FAULT, EVENT_LEVEL_ERROR);
  events.entries[EVENT_INVERTER_OPEN_CONTACTOR].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_MODBUS_INVERTER_MISSING].level = EVENT_LEVEL_ERROR;
  events.entries[EVENT_MODBUS_INVERTER_DETECTED].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_NO_ENABLE_DETECTED].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_INVERTER_OFF_GRID].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_ERROR_OPEN_CONTACTOR].level = EVENT_LEVEL_INFO;
  set_battery_event_level(EVENT_CELL_CRITICAL_UNDER_VOLTAGE, EVENT_LEVEL_ERROR);
  set_battery_event_level(EVENT_CELL_CRITICAL_OVER_VOLTAGE, EVENT_LEVEL_ERROR);
  set_battery_event_level(EVENT_CELL_UNDER_VOLTAGE, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_CELL_OVER_VOLTAGE, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_CELL_DEVIATION_HIGH, EVENT_LEVEL_WARNING);
  events.entries[EVENT_UNKNOWN_EVENT_SET].level = EVENT_LEVEL_ERROR;
  events.entries[EVENT_OTA_UPDATE].level = EVENT_LEVEL_UPDATE;
  events.entries[EVENT_OTA_UPDATE_TIMEOUT].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_OTA_ROLLBACK].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_RESTARTING].level = EVENT_LEVEL_UPDATE;  // Stops Fronius erroring out during restarts
  events.entries[EVENT_DUMMY_INFO].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_DUMMY_DEBUG].level = EVENT_LEVEL_DEBUG;
  events.entries[EVENT_DUMMY_WARNING].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_DUMMY_ERROR].level = EVENT_LEVEL_ERROR;
  events.entries[EVENT_PERSISTENT_SAVE_INFO].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_SMA_PAIRING].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RECOVERY_START].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_RECOVERY_END].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_RESET_UNKNOWN].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_POWERON].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_EXT].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_SW].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_PANIC].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_RESET_INT_WDT].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_RESET_TASK_WDT].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_RESET_WDT].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_RESET_DEEPSLEEP].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_BROWNOUT].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_SDIO].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_USB].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_JTAG].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_EFUSE].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_PWR_GLITCH].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_RESET_CPU_LOCKUP].level = EVENT_LEVEL_WARNING;
  set_battery_event_level(EVENT_RJXZS_LOG, EVENT_LEVEL_INFO);
  events.entries[EVENT_PAUSE_BEGIN].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_PAUSE_END].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_WIFI_CONNECT].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_WIFI_DISCONNECT].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_WIFI_AP_PASSWORD_DEFAULT].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_WIFI_AP_PROVISION_TIMEOUT].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_MQTT_CONNECT].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_MQTT_DISCONNECT].level = EVENT_LEVEL_INFO;
  events.entries[EVENT_EQUIPMENT_STOP].level = EVENT_LEVEL_ERROR;
  events.entries[EVENT_SD_INIT_FAILED].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_PERIODIC_BMS_RESET].level = EVENT_LEVEL_INFO;
  set_battery_event_level(EVENT_BMS_RESET_REQ_SUCCESS, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BMS_RESET_REQ_FAIL, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BATTERY_TEMP_DEVIATION_HIGH, EVENT_LEVEL_WARNING);
  set_battery_event_level(EVENT_BATTERY_REQUESTS_HEAT, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BATTERY_TOO_LOW_TO_HEAT, EVENT_LEVEL_INFO);
  set_battery_event_level(EVENT_BATTERY_COLD, EVENT_LEVEL_INFO);
  events.entries[EVENT_PERIODIC_BMS_RESET_FAILURE].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_GPIO_CONFLICT].level = EVENT_LEVEL_ERROR;
  events.entries[EVENT_GPIO_NOT_DEFINED].level = EVENT_LEVEL_ERROR;
  events.entries[EVENT_INVERTER_REBOOT_DECLINED].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_WEB_403].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_BALANCING_CANCELLED].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_BALANCING_NOT_STARTED].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_BALANCING_STOPPED_EARLY].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_BALANCING_NOT_CLOSED].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_SUPPLY_BATTERY_LOW].level = EVENT_LEVEL_WARNING;
  events.entries[EVENT_SUPPLY_AC_FAULT].level = EVENT_LEVEL_WARNING;
}

void set_event(EVENTS_ENUM_TYPE event, int16_t data) {
  set_event_internal(event, data, false);
}

/* The per-battery event variants are laid out as contiguous 1,2,3 triplets, so the concrete
   event for a pack is the EVENT_BATTERY_* variant plus (battery - 1). Nothing about that
   layout is enforced by the type system, so lock it at compile time: inserting or reordering
   an entry inside the block fails the build here rather than silently misdirecting events at
   runtime. Checking the two ends plus one interior triplet is enough, because the block is
   generated as whole triplets and its length is checked too. */
static_assert(EVENT_BATTERY2_FUSE == EVENT_BATTERY_FUSE + 1 && EVENT_BATTERY3_FUSE == EVENT_BATTERY_FUSE + 2,
              "Per-battery event variants must stay contiguous and in 1,2,3 order");
static_assert(EVENT_BATTERY2_OVERHEAT == EVENT_BATTERY_OVERHEAT + 1 &&
                  EVENT_BATTERY3_OVERHEAT == EVENT_BATTERY_OVERHEAT + 2,
              "Per-battery event variants must stay contiguous and in 1,2,3 order");
static_assert(EVENT_BATTERY2_TEMP_DEVIATION_HIGH == EVENT_BATTERY_TEMP_DEVIATION_HIGH + 1 &&
                  EVENT_BATTERY3_TEMP_DEVIATION_HIGH == EVENT_BATTERY_TEMP_DEVIATION_HIGH + 2,
              "Per-battery event variants must stay contiguous and in 1,2,3 order");
static_assert(EVENT_CELL_OVER_VOLTAGE_BAT2 == EVENT_CELL_OVER_VOLTAGE + 1 &&
                  EVENT_CELL_OVER_VOLTAGE_BAT3 == EVENT_CELL_OVER_VOLTAGE + 2,
              "Per-battery event variants must stay contiguous and in 1,2,3 order");
static_assert((EVENT_CAN_BATTERY3_MISSING - EVENT_BATTERY_FUSE + 1) % 3 == 0,
              "The per-battery event block must consist of whole 1,2,3 triplets");
static_assert(EVENT_BALANCING_START_BAT2 == EVENT_BALANCING_START + 1 &&
                  EVENT_BALANCING_START_BAT3 == EVENT_BALANCING_START + 2,
              "Per-battery event variants must stay contiguous and in 1,2,3 order");
static_assert(EVENT_BYD_CONTACTOR_CLOSE_BLOCKED_BAT2 == EVENT_BYD_CONTACTOR_CLOSE_BLOCKED + 1 &&
                  EVENT_BYD_CONTACTOR_CLOSE_BLOCKED_BAT3 == EVENT_BYD_CONTACTOR_CLOSE_BLOCKED + 2,
              "Per-battery event variants must stay contiguous and in 1,2,3 order");
static_assert(EVENT_CAN_BATTERY2_MISSING == EVENT_CAN_BATTERY_MISSING + 1 &&
                  EVENT_CAN_BATTERY3_MISSING == EVENT_CAN_BATTERY_MISSING + 2,
              "Per-battery event variants must stay contiguous and in 1,2,3 order");

/* Returns the pack a battery specific event belongs to (1/2/3), or 0 when the event is not
   battery specific. Derived from the enum, so it cannot disagree with the event that was set. */
uint8_t event_battery_number(EVENTS_ENUM_TYPE event) {
  if (event < EVENT_BATTERY_FUSE || event > EVENT_CAN_BATTERY3_MISSING) {
    return 0;
  }
  return static_cast<uint8_t>((event - EVENT_BATTERY_FUSE) % 3 + 1);
}

/* Map any per-battery variant back to its pack 1 base, so callers that only care about what
   the event means (the message text) handle one case label per event instead of three. */
static EVENTS_ENUM_TYPE battery_event_base(EVENTS_ENUM_TYPE event) {
  if (event < EVENT_BATTERY_FUSE || event > EVENT_CAN_BATTERY3_MISSING) {
    return event;
  }
  return static_cast<EVENTS_ENUM_TYPE>(event - (event - EVENT_BATTERY_FUSE) % 3);
}

/* Resolve the EVENT_BATTERY_* variant plus a pack number into the concrete event.
   Resolution is index arithmetic over the enum, so a bad argument would quietly land on an
   unrelated event. Anything that is not a EVENT_BATTERY_* base with a pack number of 1..3
   returns EVENT_NOF_EVENTS, which callers report rather than acting on. */
static EVENTS_ENUM_TYPE resolve_battery_event(EVENTS_ENUM_TYPE event, uint8_t battery) {
  const bool valid_base =
      (event >= EVENT_BATTERY_FUSE && event <= EVENT_CAN_BATTERY3_MISSING && (event - EVENT_BATTERY_FUSE) % 3 == 0);
  if (!valid_base || battery < 1 || battery > 3) {
    DEBUG_PRINTF("Bad battery event %d for battery %u\n", (int)event, (unsigned)battery);
    return EVENT_NOF_EVENTS;
  }
  return static_cast<EVENTS_ENUM_TYPE>(event + (battery - 1));
}

void set_event(EVENTS_ENUM_TYPE event, int16_t data, uint8_t battery) {
  const EVENTS_ENUM_TYPE resolved = resolve_battery_event(event, battery);
  if (resolved != EVENT_NOF_EVENTS) {
    set_event_internal(resolved, data, false);
  }
}

void set_event_latched(EVENTS_ENUM_TYPE event, int16_t data, uint8_t battery) {
  const EVENTS_ENUM_TYPE resolved = resolve_battery_event(event, battery);
  if (resolved != EVENT_NOF_EVENTS) {
    set_event_internal(resolved, data, true);
  }
}

void clear_event(EVENTS_ENUM_TYPE event, uint8_t battery) {
  const EVENTS_ENUM_TYPE resolved = resolve_battery_event(event, battery);
  if (resolved != EVENT_NOF_EVENTS) {
    clear_event(resolved);
  }
}

void set_event_latched(EVENTS_ENUM_TYPE event, int16_t data) {
  set_event_internal(event, data, true);
}

void clear_event(EVENTS_ENUM_TYPE event) {
  if (events.entries[event].state == EVENT_STATE_ACTIVE) {
    events.entries[event].state = EVENT_STATE_INACTIVE;
    update_event_level();
    update_bms_status();
  }
}

// Sets or clears an event according to the active flag.
void set_or_clear_event(EVENTS_ENUM_TYPE event, bool active, int16_t data) {
  const EVENTS_STATE_TYPE state = events.entries[event].state;
  const bool is_set = (state == EVENT_STATE_ACTIVE) || (state == EVENT_STATE_ACTIVE_LATCHED);
  if (active && !is_set) {
    set_event(event, data);
  } else if (!active && is_set) {
    clear_event(event);
  }
}

void ignore_can_errors_for(CAN_Interface interface, uint32_t duration_ms) {
  // Suppress the buffer-full / bus-error events of a single CAN interface for a while.
  if ((uint8_t)interface >= NO_CAN_INTERFACE) {
    return;
  }
  can_errors_ignore_until_ms[interface] = millis64() + duration_ms;
}

void reset_all_events() {
  for (uint16_t i = 0; i < EVENT_NOF_EVENTS; i++) {
    events.entries[i].data = 0;
    events.entries[i].state = EVENT_STATE_INACTIVE;
    events.entries[i].timestamp = 0;
    events.entries[i].occurences = 0;
    events.entries[i].MQTTpublished = false;  // Not published by default
  }
  events.level = EVENT_LEVEL_INFO;
  // Reassert any state-based events (such as equipment stop) which would need
  // to remain active.
  sync_state_events();
  update_bms_status();
}

// Lock to allow event resets from the webserver thread
static std::atomic<bool> event_reset_requested{false};

void request_reset_all_events() {
  event_reset_requested.store(true);
}

void handle_reset_all_events_request() {
  if (event_reset_requested.exchange(false)) {
    reset_all_events();
  }
}

void refresh_event_level() {
  update_event_level();
  update_bms_status();
}

void set_event_MQTTpublished(EVENTS_ENUM_TYPE event) {
  events.entries[event].MQTTpublished = true;
}

// "Balancing at full charge" of a Tesla LFP pack passes the cell delta as data. Other batteries pass 0 or a cell number
static String with_cell_delta(const char* text, int16_t data) {
  const bool is_delta = user_selected_battery_type == BatteryType::TeslaModel3Y && data > 0;
  return is_delta ? String(text) + ". Cell delta " + String(data) + " mV" : String(text);
}

static String get_event_base_message(EVENTS_ENUM_TYPE event) {
  // One label per event: the 2/3 variants share their base's text, the pack number is
  // appended by get_event_message_string().
  const int16_t data = events.entries[event].data;
  event = battery_event_base(event);
  switch (event) {
    case EVENT_CANMCP2518FD_INIT_FAILURE:
      return "CAN-FD initialization failed. Check hardware or bitrate settings";
    case EVENT_CANMCP2515_INIT_FAILURE:
      return "CAN-MCP addon initialization failed. Check hardware";
    case EVENT_CAN_NATIVE_BUFFER_FULL:
    case EVENT_CANMCP2515_BUFFER_FULL:
    case EVENT_CANFD_BUFFER_FULL:
    case EVENT_CANFD_2_BUFFER_FULL:
      return "CAN failed to send. Buffer full or no one on the bus to ACK the message!";
    case EVENT_TASK_OVERRUN:
      return "Task took too long to complete. CPU load might be too high. Info message, no action required.";
    case EVENT_THERMAL_RUNAWAY:
      return "THERMAL RUNAWAY! POTENTIAL FIRE OR EXPLOSION IMMINENT!";
    case EVENT_CAN_CORRUPTED_WARNING:
      return "High amount of corrupted CAN messages detected. Check CAN wire shielding!";
    case EVENT_CAN_NATIVE_BUS_ERROR:
    case EVENT_CANMCP2515_BUS_ERROR:
    case EVENT_CANFD_BUS_ERROR:
    case EVENT_CANFD_2_BUS_ERROR:
      return "Multiple CAN TX/RX errors. Check wiring!";
    case EVENT_CAN_BATTERY_DETECTED:
      return "Successfully communicating with battery. Battery detected!";
    case EVENT_CAN_BATTERY_MISSING:
      return "Battery not sending messages for the last 60 seconds. Check wiring!";
#ifndef SMALL_FLASH_DEVICE  // Only a charger raises these, and chargers are left out of the small flash devices
    case EVENT_CAN_CHARGER_DETECTED:
      return "Successfully communicating with charger. Charger detected!";
    case EVENT_CAN_CHARGER_MISSING:
      return "Charger not sending messages via CAN for the last 60 seconds. Check wiring!";
#endif  // SMALL_FLASH_DEVICE
    case EVENT_CAN_INVERTER_DETECTED:
      return "Successfully communicating with inverter. Inverter detected!";
    case EVENT_CAN_INVERTER_MISSING:
      return "Inverter not sending messages via CAN. Check wiring!";
    case EVENT_CONTACTOR_WELDED:
      return "Contactors sticking/welded. Inspect battery with caution!";
    case EVENT_CONTACTOR_OPEN:
      return "Battery decided to open contactors. Inspect battery!";
    case EVENT_CONTACTORS_NOT_CLOSED:
      return String("The battery did not close its contactors") +
             (data == 151 ? ": its isolation check failed (BMS_a151)" : "") +
             ". Open them, switch forced charging in the inverter off and close them again. If that does not help, use "
             "BMS Reset before closing";
    case EVENT_CHARGE_LIMIT_EXCEEDED:
      return "Inverter is charging faster than battery is allowing.";
    case EVENT_DISCHARGE_LIMIT_EXCEEDED:
      return "Inverter is discharging faster than battery is allowing.";
    case EVENT_WATER_INGRESS:
      return "Water leakage inside battery detected. Operation halted. Inspect battery!";
    case EVENT_12V_LOW:
      return "12V battery source below required voltage to safely close contactors. Inspect the supply/battery!";
    case EVENT_SOC_PLAUSIBILITY_ERROR:
      return "SOC reported by battery not plausible. Reset BMS!";
    case EVENT_SOC_UNAVAILABLE:
      return "SOC not sent by BMS. Check the BMS, some like RJXZS need the SOC calibrated via their app.";
    case EVENT_STALE_VALUE:
      return "Important values detected as stale. System might have locked up!";
    case EVENT_KWH_PLAUSIBILITY_ERROR:
      return "kWh remaining reported by battery not plausible. Battery needs cycling.";
    case EVENT_BALANCING_START:
      return with_cell_delta("Balancing has started", data);
    case EVENT_BALANCING_END:
      return with_cell_delta("Balancing has ended", data);
    case EVENT_BALANCING_CANCELLED:
      return with_cell_delta(
          "Balancing was cancelled. The current did not go below 1 A, so the contactors were not opened", data);
    case EVENT_BALANCING_NOT_STARTED:
      return with_cell_delta("Balancing did not start. See the main page for what to do", data);
    case EVENT_BALANCING_STOPPED_EARLY:
      return with_cell_delta("The battery stopped balancing before it was finished", data);
    case EVENT_BALANCING_NOT_CLOSED:
      return with_cell_delta(
          "The contactors were not closed automatically after balancing. Check the other events before you close them",
          data);
    case EVENT_BATTERY_EMPTY:
      return "Battery is completely discharged";
    case EVENT_BATTERY_FULL:
      return "Battery is fully charged";
    case EVENT_BATTERY_FUSE:
      return "Battery internal fuse blown. Inspect battery";
    case EVENT_BATTERY_FROZEN:
      return "Battery is too cold to operate optimally. Consider warming it up!";
    case EVENT_BATTERY_CAUTION:
      return "Battery has raised a general caution flag. Might want to inspect it closely.";
    case EVENT_BATTERY_CHG_STOP_REQ:
      return "Battery raised caution indicator AND requested charge stop. Inspect battery status!";
    case EVENT_BATTERY_DISCHG_STOP_REQ:
      return "Battery raised caution indicator AND requested discharge stop. Inspect battery status!";
    case EVENT_BATTERY_CHG_DISCHG_STOP_REQ:
      return "Battery raised caution indicator AND requested charge/discharge stop. Inspect battery status!";
    case EVENT_BATTERY_REQUESTS_HEAT:
      return "COLD BATTERY! Battery requesting heating pads to activate!";
    case EVENT_BATTERY_TOO_LOW_TO_HEAT:
      return "Battery is cold, but its charge is too low to power the heating pads. Charge the battery to allow "
             "heating!";
    case EVENT_BATTERY_COLD:
      return "Battery is cold. Power limits may be reduced until it warms up.";
    case EVENT_BATTERY_OVERHEAT:
      return "Battery overheated. Shutting down to prevent thermal runaway!";
    case EVENT_BATTERY_OVERVOLTAGE:
      return "Battery exceeding maximum design voltage. Discharge battery to prevent damage!";
    case EVENT_BATTERY_UNDERVOLTAGE:
      return "Battery under minimum design voltage. Charge battery to prevent damage!";
    case EVENT_BATTERY_VALUE_UNAVAILABLE:
      return "Battery measurement unavailable. Check 12V power supply and battery wiring!";
    case EVENT_BATTERY_TEMP_DEVIATION_HIGH:
      return "Battery temperature sensors reporting large difference between hottest and coldest cell!";
    case EVENT_BATTERY_ISOLATION:
      return "Battery reports isolation error. High voltage might be leaking to ground. Check battery!";
    case EVENT_BATTERY_SOC_RECALIBRATION:
      return "The BMS updated the HV battery State of Charge (SOC) by more than 3% based on SocByOcv.";
    case EVENT_BYD_AUTO_SOC_CALIBRATION:
      return "Auto SOC recalibration to 100% triggered. Data column shows drift% below 100%.";
    case EVENT_BYD_CHARGE_TERMINATED:
      return "Battery ended the charge itself and recalibrated SOC. Data column shows cell spread in tens of mV.";
    case EVENT_BYD_CONTACTOR_MISMATCH:
      return "Battery did not confirm the contactor command in time. Data: 2 = open not confirmed, 3 = close not "
             "confirmed, 4 = close retries exhausted, pack left open.";
    case EVENT_BYD_CONTACTOR_FORCE_OPEN:
      return "Contactors force-opened: pack current was not confirmed safe before the timeout. Data: 0 = current "
             "stayed high, 1 = no fresh current reading. Check the inverter ramped down.";
    case EVENT_BYD_CONTACTOR_OPEN_REQ:
      return "Contactor open commanded. Power is set to zero and the contactors open once current stops. Data: 1 = "
             "from an emergency stop saved across reboot.";
    case EVENT_BYD_CONTACTOR_CLOSE_REQ:
      return "Contactor close commanded. The battery precharges and closes its contactors. Data: 1 = cancelled a "
             "pending open.";
    case EVENT_BYD_CONTACTOR_CLOSE_BLOCKED:
      return "Contactor close blocked. Data bits: 1 = equipment stop, 2 = inverter denied, 4 = system fault.";
    case EVENT_BATTERY_SOC_RESET_SUCCESS:
      return "SOC reset routine was successful.";
    case EVENT_BATTERY_SOC_RESET_FAIL:
      return "SOC reset routine failed - check SOC is < 15 or > 90, and contactors are open.";
    case EVENT_VOLTAGE_DIFFERENCE_BAT2:
      return "Too large voltage diff between battery packs. Battery 2 join to DC bus deferred.";
    case EVENT_VOLTAGE_DIFFERENCE_BAT3:
      return "Too large voltage diff between battery packs. Battery 3 join to DC bus deferred.";
    case EVENT_SOH_DIFFERENCE:
      return "Large deviation in State of health between packs. Inspect battery.";
    case EVENT_SOH_LOW:
      return "State of health critically low. Battery internal resistance too high to continue. Recycle "
             "battery.";
    case EVENT_HVIL_FAILURE:
      return "Battery interlock loop broken. Check that high voltage / low voltage connectors are seated. "
             "Battery will be disabled!";
    case EVENT_LOW_HEAP_MEMORY:
      return "Memory almost full. Inform developers.";
    case EVENT_CONTACTOR_WATCHDOG_ACTIVE:
      return "Contactor watchdog: battery did not report engaged in time, running a recovery pulse "
             "(wakeup low/high) to clear the precharge error latch. Data: recovery attempt number.";
    case EVENT_CONTACTOR_WATCHDOG_FAILED:
      return "Contactor watchdog gave up: battery still failed to engage after all recovery attempts. "
             "Inspect battery/contactors!";
    case EVENT_AUTOMATIC_PRECHARGE_FAILURE:
      return "Automatic precharge FAILURE. Data: 0 = not completed in time, 1 = BMS reported a fault. Reboot emulator "
             "to retry!";
    case EVENT_INTERNAL_OPEN_FAULT:
      return "High voltage cable removed while battery running. Opening contactors!";
    case EVENT_INVERTER_OPEN_CONTACTOR:
      return "Inverter side opened contactors. Normal operation.";
    case EVENT_ERROR_OPEN_CONTACTOR:
      if (events.entries[event].data == 1) {
        return "Equipment stop: current did not stop within 7 seconds, contactors opened under load. Check that the "
               "inverter follows a pause!";
      }
      if (events.entries[event].data == 2) {
        return "Restart: current did not stop within 10 seconds, contactors opened under load. Check that the "
               "inverter follows a pause!";
      }
      return "Too much time spent in error state. Opening contactors, not safe to continue. "
             "Check other active ERROR code for reason. Reboot emulator after problem is solved!";
    case EVENT_MODBUS_INVERTER_MISSING:
      return "Inverter not communicating over Modbus/RS485. Inspect communication wiring!";
    case EVENT_MODBUS_INVERTER_DETECTED:
      return "Successfully communicating with inverter over Modbus/RS485. Inverter detected!";
    case EVENT_INVERTER_REBOOT_DECLINED: {
      String message =
          "Inverter asked the emulator to restart, but the request was declined. "
          "Enable 'Accept reboot command from inverter' in the settings if you want to allow it next time.";
#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)
      if (inverter_off_grid_keep_battery) {
        message += " While the inverter is off grid, a request is declined even with that setting on.";
      }
#endif  // HW_UNIFIED_S3 || UNIT_TEST
      return message;
    }
    case EVENT_NO_ENABLE_DETECTED:
      return "Inverter Enable line has not been active for a long time. Check Wiring!";
#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)  // Only the Unified firmware has the input that raises it
    case EVENT_INVERTER_OFF_GRID:
      return inverter_off_grid_keep_battery
                 ? "Inverter is running off grid. Battery maintenance skipped until back on grid."
                 : "Inverter is running off grid.";
#endif  // HW_UNIFIED_S3 || UNIT_TEST
    case EVENT_WEB_403:
      return "Forbidden webserver access blocked at least once in the last minute. "
             "Don't expose this device to the Internet!";
    case EVENT_CELL_CRITICAL_UNDER_VOLTAGE:
      return "CELL VOLTAGE CRITICALLY LOW! Not possible to continue. Inspect battery!";
    case EVENT_CELL_UNDER_VOLTAGE:
      return "Cell undervoltage. Further discharge not possible. Check balancing of cells";
    case EVENT_CELL_OVER_VOLTAGE:
      return "Cell overvoltage. Further charging not possible. Check balancing of cells";
    case EVENT_CELL_CRITICAL_OVER_VOLTAGE:
      return "CELL VOLTAGE CRITICALLY HIGH! Not possible to continue. Inspect battery!";
    case EVENT_CELL_DEVIATION_HIGH:
      return "Large cell voltage deviation! Check balancing of cells";
    case EVENT_UNKNOWN_EVENT_SET:
      return "An unknown event was set! Review your code!";
    case EVENT_DUMMY_INFO:
      return "The dummy info event was set!";  // Don't change this event message!
    case EVENT_DUMMY_DEBUG:
      return "The dummy debug event was set!";  // Don't change this event message!
    case EVENT_DUMMY_WARNING:
      return "The dummy warning event was set!";  // Don't change this event message!
    case EVENT_DUMMY_ERROR:
      return "The dummy error event was set!";  // Don't change this event message!
    case EVENT_PERSISTENT_SAVE_INFO:
      return "Failed to open the stored user settings. Settings may not be read or saved!";
    case EVENT_SMA_PAIRING:
      return "SMA inverter trying to pair, contactors will close and open according to Enable line";
    case EVENT_OTA_UPDATE:
      return "OTA update started!";
    case EVENT_OTA_UPDATE_TIMEOUT:
      return "OTA update timed out!";
    case EVENT_OTA_ROLLBACK:
      return "A firmware update did not start up and was rolled back. This board is running the previous firmware; "
             "the log line names which version failed.";
    case EVENT_RECOVERY_START:
      return "CAUTION! Emergency low charge recovery started! Make sure battery cells do not overheat!";
    case EVENT_RECOVERY_END:
      if (events.entries[event].data == 255) {
        return "Emergency charge recovery aborted, a cell is too low to charge safely. Inspect battery!";
      }
      return "Emergency charge recovery max time reached. Reboot and inspect if battery is able to continue normally";
    case EVENT_RESET_UNKNOWN:
      return "The board was reset unexpectedly, and reason can't be determined";
    case EVENT_RESET_POWERON:
      return "The board was reset from a power-on event. Normal operation";
    case EVENT_RESET_EXT:
      return "The board was reset from an external pin";
    case EVENT_RESET_SW:
      return "The board was reset via software, webserver or OTA. Normal operation";
    case EVENT_RESET_PANIC:
      return "The board was reset due to an exception or panic. Inform developers!";
    case EVENT_RESET_INT_WDT:
      return "The board was reset due to an interrupt watchdog timeout. Inform developers!";
    case EVENT_RESET_TASK_WDT:
      return "The board was reset due to a task watchdog timeout. Inform developers!";
    case EVENT_RESET_WDT:
      return "The board was reset due to other watchdog timeout. Inform developers!";
    case EVENT_RESET_DEEPSLEEP:
      return "The board was reset after exiting deep sleep mode";
    case EVENT_RESET_BROWNOUT:
      return "The board was reset due to a momentary low voltage condition. This is expected during certain "
             "operations like flashing via USB";
    case EVENT_RESET_SDIO:
      return "The board was reset over SDIO";
    case EVENT_RESET_USB:
      return "The board was reset by the USB peripheral";
    case EVENT_RESET_JTAG:
      return "The board was reset by JTAG";
    case EVENT_RESET_EFUSE:
      return "The board was reset due to an efuse error";
    case EVENT_RESET_PWR_GLITCH:
      return "The board was reset due to a detected power glitch";
    case EVENT_RESET_CPU_LOCKUP:
      return "The board was reset due to CPU lockup. Inform developers!";
    case EVENT_RESTARTING:
      return "The emulator is restarting.";
    case EVENT_RJXZS_LOG:
      return "Error code active in RJXZS BMS. Clear via their smartphone app!";
    case EVENT_PAUSE_BEGIN:
      return "The emulator is trying to pause the battery.";
    case EVENT_PAUSE_END:
      return "The emulator is attempting to resume battery operation from pause.";
    case EVENT_WIFI_CONNECT:
      return "Wi-Fi connected.";
    case EVENT_WIFI_DISCONNECT:
      return "Wi-Fi disconnected.";
    case EVENT_WIFI_AP_PASSWORD_DEFAULT:
      return "The AP will be disabled 5 minutes after it started, once no device is connected to it. Change default "
             "password to keep AP constantly on!";
    case EVENT_WIFI_AP_PROVISION_TIMEOUT:
      return "Wi-Fi AP disabled due to cybersecurity concern. Change default password to keep AP "
             "constantly on! Reboot/Hold BOOT button 5-15 seconds to re-enable AP temporarily.";
    case EVENT_MQTT_CONNECT:
      return "MQTT connected.";
    case EVENT_MQTT_DISCONNECT:
      return "MQTT disconnected.";
    case EVENT_EQUIPMENT_STOP:
      return "User requested stop, via equipment stop circuit, webserver Open Contactor button or MQTT";
    case EVENT_SD_INIT_FAILED:
      return "SD card initialization failed, check hardware. Power must be removed to reset the SD card.";
    case EVENT_PERIODIC_BMS_RESET:
      return "BMS reset event completed.";
    case EVENT_PERIODIC_BMS_RESET_FAILURE:
      return "BMS reset aborted - contactors were still under load.";
    case EVENT_BMS_RESET_REQ_SUCCESS:
      return "BMS reset request completed successfully.";
    case EVENT_BMS_RESET_REQ_FAIL:
      return "BMS reset request failed - check contactors are open.";
    case EVENT_GPIO_CONFLICT:
      return "GPIO Pin Conflict: The pin used by '" + esp32hal->failed_allocator() + "' is already allocated by '" +
             esp32hal->conflicting_allocator() + "'. Please check your configuration and assign different pins.";
    case EVENT_GPIO_NOT_DEFINED:
      return "Missing GPIO Assignment: The component '" + esp32hal->failed_allocator() +
             "' requires a GPIO pin this board does not assign to it. Check the board's pin options in the settings, "
             "or its board configuration.";
#ifdef HW_UNIFIED_S3  // Only the Unified firmware has the power supply alarm inputs that raise these
    case EVENT_SUPPLY_BATTERY_LOW:
      return "Power supply reports its backup battery low. Without AC mains the emulator will soon lose power!";
    case EVENT_SUPPLY_AC_FAULT:
      return "Power supply reports AC mains failure. The emulator is running from the supply's backup battery.";
#endif  // HW_UNIFIED_S3
    default:
      return "";
  }
}

String get_event_message_string(EVENTS_ENUM_TYPE event) {
  String message = get_event_base_message(event);
  /* The three variants of a battery event share one message string, so name the pack here
     rather than storing three near-identical literals each in flash. 0 = not battery specific.

     The pack is only named when there is more than one to tell apart: on a single battery
     install, which is the common case, "(Battery 1)" on every message is noise. Packs 2 and 3
     always name themselves - their events cannot fire unless that pack exists - so only the
     pack 1 suffix is conditional. */
  const uint8_t battery = event_battery_number(event);
  if (battery > 1 || (battery == 1 && datalayer.system.info.configured_batteries > 1)) {
    // Built into a plain buffer and appended as const char*. The native unit-test build
    // (test/emul/WString.h) only provides String::operator+=(const String&/std::string/const char*),
    // and has no F() macro, so the Arduino-only integer and char overloads cannot be used here.
    char suffix[16];
    snprintf(suffix, sizeof(suffix), " (Battery %u)", (unsigned)battery);
    message += suffix;
  }
  return message;
}

const char* get_event_enum_string(EVENTS_ENUM_TYPE event) {
  // Return the event name but skip "EVENT_" that should always be first
  return EVENTS_ENUM_TYPE_STRING[event] + 6;
}

const char* get_event_level_string(EVENTS_ENUM_TYPE event) {
  // Return the event level but skip "EVENT_LEVEL_" that should always be first
  return EVENTS_LEVEL_TYPE_STRING[effective_level(event)] + 12;
}

const char* get_event_level_string(EVENTS_LEVEL_TYPE event_level) {
  // Return the event level but skip "EVENT_LEVEL_" that should always be first
  return EVENTS_LEVEL_TYPE_STRING[event_level] + 12;
}

const EVENTS_STRUCT_TYPE* get_event_pointer(EVENTS_ENUM_TYPE event) {
  return &events.entries[event];
}

EVENTS_LEVEL_TYPE get_event_level(void) {
  return events.level;
}

EVENTS_LEVEL_TYPE get_event_level(EVENTS_ENUM_TYPE event) {
  return effective_level(event);
}

pack_contactors_enum get_pack_contactors() {
  return std::max({datalayer.battery.status.pack_contactors, datalayer.battery2.status.pack_contactors,
                   datalayer.battery3.status.pack_contactors});
}

EMULATOR_STATUS get_emulator_status() {
  // The events alone would say OK while the contactors in the pack are open
  const pack_contactors_enum contactors = get_pack_contactors();
  if (contactors > PACK_CONTACTORS_CLOSED && events.level <= EVENT_LEVEL_WARNING) {
    return contactors == PACK_CONTACTORS_NOT_CLOSED ? EMULATOR_STATUS::STATUS_ERROR : EMULATOR_STATUS::STATUS_WARNING;
  }
  switch (events.level) {
    case EVENT_LEVEL_DEBUG:
    case EVENT_LEVEL_INFO:
      return EMULATOR_STATUS::STATUS_OK;
    case EVENT_LEVEL_WARNING:
      return EMULATOR_STATUS::STATUS_WARNING;
    case EVENT_LEVEL_UPDATE:
      return EMULATOR_STATUS::STATUS_UPDATING;
    case EVENT_LEVEL_ERROR:
      return EMULATOR_STATUS::STATUS_ERROR;
    default:
      return EMULATOR_STATUS::STATUS_OK;
  }
}

const char* get_emulator_status_string(EMULATOR_STATUS status) {
  // Return the status string but skip "STATUS_" that should always be first
  return EMULATOR_STATUS_STRING[status] + 7;
}

/* Local functions */

// True if 'event' is one of the two comm-error events belonging to 'interface'.
static bool is_can_error_of_interface(EVENTS_ENUM_TYPE event, CAN_Interface interface) {
  switch (interface) {
    case CAN_NATIVE:
      return event == EVENT_CAN_NATIVE_BUFFER_FULL || event == EVENT_CAN_NATIVE_BUS_ERROR;
    case CANFD_NATIVE:  // routed through the MCP2518 path, shares the CANFD events
    case CANFD_ADDON_MCP2518:
      return event == EVENT_CANFD_BUFFER_FULL || event == EVENT_CANFD_BUS_ERROR;
    case CAN_ADDON_MCP2515:
      return event == EVENT_CANMCP2515_BUFFER_FULL || event == EVENT_CANMCP2515_BUS_ERROR;
    case CANFD_ADDON_MCP2518_2:
      return event == EVENT_CANFD_2_BUFFER_FULL || event == EVENT_CANFD_2_BUS_ERROR;
    default:
      return false;
  }
}

// Returns true while any interface has an open ignore window that 'event' belongs to.
// Checked per interface so several windows can be active at once.
static bool can_error_ignored(EVENTS_ENUM_TYPE event) {
  uint64_t now = millis64();
  for (uint8_t i = 0; i < NO_CAN_INTERFACE; i++) {
    if (can_errors_ignore_until_ms[i] > now && is_can_error_of_interface(event, (CAN_Interface)i)) {
      return true;
    }
  }
  return false;
}

static void set_event_internal(EVENTS_ENUM_TYPE event, int16_t data, bool latched) {
  // Just some defensive stuff if someone sets an unknown event
  if (event >= EVENT_NOF_EVENTS) {
    event = EVENT_UNKNOWN_EVENT_SET;
  }

  // Drop transient CAN comm errors on the specified interface
  if (can_error_ignored(event)) {
    return;
  }

  // Store the payload before the logging below, so the log and syslog lines carry this
  // occurrence's value rather than the previous one's.
  events.entries[event].data = data;

  // If the event is already set, no reason to continue
  if ((events.entries[event].state != EVENT_STATE_ACTIVE) &&
      (events.entries[event].state != EVENT_STATE_ACTIVE_LATCHED)) {
    events.entries[event].MQTTpublished = false;

    LOG_SET_NEXT_SEVERITY(event_syslog_severity(event));
    DEBUG_PRINTF("%s (event)\n", get_event_message_string(event).c_str());
  }

  // We should set the event, update event info. The counter stops at its maximum instead of
  // wrapping: back at 0 the event would drop off the events page, MQTT and ESP-NOW, which all
  // skip the events that never occurred.
  if (events.entries[event].occurences < UINT8_MAX) {
    events.entries[event].occurences++;
  }
  events.entries[event].timestamp = millis64();
  // Check if the event is latching
  events.entries[event].state = latched ? EVENT_STATE_ACTIVE_LATCHED : EVENT_STATE_ACTIVE;

  // Update event level, only upwards. Downward changes are done in Software.ino:loop()
  events.level = (EVENTS_LEVEL_TYPE)max(events.level, effective_level(event));

  update_bms_status();
}

static void update_bms_status(void) {
  switch (events.level) {
    case EVENT_LEVEL_INFO:
    case EVENT_LEVEL_WARNING:
    case EVENT_LEVEL_DEBUG:
      datalayer.system.status.system_status = ACTIVE;
      break;
    case EVENT_LEVEL_UPDATE:
      datalayer.system.status.system_status = UPDATING;
      break;
    case EVENT_LEVEL_ERROR:
      // Normally FAULT mode is set if a catastrophic event has triggered, but incase user has forced a recovery charge, we override any FAULT and continue temporarily in active mode
      if (datalayer.battery_settings.user_requests_forced_charging_recovery_mode) {
        datalayer.system.status.system_status = ACTIVE;  //Edge case which is active for 30min max
      } else {
        datalayer.system.status.system_status = FAULT;  //We will in 99.999% of the time go here
      }
      break;
    default:
      break;
  }
}

// Function to compare events by timestamp descending
bool compareEventsByTimestampDesc(const EventData& a, const EventData& b) {
  return a.event_pointer->timestamp > b.event_pointer->timestamp;
}

// Function to compare events by timestamp ascending
bool compareEventsByTimestampAsc(const EventData& a, const EventData& b) {
  return a.event_pointer->timestamp < b.event_pointer->timestamp;
}

static void update_event_level(void) {
  EVENTS_LEVEL_TYPE temporary_level = EVENT_LEVEL_INFO;
  for (uint8_t i = 0u; i < EVENT_NOF_EVENTS; i++) {
    if ((events.entries[i].state == EVENT_STATE_ACTIVE) || (events.entries[i].state == EVENT_STATE_ACTIVE_LATCHED)) {
      temporary_level = (EVENTS_LEVEL_TYPE)max(effective_level((EVENTS_ENUM_TYPE)i), temporary_level);
    }
  }
  events.level = temporary_level;
}
