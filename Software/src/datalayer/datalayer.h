#ifndef _DATALAYER_H_
#define _DATALAYER_H_

#include "../devboard/utils/types.h"
#include "../system_settings.h"

/*Note when editing this file. Order of datatypes matter heavily to keep padding and flash size in check*/

static inline int32_t current_dA_to_power_W(int16_t current_dA, uint16_t voltage_dV) {
  return ((int32_t)voltage_dV * (int32_t)current_dA) / 100;
}

// Per-battery DTC storage to allow common display code
struct DATALAYER_BATTERY_DTC_TYPE {
  static constexpr int MAX_DTC_COUNT = 32;
  // Raw 3-byte DTC codes packed into a uint32, one per slot. Can either
  // rendered in the standard SAE format, or as a raw 6-digit hex code.
  uint32_t dtc_codes[MAX_DTC_COUNT];
  // Status for each DTC
  uint8_t dtc_status[MAX_DTC_COUNT];
  // Number of DTCs stored
  uint8_t dtc_count;
  // Number of DTCs the battery reported in its last answer. Equals dtc_count in the normal case,
  // and exceeds it when the answer held more codes than MAX_DTC_COUNT slots, so the display can say
  // that the list is truncated rather than silently showing the first few. Placed here because the
  // uint16 fits in the padding after dtc_count and costs no extra bytes.
  uint16_t dtc_reported_count;
  // Last successful read (0 = never read)
  unsigned long dtc_last_read_millis;
  // Indicates that the last read failed
  bool dtc_read_failed = false;
};

struct DATALAYER_BATTERY_INFO_TYPE {
  /** uint32_t */
  /** Total energy capacity in Watt-hours 
   * Automatically updates depending on battery integration OR from settings page
  */
  uint32_t total_capacity_Wh = 30000;
  uint32_t reported_total_capacity_Wh = 30000;
  /** The pack's rated capacity as its BMS reports it, in 0.01 Ah, unscaled.
   * 0 when the battery module does not report one */
  uint32_t rated_capacity_cAh = 0;

  /** uint16_t */
  /** The maximum intended packvoltage, in deciVolt. 4900 = 490.0 V */
  uint16_t max_design_voltage_dV = 5000;
  /** The minimum intended packvoltage, in deciVolt. 3300 = 330.0 V */
  uint16_t min_design_voltage_dV = 2500;
  /** The maximum cellvoltage before shutting down, in milliVolt. 4300 = 4.300 V */
  uint16_t max_cell_voltage_mV = 4300;
  /** The minimum cellvoltage before shutting down, in milliVolt. 2700 = 2.700 V */
  uint16_t min_cell_voltage_mV = 2700;
  /** The maxumum allowed deviation between cells, in milliVolt. 500 = 0.500 V */
  uint16_t max_cell_voltage_deviation_mV = 500;

  /** uint8_t */
  /** Total number of cells in the pack */
  uint8_t number_of_cells = 0;

  /** Other */
  /** Chemistry of the pack. Autodetect, or force specific chemistry */
  battery_chemistry_enum chemistry = battery_chemistry_enum::NCA;
};

// One bit per cell, cell 0 in bit 0 of the first byte. The old bool array stored a byte per cell.
struct CellBalancingStatus {
  bool get(size_t cell) const { return ((bits_[cell >> 3] >> (cell & 7)) & 0x01u) != 0; }

  void set(size_t cell, bool on) {
    const uint8_t mask = static_cast<uint8_t>(1u << (cell & 7));
    if (on) {
      bits_[cell >> 3] = static_cast<uint8_t>(bits_[cell >> 3] | mask);
    } else {
      bits_[cell >> 3] = static_cast<uint8_t>(bits_[cell >> 3] & static_cast<uint8_t>(~mask));
    }
  }

 private:
  uint8_t bits_[(MAX_AMOUNT_CELLS + 7) / 8] = {};
};

struct DATALAYER_BATTERY_STATUS_TYPE {
  /** uint32_t */
  /** Remaining energy capacity in Watt-hours */
  uint32_t remaining_capacity_Wh = 0;
  /** The remaining capacity reported to the inverter based on min percentage setting, in Watt-hours 
   * This value will either be scaled or not scaled depending on the value of
   * battery_settings.soc_scaling_active
   */
  uint32_t reported_remaining_capacity_Wh;
  /** Maximum allowed battery discharge power in Watts. Set by battery */
  uint32_t max_discharge_power_W = 0;
  /** Maximum allowed battery charge power in Watts. Set by battery */
  uint32_t max_charge_power_W = 0;
  /** Discharge power the pack's own BMS asked for, in Watts. Snapshotted once per cycle before
   * the safety layer and the inverter filters rewrite max_discharge_power_W, so a per-pack card
   * can show what that pack reported rather than what the system decided. 0 is a real limit,
   * not a missing one: that BMS allows none right now (pack full or empty, too cold, faulted) */
  uint32_t bms_max_discharge_power_W = 0;
  /** Charge power the pack's own BMS asked for, in Watts. See bms_max_discharge_power_W */
  uint32_t bms_max_charge_power_W = 0;
  /* Some early integrations do not support reading allowed charge power from battery
  On these integrations we need to have the user specify what limits the battery can take */
  /** Overriden allowed battery discharge power in Watts. Set by user */
  uint32_t override_discharge_power_W = 0;
  /** Overriden allowed battery charge power in Watts. Set by user */
  uint32_t override_charge_power_W = 0;

