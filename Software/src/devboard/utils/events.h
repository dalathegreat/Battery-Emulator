#ifndef __EVENTS_H__
#define __EVENTS_H__

#include <WString.h>
#include <stdint.h>
#include "millis64.h"
#include "types.h"

#define GENERATE_ENUM(ENUM) ENUM,
#define GENERATE_STRING(STRING) #STRING,

/* NOTE ON THE PER-BATTERY EVENTS BELOW
   Every battery specific event exists once per pack. Pack 1 carries no digit and packs 2 and 3
   are suffixed, matching EVENT_CANFD_BUFFER_FULL / EVENT_CANFD_2_BUFFER_FULL and
   EVENT_VOLTAGE_DIFFERENCE_BAT2 elsewhere in this enum. So EVENT_BATTERY_OVERHEAT means battery
   1 specifically, not "some battery" -- these names are published verbatim over MQTT, ESP-NOW
   and the events page, and single battery installations are the overwhelmingly common case, so
   keeping pack 1 unsuffixed keeps existing integrations working.

   The three variants of an event MUST stay contiguous and in 1,2,3 order: set_event(event, data,
   battery) resolves the concrete event by adding (battery - 1) to the unsuffixed variant.
   Inserting anything between them, or reordering them, silently misdirects events -- the
   static_asserts in events.cpp fail the build if that happens. Keep EVENT_BATTERY_FUSE first and
   EVENT_CAN_BATTERY3_MISSING last; set_event() uses both as range bounds.

   The three variants do not have to share a level: EVENT_CAN_BATTERY_MISSING is an error while
   its 2/3 variants are warnings, because losing the main pack stops the system and losing a
   secondary one does not. Only the position in this block has to follow the 1,2,3 rule.

   Events whose name already carries the subject (EVENT_BATTERY_*) take the digit on that noun.
   The rest take a _BAT2/_BAT3 suffix, matching EVENT_VOLTAGE_DIFFERENCE_BAT2 above, because
   there is no noun to inflect in names like EVENT_12V_LOW. Pack 1 keeps its exact original name
   in every case, so existing MQTT/ESP-NOW consumers and event-page filters keep working.

   Anything a battery driver raises belongs in this block: driver code is per-instance, so the
   same line runs for pack 1, 2 and 3. An event raised from a driver but left outside the block
   is reported without saying which pack raised it. The same holds for the checks safety.cpp runs
   on every pack, such as the cell voltage limits.

   EVENT_BATTERY_EMPTY and EVENT_BATTERY_FULL stay outside the block on purpose: they describe the
   installation, never one pack. safety.cpp alone raises them, from the SOC the inverter is sent and
   from any pack on the DC link whose BMS reports it full or empty. A driver reports that through
   status.bms_reports_full / bms_reports_empty rather than raising the events itself. */