  /** int32_t */
  /** Instantaneous battery power in Watts. Calculated based on voltage_dV and current_dA */
  /* Positive value = Battery Charging */
  /* Negative value = Battery Discharging */
  int32_t active_power_W = 0;
  int32_t total_charged_battery_Wh = 0;
  int32_t total_discharged_battery_Wh = 0;

  /** uint16_t */
  /** Maximum allowed battery discharge current in dA. Calculated based on allowed W and Voltage */
  uint16_t max_discharge_current_dA = 0;
  /** Maximum allowed battery charge current in dA. Calculated based on allowed W and Voltage  */
  uint16_t max_charge_current_dA = 0;
  /** State of health in integer-percent x 100. 9900 = 99.00% */
  uint16_t soh_pptt = 9900;
  /** Instantaneous battery voltage in deciVolts. 3700 = 370.0 V. 0 until the integration has
   * decoded one: check_parallel_battery_safety() waits on that, and datalayer.aggregate keeps
   * the inverter on a placeholder meanwhile */
  uint16_t voltage_dV = 0;
  /** Maximum cell voltage currently measured in the pack, in mV */
  uint16_t cell_max_voltage_mV = 3700;
  /** Minimum cell voltage currently measured in the pack, in mV */
  uint16_t cell_min_voltage_mV = 3700;
  /** The "real" SOC reported from the battery, in integer-percent x 100. 9550 = 95.50% */
  uint16_t real_soc;
  /** The SOC reported to the inverter, in integer-percent x 100. 9550 = 95.50%.
   * This value will either be scaled or not scaled depending on the value of
   * battery_settings.soc_scaling_active
   */
  uint16_t reported_soc;
  /** A counter that increases incase a CAN CRC read error occurs */
  uint16_t CAN_error_counter;
  /** Insulation/isolation resistance between the HV pack and chassis, in kOhm.
   * Not available for all battery types. Only valid once
   * insulation_resistance_available has been set by the battery integration.
   */
  uint16_t insulation_resistance_kOhm = 0;
  /** Charge cycles the pack's own BMS reports. 0 when the battery module does not report one */
  uint16_t cycle_count = 0;

  /** int16_t */
  /** Maximum temperature currently measured in the pack, in d°C. 150 = 15.0 °C */
  int16_t temperature_max_dC;
  /** Minimum temperature currently measured in the pack, in d°C. 150 = 15.0 °C */
  int16_t temperature_min_dC;
  /** Instantaneous battery current in deciAmpere. 95 = 9.5 A */
  int16_t current_dA = 0;
  /** Instantaneous battery current in deciAmpere. Sum of all batteries in the system 95 = 9.5 A. A current
   * sensor fitted in place of their own provides this instead, while it has a reading */
  int16_t reported_current_dA = 0;

  /** uint8_t */
  /** A counter set each time a new message comes from battery.
   * This value then gets decremented every second. Incase we reach 0 we report the battery as missing entirely on the CAN bus.
   * Set to CAN_STILL_ALIVE - 1 at startup to allow some time for the first messages to come in before we report the battery as missing
   * The -1 is important, since the safety code will check if we ever reach full CAN_STILL_ALIVE value to detect if we have ever seen the battery or not.
   */
  uint8_t CAN_battery_still_alive = (CAN_STILL_ALIVE - 1);

  /** The current battery status, which for now has the name real_bms_status */
  real_bms_status_enum real_bms_status = BMS_DISCONNECTED;
  /** LED mode, customizable by user */
  led_mode_enum led_mode = CLASSIC;
  /** Balancing status */
  balancing_status_enum balancing_status = BALANCING_STATUS_UNKNOWN;
#ifndef SMALL_FLASH_DEVICE
  /** True when offline balancing is active (battery goes to sleep, excluded from controller aggregation) */
  bool offline_balancing = false;
#endif

  /** True once the battery integration has decoded a valid
   * insulation_resistance_kOhm sample. Not available for all battery types.
   */
  bool insulation_resistance_available = false;

  /** False while the integration has not yet decoded a real state of health, so the
   * webserver, MQTT and ESP-NOW can report it as unknown instead of showing the soh_pptt default
   * as if it were a reading. Defaults to true: integrations that always have an SOH to
   * report, or that deliberately publish a fixed one, need no change.
   * Note that soh_pptt itself keeps a safe default either way. It feeds the inverter
   * protocols and the safety layer, neither of which has an "unknown" to fall back on.
   */
  bool soh_available = true;

  /** The pack's own BMS reports it fully charged, whatever its SOC reads. Not available for all
   * battery types. The safety layer raises the installation's EVENT_BATTERY_FULL from this as
   * well as from the SOC the inverter is sent, while the pack is on the DC link */
  bool bms_reports_full = false;
  /** The pack's own BMS reports it completely discharged. See bms_reports_full */
  bool bms_reports_empty = false;

  /** All cell voltages currently measured in the pack, in mV.
   * Use with battery.info.number_of_cells to get valid data.
   */
  uint16_t cell_voltages_mV[MAX_AMOUNT_CELLS];
  /** Balancing resistor on(1) or off(0) for each cell.
   * Use with battery.info.number_of_cells to get valid data.
   * Not available for all battery manufacturers. Read and write with get() and set().
   */
  CellBalancingStatus cell_balancing_status;
};

struct DATALAYER_BATTERY_SETTINGS_TYPE {

  /** Last time a remote set command was received to enable timeout of settings */
  uint32_t remote_set_timestamp = 0;
  /** Timeout time for remote limits */
  uint32_t remote_set_timeout = 0;
  /* Forced balancing max time & start timestamp */
  uint32_t balancing_max_time_ms = 3600000;  //1h default, (60min*60sec*1000ms)
  uint32_t balancing_start_time_ms = 0;      //For keeping track when balancing started
  /* Emergency recovery charge max time & start timestamp */
  uint32_t recovery_charge_max_time_ms = 1800000;  //30min default, (30min*60sec*1000ms)
  uint32_t recovery_charge_start_time_ms = 0;      //For keeping track when recovery started

  /** Maximum percentage setting. Set this value to the highest real SOC
   * you want the inverter to be able to use. At this real SOC, the inverter
   * will "see" 100% Example 8000 = 80.0%
   * This is the window in use: MQTT SET_SCALESOC may move it until the next reboot */
  uint16_t max_percentage = 8000;
  /** The maximum percentage the settings page set and the saved settings hold. Only the settings
   * page changes it, so a save never persists a value MQTT SET_SCALESOC put in max_percentage */
  uint16_t user_set_max_percentage = 8000;
  /** The user specified maximum allowed charge rate, in deciAmpere. 300 = 30.0 A, persisted to memory 
   * Updates later on via Settings */
  uint16_t max_user_set_charge_dA = 300;
  /** The user specified maximum allowed discharge rate, in deciAmpere. 300 = 30.0 A, persisted to memory 
   * Updates later on via Settings */
  uint16_t max_user_set_discharge_dA = 300;
  /** The remote specified maximum allowed charge rate, in deciAmpere. 300 = 30.0 A, NOT persisted to memory */
  uint16_t max_remote_set_charge_dA = max_user_set_charge_dA;
  /** The remote specified maximum allowed discharge rate, in deciAmpere. 300 = 30.0 A, NOT persisted to memory */
  uint16_t max_remote_set_discharge_dA = max_user_set_discharge_dA;
  /** The user specified maximum allowed charge voltage, in deciVolt. 4000 = 400.0 V */
  uint16_t max_user_set_charge_voltage_dV = 4500;
  /** The user specified maximum allowed discharge voltage, in deciVolt. 3000 = 300.0 V */
  uint16_t max_user_set_discharge_voltage_dV = 3000;
  /** The user specified BMS reset period. Keeps track on how many milliseconds should we keep power off during daily BMS reset.
   * 32-bit because the setting accepts up to 600 s, which does not fit in a uint16_t */
  uint32_t user_set_bms_reset_duration_ms = 30000;
  /* Max cell voltage during forced balancing */
  uint16_t balancing_max_cell_voltage_mV = 3650;
  /* Max cell deviation allowed during forced balancing */
  uint16_t balancing_max_deviation_cell_voltage_mV = 400;
  /* Float max power during forced balancing */
  uint16_t balancing_float_power_W = 1000;
  /* Maximum voltage for entire battery pack during forced balancing */
  uint16_t balancing_max_pack_voltage_dV = 3940;

  /** Minimum percentage setting. Set this value to the lowest real SOC
   * you want the inverter to be able to use. At this real SOC, the inverter
   * will "see" 0% , Example 2000 = 20.0%
   * This is the window in use: MQTT SET_SCALESOC may move it until the next reboot */
  int16_t min_percentage = 2000;
  /** The minimum percentage the settings page set and the saved settings hold, see
   * user_set_max_percentage */
  int16_t user_set_min_percentage = 2000;

  /** Sofar CAN Battery ID (0-15) used to parallel multiple packs */
  uint8_t sofar_user_specified_battery_id = 0;