#define EVENTS_ENUM_TYPE(XX)                 \
  XX(EVENT_CANMCP2518FD_INIT_FAILURE)        \
  XX(EVENT_CANMCP2515_INIT_FAILURE)          \
  XX(EVENT_CANFD_BUFFER_FULL)                \
  XX(EVENT_CANFD_2_BUFFER_FULL)              \
  XX(EVENT_CANMCP2515_BUFFER_FULL)           \
  XX(EVENT_CAN_CORRUPTED_WARNING)            \
  XX(EVENT_CAN_CHARGER_DETECTED)             \
  XX(EVENT_CAN_CHARGER_MISSING)              \
  XX(EVENT_CAN_INVERTER_DETECTED)            \
  XX(EVENT_CAN_INVERTER_MISSING)             \
  XX(EVENT_CAN_NATIVE_BUFFER_FULL)           \
  XX(EVENT_CAN_NATIVE_BUS_ERROR)             \
  XX(EVENT_CANMCP2515_BUS_ERROR)             \
  XX(EVENT_CANFD_BUS_ERROR)                  \
  XX(EVENT_CANFD_2_BUS_ERROR)                \
  XX(EVENT_BATTERY_EMPTY)                    \
  XX(EVENT_BATTERY_FULL)                     \
  XX(EVENT_BATTERY_FUSE)                     \
  XX(EVENT_BATTERY2_FUSE)                    \
  XX(EVENT_BATTERY3_FUSE)                    \
  XX(EVENT_BATTERY_FROZEN)                   \
  XX(EVENT_BATTERY2_FROZEN)                  \
  XX(EVENT_BATTERY3_FROZEN)                  \
  XX(EVENT_BATTERY_CAUTION)                  \
  XX(EVENT_BATTERY2_CAUTION)                 \
  XX(EVENT_BATTERY3_CAUTION)                 \
  XX(EVENT_BATTERY_CHG_STOP_REQ)             \
  XX(EVENT_BATTERY2_CHG_STOP_REQ)            \
  XX(EVENT_BATTERY3_CHG_STOP_REQ)            \
  XX(EVENT_BATTERY_DISCHG_STOP_REQ)          \
  XX(EVENT_BATTERY2_DISCHG_STOP_REQ)         \
  XX(EVENT_BATTERY3_DISCHG_STOP_REQ)         \
  XX(EVENT_BATTERY_CHG_DISCHG_STOP_REQ)      \
  XX(EVENT_BATTERY2_CHG_DISCHG_STOP_REQ)     \
  XX(EVENT_BATTERY3_CHG_DISCHG_STOP_REQ)     \
  XX(EVENT_CHARGE_LIMIT_EXCEEDED)            \
  XX(EVENT_CHARGE_LIMIT_EXCEEDED_BAT2)       \
  XX(EVENT_CHARGE_LIMIT_EXCEEDED_BAT3)       \
  XX(EVENT_DISCHARGE_LIMIT_EXCEEDED)         \
  XX(EVENT_DISCHARGE_LIMIT_EXCEEDED_BAT2)    \
  XX(EVENT_DISCHARGE_LIMIT_EXCEEDED_BAT3)    \
  XX(EVENT_BATTERY_OVERHEAT)                 \
  XX(EVENT_BATTERY2_OVERHEAT)                \
  XX(EVENT_BATTERY3_OVERHEAT)                \
  XX(EVENT_BATTERY_OVERVOLTAGE)              \
  XX(EVENT_BATTERY2_OVERVOLTAGE)             \
  XX(EVENT_BATTERY3_OVERVOLTAGE)             \
  XX(EVENT_BATTERY_UNDERVOLTAGE)             \
  XX(EVENT_BATTERY2_UNDERVOLTAGE)            \
  XX(EVENT_BATTERY3_UNDERVOLTAGE)            \
  XX(EVENT_BATTERY_VALUE_UNAVAILABLE)        \
  XX(EVENT_BATTERY2_VALUE_UNAVAILABLE)       \
  XX(EVENT_BATTERY3_VALUE_UNAVAILABLE)       \
  XX(EVENT_BATTERY_ISOLATION)                \
  XX(EVENT_BATTERY2_ISOLATION)               \
  XX(EVENT_BATTERY3_ISOLATION)               \
  XX(EVENT_BATTERY_REQUESTS_HEAT)            \
  XX(EVENT_BATTERY2_REQUESTS_HEAT)           \
  XX(EVENT_BATTERY3_REQUESTS_HEAT)           \
  XX(EVENT_BATTERY_TOO_LOW_TO_HEAT)          \
  XX(EVENT_BATTERY2_TOO_LOW_TO_HEAT)         \
  XX(EVENT_BATTERY3_TOO_LOW_TO_HEAT)         \
  XX(EVENT_BATTERY_COLD)                     \
  XX(EVENT_BATTERY2_COLD)                    \
  XX(EVENT_BATTERY3_COLD)                    \
  XX(EVENT_BATTERY_SOC_RECALIBRATION)        \
  XX(EVENT_BATTERY2_SOC_RECALIBRATION)       \
  XX(EVENT_BATTERY3_SOC_RECALIBRATION)       \
  XX(EVENT_BATTERY_SOC_RESET_SUCCESS)        \
  XX(EVENT_BATTERY2_SOC_RESET_SUCCESS)       \
  XX(EVENT_BATTERY3_SOC_RESET_SUCCESS)       \
  XX(EVENT_BATTERY_SOC_RESET_FAIL)           \
  XX(EVENT_BATTERY2_SOC_RESET_FAIL)          \
  XX(EVENT_BATTERY3_SOC_RESET_FAIL)          \
  XX(EVENT_BATTERY_TEMP_DEVIATION_HIGH)      \
  XX(EVENT_BATTERY2_TEMP_DEVIATION_HIGH)     \
  XX(EVENT_BATTERY3_TEMP_DEVIATION_HIGH)     \
  XX(EVENT_CELL_CRITICAL_UNDER_VOLTAGE)      \
  XX(EVENT_CELL_CRITICAL_UNDER_VOLTAGE_BAT2) \
  XX(EVENT_CELL_CRITICAL_UNDER_VOLTAGE_BAT3) \
  XX(EVENT_CELL_CRITICAL_OVER_VOLTAGE)       \
  XX(EVENT_CELL_CRITICAL_OVER_VOLTAGE_BAT2)  \
  XX(EVENT_CELL_CRITICAL_OVER_VOLTAGE_BAT3)  \
  XX(EVENT_CELL_UNDER_VOLTAGE)               \
  XX(EVENT_CELL_UNDER_VOLTAGE_BAT2)          \
  XX(EVENT_CELL_UNDER_VOLTAGE_BAT3)          \
  XX(EVENT_CELL_OVER_VOLTAGE)                \
  XX(EVENT_CELL_OVER_VOLTAGE_BAT2)           \
  XX(EVENT_CELL_OVER_VOLTAGE_BAT3)           \
  XX(EVENT_CELL_DEVIATION_HIGH)              \
  XX(EVENT_CELL_DEVIATION_HIGH_BAT2)         \
  XX(EVENT_CELL_DEVIATION_HIGH_BAT3)         \
  XX(EVENT_BALANCING_START)                  \
  XX(EVENT_BALANCING_START_BAT2)             \
  XX(EVENT_BALANCING_START_BAT3)             \
  XX(EVENT_BALANCING_END)                    \
  XX(EVENT_BALANCING_END_BAT2)               \
  XX(EVENT_BALANCING_END_BAT3)               \
  XX(EVENT_12V_LOW)                          \
  XX(EVENT_12V_LOW_BAT2)                     \
  XX(EVENT_12V_LOW_BAT3)                     \
  XX(EVENT_HVIL_FAILURE)                     \
  XX(EVENT_HVIL_FAILURE_BAT2)                \
  XX(EVENT_HVIL_FAILURE_BAT3)                \
  XX(EVENT_CONTACTOR_WELDED)                 \
  XX(EVENT_CONTACTOR_WELDED_BAT2)            \
  XX(EVENT_CONTACTOR_WELDED_BAT3)            \
  XX(EVENT_CONTACTOR_OPEN)                   \
  XX(EVENT_CONTACTOR_OPEN_BAT2)              \
  XX(EVENT_CONTACTOR_OPEN_BAT3)              \
  XX(EVENT_CONTACTOR_WATCHDOG_ACTIVE)        \
  XX(EVENT_CONTACTOR_WATCHDOG_ACTIVE_BAT2)   \
  XX(EVENT_CONTACTOR_WATCHDOG_ACTIVE_BAT3)   \
  XX(EVENT_CONTACTOR_WATCHDOG_FAILED)        \
  XX(EVENT_CONTACTOR_WATCHDOG_FAILED_BAT2)   \
  XX(EVENT_CONTACTOR_WATCHDOG_FAILED_BAT3)   \
  XX(EVENT_WATER_INGRESS)                    \
  XX(EVENT_WATER_INGRESS_BAT2)               \
  XX(EVENT_WATER_INGRESS_BAT3)               \
  XX(EVENT_THERMAL_RUNAWAY)                  \
  XX(EVENT_THERMAL_RUNAWAY_BAT2)             \
  XX(EVENT_THERMAL_RUNAWAY_BAT3)             \
  XX(EVENT_INTERNAL_OPEN_FAULT)              \
  XX(EVENT_INTERNAL_OPEN_FAULT_BAT2)         \
  XX(EVENT_INTERNAL_OPEN_FAULT_BAT3)         \
  XX(EVENT_STALE_VALUE)                      \
  XX(EVENT_STALE_VALUE_BAT2)                 \
  XX(EVENT_STALE_VALUE_BAT3)                 \
  XX(EVENT_SOC_UNAVAILABLE)                  \
  XX(EVENT_SOC_UNAVAILABLE_BAT2)             \
  XX(EVENT_SOC_UNAVAILABLE_BAT3)             \
  XX(EVENT_SOC_PLAUSIBILITY_ERROR)           \
  XX(EVENT_SOC_PLAUSIBILITY_ERROR_BAT2)      \
  XX(EVENT_SOC_PLAUSIBILITY_ERROR_BAT3)      \
  XX(EVENT_KWH_PLAUSIBILITY_ERROR)           \
  XX(EVENT_KWH_PLAUSIBILITY_ERROR_BAT2)      \
  XX(EVENT_KWH_PLAUSIBILITY_ERROR_BAT3)      \
  XX(EVENT_PID_FAILED)                       \
  XX(EVENT_PID_FAILED_BAT2)                  \
  XX(EVENT_PID_FAILED_BAT3)                  \
  XX(EVENT_RJXZS_LOG)                        \
  XX(EVENT_RJXZS_LOG_BAT2)                   \
  XX(EVENT_RJXZS_LOG_BAT3)                   \
  XX(EVENT_BMS_RESET_REQ_SUCCESS)            \
  XX(EVENT_BMS_RESET_REQ_SUCCESS_BAT2)       \
  XX(EVENT_BMS_RESET_REQ_SUCCESS_BAT3)       \
  XX(EVENT_BMS_RESET_REQ_FAIL)               \
  XX(EVENT_BMS_RESET_REQ_FAIL_BAT2)          \
  XX(EVENT_BMS_RESET_REQ_FAIL_BAT3)          \
  XX(EVENT_HVP_RESET_REQ_SUCCESS)            \
  XX(EVENT_HVP_RESET_REQ_SUCCESS_BAT2)       \
  XX(EVENT_HVP_RESET_REQ_SUCCESS_BAT3)       \
  XX(EVENT_HVP_RESET_REQ_FAIL)               \
  XX(EVENT_HVP_RESET_REQ_FAIL_BAT2)          \
  XX(EVENT_HVP_RESET_REQ_FAIL_BAT3)          \
  XX(EVENT_PCS_RESET_REQ_SUCCESS)            \
  XX(EVENT_PCS_RESET_REQ_SUCCESS_BAT2)       \
  XX(EVENT_PCS_RESET_REQ_SUCCESS_BAT3)       \
  XX(EVENT_PCS_RESET_REQ_FAIL)               \
  XX(EVENT_PCS_RESET_REQ_FAIL_BAT2)          \
  XX(EVENT_PCS_RESET_REQ_FAIL_BAT3)          \
  XX(EVENT_ISOLATION_CLEAR_REQ)              \
  XX(EVENT_ISOLATION_CLEAR_REQ_BAT2)         \
  XX(EVENT_ISOLATION_CLEAR_REQ_BAT3)         \
  XX(EVENT_ISOLATION_CLEAR_SUCCESS)          \
  XX(EVENT_ISOLATION_CLEAR_SUCCESS_BAT2)     \
  XX(EVENT_ISOLATION_CLEAR_SUCCESS_BAT3)     \
  XX(EVENT_ISOLATION_CLEAR_FAIL)             \
  XX(EVENT_ISOLATION_CLEAR_FAIL_BAT2)        \
  XX(EVENT_ISOLATION_CLEAR_FAIL_BAT3)        \
  XX(EVENT_BYD_AUTO_SOC_CALIBRATION)         \
  XX(EVENT_BYD_AUTO_SOC_CALIBRATION_BAT2)    \
  XX(EVENT_BYD_AUTO_SOC_CALIBRATION_BAT3)    \
  XX(EVENT_BYD_CHARGE_TERMINATED)            \
  XX(EVENT_BYD_CHARGE_TERMINATED_BAT2)       \
  XX(EVENT_BYD_CHARGE_TERMINATED_BAT3)       \
  XX(EVENT_BYD_CONTACTOR_MISMATCH)           \
  XX(EVENT_BYD_CONTACTOR_MISMATCH_BAT2)      \
  XX(EVENT_BYD_CONTACTOR_MISMATCH_BAT3)      \
  XX(EVENT_BYD_CONTACTOR_FORCE_OPEN)         \
  XX(EVENT_BYD_CONTACTOR_FORCE_OPEN_BAT2)    \
  XX(EVENT_BYD_CONTACTOR_FORCE_OPEN_BAT3)    \
  XX(EVENT_BYD_CONTACTOR_OPEN_REQ)           \
  XX(EVENT_BYD_CONTACTOR_OPEN_REQ_BAT2)      \
  XX(EVENT_BYD_CONTACTOR_OPEN_REQ_BAT3)      \
  XX(EVENT_BYD_CONTACTOR_CLOSE_REQ)          \
  XX(EVENT_BYD_CONTACTOR_CLOSE_REQ_BAT2)     \
  XX(EVENT_BYD_CONTACTOR_CLOSE_REQ_BAT3)     \
  XX(EVENT_BYD_CONTACTOR_CLOSE_BLOCKED)      \
  XX(EVENT_BYD_CONTACTOR_CLOSE_BLOCKED_BAT2) \
  XX(EVENT_BYD_CONTACTOR_CLOSE_BLOCKED_BAT3) \
  XX(EVENT_CAN_BATTERY_DETECTED)             \
  XX(EVENT_CAN_BATTERY2_DETECTED)            \
  XX(EVENT_CAN_BATTERY3_DETECTED)            \
  XX(EVENT_CAN_BATTERY_MISSING)              \
  XX(EVENT_CAN_BATTERY2_MISSING)             \
  XX(EVENT_CAN_BATTERY3_MISSING)             \
  XX(EVENT_VOLTAGE_DIFFERENCE_BAT2)          \
  XX(EVENT_VOLTAGE_DIFFERENCE_BAT3)          \
  XX(EVENT_SOH_DIFFERENCE)                   \
  XX(EVENT_SOH_LOW)                          \
  XX(EVENT_LOW_HEAP_MEMORY)                  \
  XX(EVENT_PRECHARGE_FAILURE)                \
  XX(EVENT_INVERTER_OPEN_CONTACTOR)          \
  XX(EVENT_INTERFACE_MISSING)                \
  XX(EVENT_MODBUS_INVERTER_MISSING)          \
  XX(EVENT_MODBUS_INVERTER_DETECTED)         \
  XX(EVENT_NO_ENABLE_DETECTED)               \
  XX(EVENT_ERROR_OPEN_CONTACTOR)             \
  XX(EVENT_UNKNOWN_EVENT_SET)                \
  XX(EVENT_OTA_UPDATE)                       \
  XX(EVENT_OTA_UPDATE_TIMEOUT)               \
  XX(EVENT_OTA_ROLLBACK)                     \
  XX(EVENT_RESTARTING)                       \
  XX(EVENT_DUMMY_INFO)                       \
  XX(EVENT_DUMMY_DEBUG)                      \
  XX(EVENT_DUMMY_WARNING)                    \
  XX(EVENT_DUMMY_ERROR)                      \
  XX(EVENT_PERSISTENT_SAVE_INFO)             \
  XX(EVENT_SERIAL_RX_WARNING)                \
  XX(EVENT_SERIAL_RX_FAILURE)                \
  XX(EVENT_SERIAL_TX_FAILURE)                \
  XX(EVENT_SERIAL_TRANSMITTER_FAILURE)       \
  XX(EVENT_SMA_PAIRING)                      \
  XX(EVENT_TASK_OVERRUN)                     \
  XX(EVENT_RECOVERY_START)                   \
  XX(EVENT_RECOVERY_END)                     \
  XX(EVENT_RESET_UNKNOWN)                    \
  XX(EVENT_RESET_POWERON)                    \
  XX(EVENT_RESET_EXT)                        \
  XX(EVENT_RESET_SW)                         \
  XX(EVENT_RESET_PANIC)                      \
  XX(EVENT_RESET_INT_WDT)                    \
  XX(EVENT_RESET_TASK_WDT)                   \
  XX(EVENT_RESET_WDT)                        \
  XX(EVENT_RESET_DEEPSLEEP)                  \
  XX(EVENT_RESET_BROWNOUT)                   \
  XX(EVENT_RESET_SDIO)                       \
  XX(EVENT_RESET_USB)                        \
  XX(EVENT_RESET_JTAG)                       \
  XX(EVENT_RESET_EFUSE)                      \
  XX(EVENT_RESET_PWR_GLITCH)                 \
  XX(EVENT_RESET_CPU_LOCKUP)                 \
  XX(EVENT_PAUSE_BEGIN)                      \
  XX(EVENT_PAUSE_END)                        \
  XX(EVENT_WIFI_CONNECT)                     \
  XX(EVENT_WIFI_DISCONNECT)                  \
  XX(EVENT_WIFI_AP_PASSWORD_DEFAULT)         \
  XX(EVENT_WIFI_AP_PROVISION_TIMEOUT)        \
  XX(EVENT_MQTT_CONNECT)                     \
  XX(EVENT_MQTT_DISCONNECT)                  \
  XX(EVENT_EQUIPMENT_STOP)                   \
  XX(EVENT_AUTOMATIC_PRECHARGE_FAILURE)      \
  XX(EVENT_SD_INIT_FAILED)                   \
  XX(EVENT_PERIODIC_BMS_RESET)               \
  XX(EVENT_PERIODIC_BMS_RESET_FAILURE)       \
  XX(EVENT_GPIO_NOT_DEFINED)                 \
  XX(EVENT_GPIO_CONFLICT)                    \
  XX(EVENT_INVERTER_REBOOT_DECLINED)         \
  XX(EVENT_NOF_EVENTS)