  /** User is trying to recover charge a severely undercharged battery. Temporarily allow low power charging for 30 minutes and force ACTIVE mode 
   * Great caution must be taken while in this mode to avoid a battery fire, since we override any BMS value.
  */
  bool user_requests_forced_charging_recovery_mode = false;
  /** User specified discharge/charge voltages in use. Set to true to use user specified values */
  /** Some inverters like to see a specific target voltage for charge/discharge. Use these values to override automatic voltage limits*/
  bool user_set_voltage_limits_active = false;
  /** SOC scaling setting. Increases battery life. 
   * If true will rescale SOC between the configured min/max-percentage */
  bool soc_scaling_active = true;
  /** Runtime only: scale up to 100% real SOC instead of max_percentage, so a full charge can finish */
  bool soc_window_top_lifted = false;
  /** Parallel headroom tracking, from the settings page and only with two or three batteries: the
   * charge limit is raised above the lowest pack limit to what the packs take together. Off, the
   * inverter gets the lowest pack limit, as before the tracking existed. Read at boot only */
  bool parallel_headroom_tracking = false;
  /** Parameters for keeping track of the limiting factor in the system */
  bool user_settings_limit_discharge = false;
  bool user_settings_limit_charge = false;
  bool remote_settings_limit_discharge = false;
  bool remote_settings_limit_charge = false;
  bool inverter_limits_discharge = false;
  bool inverter_limits_charge = false;
  /** Tesla specific settings that are edited on the fly when manually forcing a balance charge for LFP chemistry */
  /* Bool for specifying if user has requested manual function */
  bool user_requests_balancing = false;
};

typedef struct {
  DATALAYER_BATTERY_INFO_TYPE info;
  DATALAYER_BATTERY_STATUS_TYPE status;
  DATALAYER_BATTERY_DTC_TYPE dtc;
} DATALAYER_BATTERY_TYPE;

#ifndef SMALL_FLASH_DEVICE  // Chargers are left out of the small flash devices
struct DATALAYER_CHARGER_TYPE {
  /** Charger setpoint voltage */
  float charger_setpoint_HV_VDC = 0;
  /** Charger setpoint current */
  float charger_setpoint_HV_IDC = 0;
  /** Charger setpoint current at end of charge **/
  float charger_setpoint_HV_IDC_END = 0;
  /** Measured current from charger */
  float charger_stat_HVcur = 0;
  /** Measured HV from charger */
  float charger_stat_HVvol = 0;
  /** Measured AC current from charger **/
  float charger_stat_ACcur = 0;
  /** Measured AC voltage from charger **/
  float charger_stat_ACvol = 0;
  /** Measured LV current from charger **/
  float charger_stat_LVcur = 0;
  /** Measured LV voltage from charger **/
  float charger_stat_LVvol = 0;
  /** uint8_t */
  /** A counter set each time a new message comes from charger.
   * This value then gets decremented every second. Incase we reach 0 we report the battery as missing entirely on the CAN bus.
   * Set to CAN_STILL_ALIVE - 1 at startup to allow some time for the first messages to come in before we report the charger as missing
   * The -1 is important, since the safety code will check if we ever reach full CAN_STILL_ALIVE value to detect if we have ever seen the charger or not.
   */
  uint8_t CAN_charger_still_alive = (CAN_STILL_ALIVE - 1);
  /** True if charger is enabled */
  bool charger_HV_enabled = false;
  /** True if the 12V DC/DC output is enabled */
  bool charger_aux12V_enabled = false;
};
#endif  // SMALL_FLASH_DEVICE

struct DATALAYER_SHUNT_TYPE {
  /** measured battery voltage in mV (S-BOX) **/
  uint32_t measured_voltage_mV = 0;
  /** measured output voltage in mV (eg. S-BOX) **/
  uint32_t measured_outvoltage_mV = 0;

  /** measured amperage in mA (eg. S-BOX) **/
  int32_t measured_amperage_mA = 0;
  /** Average current from last 1s **/
  int32_t measured_avg1S_amperage_mA = 0;

  /** measured voltage in deciVolts. 4200 = 420.0 V */
  uint16_t measured_voltage_dV = 0;
  /** measured amperage in deciAmperes. 300 = 30.0 A */
  uint16_t measured_amperage_dA = 0;

  /** True if contactors are precharging state */
  bool precharging = false;
  /** True if the contactor controlled by battery-emulator is closed */
  bool contactors_engaged = false;
  /** True if shunt communication ok **/
  bool available = false;
#ifndef SMALL_FLASH_DEVICE
  /** True if the measured current is what the inverter is given, in place of what the batteries
   * report (their sum, with several). Set by the shunt, honoured while available is true **/
  bool replaces_battery_current = false;
#endif  // SMALL_FLASH_DEVICE
};

static constexpr size_t LOGGED_CAN_MESSAGES_SIZE = 15000;

struct DATALAYER_SYSTEM_INFO_TYPE {
  /** ring buffer with the debug log text, for displaying on the webserver /log page */
  /** allocated in setup() only when web logging is on; size is LOGGED_CAN_MESSAGES_SIZE */
  char* logged_can_messages = nullptr;
  /** array with type of battery used, for displaying on webserver */
  char battery_protocol[64] = {0};
  /** array with type of battery used, for displaying on webserver */
  char shunt_protocol[32] = {0};
  /** array with type of inverter brand used, for displaying on webserver */
  char inverter_brand[8] = {0};

  size_t logged_can_messages_offset = 0;
  /** ESP32 main CPU temperature, for displaying on webserver */
  float CPU_temperature = 0;
  /** bool, determines if CPU temperature should be measured */
  bool CPU_measurement_enabled = false;
  /** int, determines the CPU temperature calibration offset. Some ESP32 chips report wildly inaccurate temperatures */
  int CPU_temperature_calibration_offset = 0;
  /** ESP32 free heap amount, for displaying on webserver and for safeties */
  uint32_t CPU_free_heap = 0;

  /** uint8_t, enumeration which CAN interface should be used for log playback */
  uint8_t can_replay_interface = CAN_NATIVE;

  /** uint8_t, how many battery packs are actually running: 1, 2 or 3. Set by setup_battery()
      once the pack objects exist, so it reflects what was created rather than what was ticked
      in the settings - a type that does not support parallel packs leaves this at 1. Read by
      events.cpp to decide whether an event message needs to name its pack. */
  uint8_t configured_batteries = 1;

  /** bool, indicates if a webserver CAN stream is active */
  bool can_streaming_active = false;
  /** bool, determines if USB serial logging should occur */
  bool CAN_usb_logging_active = false;
  /** bool, determines if USB serial logging should occur */
  bool CAN_SD_logging_active = false;
  /** bool, determines if USB serial logging should occur */
  bool usb_logging_active = false;
  /** bool, determines if general logging should be active for webserver */
  bool web_logging_active = false;
  /** bool, determines if general logging to SD card should be active */
  bool SD_logging_active = false;
  /** bool, determines if general logging to a remote syslog server is active */
  bool syslog_logging_active = false;
  /** bool, determines if CAN replay should loop or not */
  bool loop_playback = false;
  /** bool, Native CAN failed to send flag */
  bool can_native_send_fail = false;
  /** bool, Native CAN experienced repeated tx/rx errors flag */
  bool can_native_bus_error = false;
  /** bool, MCP2515 CAN failed to send flag */
  bool can_2515_send_fail = false;
  /** bool, MCP2515 CAN experienced repeated tx/rx errors flag */
  bool can_2515_bus_error = false;
  /** bool, MCP2518 CANFD failed to send flag */
  bool can_2518_send_fail = false;
  /** bool, MCP2518 CANFD experienced repeated tx/rx errors flag */
  bool can_2518_bus_error = false;
  /** bool, MCP2518 CANFD 2nd interface failed to send flag */
  bool can_2518_2_send_fail = false;
  /** bool, MCP2518 CANFD 2nd interface experienced repeated tx/rx errors flag */
  bool can_2518_2_bus_error = false;
  /** bool, determines if detailed performance measurement should be shown on webserver */
  bool performance_measurement_active = false;
  bool equipment_stop_active = false;  //Has user enabled equipment stop?
  bool start_precharging = false;      //Is precharge ongoing?
};

#ifndef SMALL_FLASH_DEVICE
/** Per-node status maintained by the controller */
struct BATTERY_NODE_TYPE {
  uint16_t voltage_dV = 0;             // Pack voltage in deciVolts
  uint16_t real_soc = 0;               // SOC in 0.01% units (9550 = 95.50%)
  int16_t current_dA = 0;              // Current in deciAmpere
  int8_t temp_max_dC = 0;              // Max temperature in deci-Celsius divided by 10
  int8_t temp_min_dC = 0;              // Min temperature
  uint32_t max_charge_W = 0;           // Max allowed charge power in Watts
  uint32_t max_discharge_W = 0;        // Max allowed discharge power in Watts
  uint32_t remaining_Wh = 0;           // Remaining capacity in Wh
  uint32_t total_capacity_Wh = 0;      // Total capacity in Wh
  uint16_t max_design_voltage_dV = 0;  // Max design voltage in dV
  uint16_t min_design_voltage_dV = 0;  // Min design voltage in dV
  uint16_t soh_pptt = 9900;            // State of health
  uint16_t cell_max_voltage_mV = 0;    // Highest cell voltage in pack
  uint16_t cell_min_voltage_mV = 0;    // Lowest cell voltage in pack
  uint8_t fault_flags = 0;             // Bitmask of faults (see INTER-UNIT-PROTOCOL.h)
  uint8_t still_alive = 0;             // Countdown counter: decremented each second, reset on message
  bool contactor_engaged = false;      // Confirmed contactor state from node
  bool contactor_allowed = false;      // Controller decision: is node allowed to close contactor
  bool online = false;                 // True if node is responding
  bool ident_received = false;         // True once IDENT frame has been received from node
  bool balancing = false;              // True when node is performing offline balancing (excluded from aggregation)
  bool prejoin_active = false;         // True when controller prejoin is running for this node
  uint32_t ip_address = 0;             // IPv4 address of node (0 = unknown)
  uint16_t fw_version_num = 0;         // Firmware version: (major<<8)|minor, e.g. 10.6 -> 0x0A06
  uint16_t battery_type_id = 0;        // BatteryType enum value reported by node
  uint8_t status_stale_seconds = 0;    // Incremented each second; reset when STATUS toggle bit changes
  uint8_t _last_status_toggle = 0xFF;  // Previous value of STATUS toggle bit (0xFF = never seen)
};
#endif  // SMALL_FLASH_DEVICE