typedef enum { EVENTS_ENUM_TYPE(GENERATE_ENUM) } EVENTS_ENUM_TYPE;

/* Event type enumeration, keep in order of priority! */
#define EVENTS_LEVEL_TYPE(XX) \
  XX(EVENT_LEVEL_INFO)        \
  XX(EVENT_LEVEL_DEBUG)       \
  XX(EVENT_LEVEL_WARNING)     \
  XX(EVENT_LEVEL_UPDATE)      \
  XX(EVENT_LEVEL_ERROR)

typedef enum : uint8_t { EVENTS_LEVEL_TYPE(GENERATE_ENUM) } EVENTS_LEVEL_TYPE;

#define EMULATOR_STATUS(XX) \
  XX(STATUS_OK)             \
  XX(STATUS_WARNING)        \
  XX(STATUS_ERROR)          \
  XX(STATUS_UPDATING)

typedef enum { EMULATOR_STATUS(GENERATE_ENUM) } EMULATOR_STATUS;

typedef enum : uint8_t {
  EVENT_STATE_PENDING = 0,
  EVENT_STATE_INACTIVE,
  EVENT_STATE_ACTIVE,
  EVENT_STATE_ACTIVE_LATCHED
} EVENTS_STATE_TYPE;

typedef struct {
  uint64_t timestamp;
  int16_t data;             // Custom data passed when setting the event, for example cell number for under voltage.
                            // Signed and 16 bits wide so deci-Celsius temperatures survive intact; the previous
                            // uint8_t reported 50.1 degC as 245 and -25.1 degC as 5.
  uint8_t occurences;       // Number of occurrences since startup
  EVENTS_LEVEL_TYPE level;  // Event level, i.e. ERROR/WARNING...
  EVENTS_STATE_TYPE state;  // Event state, i.e. ACTIVE/INACTIVE...
  bool MQTTpublished;
} EVENTS_STRUCT_TYPE;

// Define a struct to hold event data
struct EventData {
  EVENTS_ENUM_TYPE event_handle;
  const EVENTS_STRUCT_TYPE* event_pointer;
};

const char* get_event_enum_string(EVENTS_ENUM_TYPE event);
String get_event_message_string(EVENTS_ENUM_TYPE event);
const char* get_event_level_string(EVENTS_ENUM_TYPE event);
const char* get_event_level_string(EVENTS_LEVEL_TYPE event_level);

EVENTS_LEVEL_TYPE get_event_level(void);
EMULATOR_STATUS get_emulator_status();
const char* get_emulator_status_string(EMULATOR_STATUS status);

void init_events(void);
void set_event_latched(EVENTS_ENUM_TYPE event, int16_t data);
void set_event(EVENTS_ENUM_TYPE event, int16_t data);
// Battery-aware variant. battery is 1/2/3, or 0 when the event is not tied to one specific pack.
// A non-zero value appends " (Battery N)" to the event message everywhere it is rendered.
/* Raise a battery specific event for pack 1, 2 or 3. Pass the unsuffixed EVENT_BATTERY_* variant as
   `event` and the pack number as `battery`; the concrete event is resolved from the two.
   A driver instance passes its own battery_index, so the same driver code serves every pack.
   Out of range arguments raise EVENT_BATTERY_VALUE_UNAVAILABLE rather than corrupting an
   unrelated event, since the resolution is index arithmetic over the enum. */