struct DATALAYER_SYSTEM_STATUS_TYPE {
  /** Core task measurement variable */
  int64_t core_task_max_us = 0;
  /** Core task measurement variable, reset each 10 seconds */
  int64_t core_task_10s_max_us = 0;
  /** MQTT sub-task measurement variable, reset each 10 seconds */
  int64_t mqtt_task_10s_max_us = 0;
  /** Wifi sub-task measurement variable, reset each 10 seconds */
  int64_t wifi_task_10s_max_us = 0;
  /** CAN RX or serial link function measurement variable */
  int64_t time_comm_us = 0;
  /** 10 ms function measurement variable */
  int64_t time_10ms_us = 0;
  /** Value update function measurement variable */
  int64_t time_values_us = 0;
  /** CAN TX function measurement variable */
  int64_t time_cantx_us = 0;
  /** Function measurement snapshot variable.
   * This will show the performance of CAN RX or serial link when the total time reached a new worst case
   */
  int64_t time_snap_comm_us = 0;
  /** Function measurement snapshot variable.
   * This will show the performance of the 10 ms functionality of the core task when the total time reached a new worst case
   */
  int64_t time_snap_10ms_us = 0;
  /** Function measurement snapshot variable.
   * This will show the performance of the values functionality of the core task when the total time reached a new worst case
   */
  int64_t time_snap_values_us = 0;
  /** Function measurement snapshot variable.
   * This will show the performance of CAN TX when the total time reached a new worst case
   */
  int64_t time_snap_cantx_us = 0;

  /** uint8_t */
  /** A counter set each time a new message comes from inverter.
   * This value then gets decremented every second. Incase we reach 0 we report the inverter as missing entirely on the CAN bus.
   * Set to CAN_STILL_ALIVE - 1 at startup to allow some time for the first messages to come in before we report the inverter as missing
   * The -1 is important, since the safety code will check if we ever reach full CAN_STILL_ALIVE value to detect if we have ever seen the inverter or not.
   */
  uint8_t CAN_inverter_still_alive = (CAN_STILL_ALIVE - 1);
  /** 0 if starting up, 1 if contactors engaged, 2 if the contactors controlled by battery-emulator is opened */
  uint8_t contactors_engaged = 0;
  /** The relays as a BMS that is told about each of them is to see them (Nissan LEAF RLYP/BTONFN): those
   *  the GPIO contactor control drives, the main pack's negative and positive contactor and precharge
   *  relay and the single contactor of packs 2 and 3, as it drives them, except across a BMS reset that
   *  keeps them closed. From when it cuts the BMS power they read open, and once that is back they close
   *  again as after a cold start, see update_reported_relays(). All false without GPIO contactor control. */
  bool reported_negative_closed = false;
  bool reported_precharge_closed = false;
  bool reported_positive_closed = false;
  bool reported_battery2_closed = false;
  bool reported_battery3_closed = false;
  /** True when the DC bus is actually energized towards the inverter (contactors closed and precharge
   *  complete). Single source of truth for inverter protocols that must not advertise an ACTIVE battery
   *  against a dead DC bus (e.g. BYD-Modbus / Fronius during the boot-gate + precharge window).
   *  Each contactor topology sets it authoritatively; defaults true so direct-wired setups that never
   *  gate the DC bus keep today's behaviour. Battery-side setters must be guarded with
   *  !contactor_control_enabled so the GPIO contactor state machine (which writes every 10 ms when
   *  enabled) stays the single writer in GPIO setups. */
  bool dc_bus_live = true;
  /** State of automatic precharge sequence */
  PrechargeState precharge_status = AUTO_PRECHARGE_IDLE;
  /** True if the primary battery allows for the contactors to close */
  bool battery_allows_contactor_closing = false;
  /** True if the second battery is allowed to close the contactors */
  bool battery2_allowed_contactor_closing = false;
  /** True if the third battery is allowed to close the contactors */
  bool battery3_allowed_contactor_closing = false;
  /** True if the inverter allows for the contactors to close */
  bool inverter_allows_contactor_closing = true;
  /** True if the contactor controlled by battery-emulator is closed. Determined by check_parallel_battery_safety(); if voltage is OK */
  bool contactors_battery2_engaged = false;
  bool contactors_battery3_engaged = false;
  /** State of BMS reset sequence */
  BMSResetState bms_reset_status = BMS_RESET_IDLE;
  /** The current system status, determined by which Events are active, usually pending between ACTIVE and FAULT, but there are more enums. Used to signal incase we have a critical fault active, or if we should proceed operating */
  system_status_enum system_status = ACTIVE;

#ifndef SMALL_FLASH_DEVICE
  /** Controller/Node inter-unit protocol */
  node_mode_enum node_mode = NODE_STANDALONE;
  uint8_t battery_node_id = 1;     // 1-24, used when node_mode == NODE_BATTERY
  bool controller_online = false;  // true when controller heartbeat received within timeout (node mode only)
  /** Node mode only: the controller wants the batteries (its inverter allows closing and no e-stop). A battery
   * that sleeps may wake up on this, but it must not close before inverter_allows_contactor_closing (ALLOW).
   * False while the controller is offline. A battery that supports sleeping goes to sleep when this goes false. */
  bool interunit_wake_request = false;
  /** Watchdog counter for the controller heartbeat (node mode only). Reset to IU_NODE_CONTROLLER_TIMEOUT_S on each
   * heartbeat and decremented every second in safety.cpp; reaching 0 raises EVENT_CAN_CONTROLLER_MISSING.
   * Starts at CAN_STILL_ALIVE - 1 so the first heartbeat has time to arrive before we flag it missing. */
  uint8_t CAN_controller_still_alive = (CAN_STILL_ALIVE - 1);
#endif  // SMALL_FLASH_DEVICE
};