void set_event(EVENTS_ENUM_TYPE event, int16_t data, uint8_t battery);
void set_event_latched(EVENTS_ENUM_TYPE event, int16_t data, uint8_t battery);
void clear_event(EVENTS_ENUM_TYPE event, uint8_t battery);
void clear_event(EVENTS_ENUM_TYPE event);
// Set or clear an event according to the active flag.
void set_or_clear_event(EVENTS_ENUM_TYPE event, bool active, int16_t data = 0);
// Suppress a CAN interface's buffer-full / bus-error events for duration_ms from now.
void ignore_can_errors_for(CAN_Interface interface, uint32_t duration_ms);
void reset_all_events();          // core_loop only, from another task use request_reset_all_events()
void request_reset_all_events();  // Use this from any task
void handle_reset_all_events_request();
void set_event_MQTTpublished(EVENTS_ENUM_TYPE event);

const EVENTS_STRUCT_TYPE* get_event_pointer(EVENTS_ENUM_TYPE event);
// The pack a battery specific event belongs to (1, 2 or 3), or 0 when the event is not battery specific
uint8_t event_battery_number(EVENTS_ENUM_TYPE event);

bool compareEventsByTimestampAsc(const EventData& a, const EventData& b);
bool compareEventsByTimestampDesc(const EventData& a, const EventData& b);

#endif  // __MYTIMER_H__