/** The whole installation seen as one pack.
 *
 * With a single battery every field is a straight copy of datalayer.battery, so the inverter
 * protocols can read this unconditionally without caring how many packs are configured. With
 * two or three packs the energy figures are summed, the cell and temperature figures are the
 * extremes across the packs that are talking, and the power limits start from the weakest
 * joined pack's, the charge limit raised to what the packs take in parallel. Either way the
 * four limit fields also carry the remote or manual current limit, in Watts as well as in
 * Amperes.
 *
 * Keeping it separate is the point: datalayer.battery, .battery2 and .battery3 now only ever
 * hold the data of their own pack, so the per-pack cards, MQTT topics and ESP-NOW frames stop
 * reporting pack 1 as if it were the whole system.
 *
 * Filled once per second by update_aggregate_values() in Software.cpp, except for the limit
 * fields. With several packs combine_pack_limits() fills those after the safety layer and
 * before the SOC taper and the low pass filter, and update_aggregate_limits() finishes them
 * once those have had their say.
 */
struct DATALAYER_AGGREGATE_TYPE {
  /** uint32_t */
  /** Sum of every pack's total energy capacity, in Watt-hours */
  uint32_t total_capacity_Wh = 0;
  /** Sum of every pack's SOC-window-scaled total capacity, in Watt-hours */
  uint32_t reported_total_capacity_Wh = 0;
  /** Sum of every pack's remaining energy, in Watt-hours */
  uint32_t remaining_capacity_Wh = 0;
  /** Sum of every pack's SOC-window-scaled remaining energy, in Watt-hours */
  uint32_t reported_remaining_capacity_Wh = 0;
  /** Discharge power the inverter is allowed to pull from the installation, in Watts */
  uint32_t max_discharge_power_W = 0;
  /** Charge power the inverter is allowed to push into the installation, in Watts */
  uint32_t max_charge_power_W = 0;
  /** Charge power the joined packs have been measured to take together, in Watts, before the SOC
   * taper, the low pass filter and the caps: raised in steps while the installation charges at it,
   * cut when a pack's limit drops or a pack goes over. 0 until the first raise of a charge session.
   * What is sent is this, but never below the lowest pack limit nor above the sum of the limits.
   * Carried from one pass to the next by combine_pack_limits(). Multi-battery only */
  uint32_t parallel_charge_limit_W = 0;
  /** The lowest charge limit each pack has reported lately, in Watts, pack 1 first: what a
   * parallel raise may count on. Kept by combine_pack_limits() */
  uint32_t parallel_held_limit_W[3] = {0, 0, 0};

  /** int32_t */
  /** Sum of every pack's instantaneous power, in Watts. Positive = charging */
  int32_t active_power_W = 0;
  /** Sum of every pack's lifetime charged energy, in Watt-hours */
  int32_t total_charged_battery_Wh = 0;
  /** Sum of every pack's lifetime discharged energy, in Watt-hours */
  int32_t total_discharged_battery_Wh = 0;

  /** uint16_t */
  /** DC link voltage in deciVolt. Packs sit in parallel, so this is pack 1's measurement, or a
   * placeholder until pack 1 has decoded one - see update_aggregate_values() */
  uint16_t voltage_dV = 3700;
  /** Highest voltage the installation may be charged to, in deciVolt. The lowest ceiling any
   * pack reports, so a weaker pack is never pushed past what it will tolerate */
  uint16_t max_design_voltage_dV = 5000;
  /** Lowest voltage the installation may be discharged to, in deciVolt. The highest floor any
   * pack reports */
  uint16_t min_design_voltage_dV = 2500;
  /** Charge current the inverter is allowed to push, in deciAmpere */
  uint16_t max_charge_current_dA = 0;
  /** Discharge current the inverter is allowed to pull, in deciAmpere */
  uint16_t max_discharge_current_dA = 0;
  /** Real SOC of the installation, in integer-percent x 100 */
  uint16_t real_soc = 0;
  /** SOC reported to the inverter, in integer-percent x 100. A pack sitting at an extreme
   * takes this over, so the whole installation stops charging or discharging with it */
  uint16_t reported_soc = 0;
  /** Lowest state of health any pack reports, in integer-percent x 100. Packs that have not
   * decoded one yet (soh_available false, or reporting zero) do not count. When none has, this
   * keeps pack 1's safe default, because it still feeds the inverter */
  uint16_t soh_pptt = 9900;
  /** False until at least one pack has decoded a real state of health. The web page, MQTT and
   * ESP-NOW then report it as unknown rather than showing soh_pptt's default as if it were a
   * reading - the same rule each pack follows */
  bool soh_available = true;
  /** Highest cell voltage found in any pack, in milliVolt */
  uint16_t cell_max_voltage_mV = 3700;
  /** Lowest cell voltage found in any pack, in milliVolt */
  uint16_t cell_min_voltage_mV = 3700;
  /** Passes in a row the installation has not been charging, up to PARALLEL_STOP_PASSES: a short
   * stop keeps parallel_charge_limit_W, a longer one starts it over. Kept by combine_pack_limits() */
  uint16_t parallel_stopped_passes = 0;
  /** Each pack's share of the charge power the last time the joined packs charged at the parallel
   * limit, in integer-percent x 100, pack 1 first: what a lower pack limit is cut by. 0 until
   * measured in a charge session. Kept by combine_pack_limits() */
  uint16_t parallel_share_pptt[3] = {0, 0, 0};

  /** int16_t */
  /** Sum of every pack's current, in deciAmpere. 95 = 9.5 A. A shunt with
   * replaces_battery_current set provides this instead, while it has a reading */
  int16_t current_dA = 0;
  /** Highest temperature found in any pack, in d°C */
  int16_t temperature_max_dC = 0;
  /** Lowest temperature found in any pack, in d°C */
  int16_t temperature_min_dC = 0;

  /** uint8_t */
  /** Passes left before parallel_charge_limit_W may be raised again, so the inverter can follow
   * its last change before the packs are measured against it. Kept by combine_pack_limits() */
  uint8_t parallel_settle_passes = 0;
  /** Passes left before each pack's held limit may follow its limit back up, pack 1 first */
  uint8_t parallel_hold_passes[3] = {0, 0, 0};
};

struct DATALAYER_SYSTEM_TYPE {
  DATALAYER_SYSTEM_INFO_TYPE info;
  DATALAYER_SYSTEM_STATUS_TYPE status;
#ifndef SMALL_FLASH_DEVICE
  BATTERY_NODE_TYPE battery_nodes[MAX_BATTERY_NODES];  // Index 0 = Battery Node ID 1, used by controller
#endif
};

class DataLayer {
 public:
  DATALAYER_BATTERY_TYPE battery;
  DATALAYER_BATTERY_TYPE battery2;
  DATALAYER_BATTERY_TYPE battery3;

  /** Every configured pack rolled into one. What the inverter protocols read */
  DATALAYER_AGGREGATE_TYPE aggregate;

  /** Settings for the battery subsystem. Deliberately not inside DATALAYER_BATTERY_TYPE: every
   * field here describes the installation, not a pack - the SOC window, the user and remote
   * ceilings, the balancing and BMS reset parameters, which limit is currently binding. Held
   * per pack it was stored in triplicate, two of which nothing ever read, and any integration
   * reaching it through its own datalayer_battery pointer silently got those dead defaults
   * whenever it ran as the second or third pack */
  DATALAYER_BATTERY_SETTINGS_TYPE battery_settings;
  DATALAYER_SHUNT_TYPE shunt;
#ifndef SMALL_FLASH_DEVICE
  DATALAYER_CHARGER_TYPE charger;
#endif  // SMALL_FLASH_DEVICE
  DATALAYER_SYSTEM_TYPE system;
};

extern DataLayer datalayer;

#endif
