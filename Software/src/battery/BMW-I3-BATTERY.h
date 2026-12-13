#ifndef BMW_I3_BATTERY_H
#define BMW_I3_BATTERY_H

#include <Arduino.h>
#include "../datalayer/datalayer.h"
#include "../devboard/hal/hal.h"
#include "BMW-I3-HTML.h"
#include "CanBattery.h"

class BmwI3Battery : public CanBattery {
 public:
  // Use this constructor for the second battery.
  BmwI3Battery(DATALAYER_BATTERY_TYPE* datalayer_ptr, bool* contactor_closing_allowed_ptr, CAN_Interface targetCan,
               gpio_num_t wakeup)
      : CanBattery(targetCan), renderer(*this) {
    datalayer_battery = datalayer_ptr;
    contactor_closing_allowed = contactor_closing_allowed_ptr;
    allows_contactor_closing = nullptr;
    wakeup_pin = wakeup;
  }

  // Use the default constructor to create the first or single battery.
  BmwI3Battery() : renderer(*this) {
    datalayer_battery = &datalayer.battery;
    allows_contactor_closing = &datalayer.system.status.battery_allows_contactor_closing;
    contactor_closing_allowed = nullptr;
    wakeup_pin = esp32hal->WUP_PIN1();
  }

  virtual void setup(void);
  virtual void handle_incoming_can_frame(CAN_frame rx_frame);
  virtual void update_values();
  virtual void transmit_can(unsigned long currentMillis);
  static constexpr const char* Name = "BMW i3";

  bool supports_balancing() { return true; }
  bool is_balancing_active() { return UserRequestBalancing != NONE; }
  const char* get_balancing_state_string() {
    switch (UserRequestBalancing) {
      case NONE:
        return "None";
      case REQUESTED:
        return "Requested";
      case STARTING:
        return "Starting";
      case EXECUTING:
        return "Executing";
      default:
        return "Unknown";
    }
  }
  virtual void initiate_balancing();
  virtual void end_balancing();

  bool supports_reset_DTC() { return true; }
  void reset_DTC() { UserRequestDTCreset = true; }
#ifndef SMALL_FLASH_DEVICE
  bool supports_read_DTC() { return true; }
  void read_DTC() { UserRequestDTCread = true; }
  DATALAYER_BATTERY_DTC_TYPE& dtc_data() { return datalayer_battery->dtc; }
  // SME contactor release (0xDD61 SCHUETZ_FREIGABE), the bit that releases or blocks the contactors.
  // A working pack answers 01. contactor_release_read() is false until the SME has answered.
  bool contactor_release_read() { return contactor_release_answer_ms != 0; }
  uint8_t contactor_release_value() { return contactor_release; }
  // Negative response code of the last read, 0 when the SME answered with the value
  uint8_t contactor_release_nrc() { return contactor_release_nrc_code; }
  // DTC 21F0A3 (SME crash flag) was among the failed or confirmed DTCs of the last DTC read. Checked once
  // after startup without filling the DTC table, and again on every Read DTC.
  bool crash_flag_active() { return crash_flag; }
  static constexpr uint32_t DTC_SME_CRASH_FLAG = 0x21F0A3;

  // SOC Calibration button: power to 0 W, contactors open, then the SME recalibrates its SOC from the
  // cell rest voltage (2E DD 78 01, SOC_REKALIBRIERUNG). Raw SOC 0xDDC4 is read before and after.
  bool supports_soc_recalibration() { return true; }
  void start_soc_recalibration() { soc_cal_requested = true; }
  bool soc_calibration_running() { return soc_cal_step != CAL_IDLE && soc_cal_step < CAL_DONE; }
  // Progress or outcome of the last SOC calibration, empty when there was none since startup
  String soc_calibration_text();
#endif  // SMALL_FLASH_DEVICE

  // SOC% raw battery value. Might not always reach 100%
  uint16_t SOC_raw() { return (battery_HVBatt_SOC * 10); }
  // SOC% instrumentation cluster value. Will always reach 100%
  uint16_t SOC_dash() { return (battery_display_SOC * 50); }
  // SOC% OBD2 value, polled actively
  uint16_t SOC_OBD2() { return battery_soc; }
  // Status isolation external, 0 not evaluated, 1 OK, 2 error active, 3 Invalid signal
  uint8_t ST_iso_ext() { return battery_status_error_isolation_external_Bordnetz; }
  // Status isolation external, 0 not evaluated, 1 OK, 2 error active, 3 Invalid signal
  uint8_t ST_iso_int() { return battery_status_error_isolation_internal_Bordnetz; }
  // Status cooling valve error, 0 not evaluated, 1 OK valve closed, 2 error active valve open, 3 Invalid signal
  uint8_t ST_valve_cooling() { return battery_status_valve_cooling; }
  // Status interlock error, 0 not evaluated, 1 OK, 2 error active, 3 Invalid signal
  uint8_t ST_interlock() { return battery_status_error_locking; }
  // Status precharge, 0 no statement, 1 Not active closing not blocked, 2 error precharge blocked, 3 Invalid signal
  uint8_t ST_precharge() { return battery_status_precharge_locked; }
  // Status DC switch, 0 contactors open, 1 precharge ongoing, 2 contactors engaged, 3 Invalid signal
  uint8_t ST_DCSW() { return battery_status_disconnecting_switch; }
  // Status emergency, 0 not evaluated, 1 OK, 2 error active, 3 Invalid signal
  uint8_t ST_EMG() { return battery_status_emergency_mode; }
  // Status welding detection, 0 Contactors OK, 1 One contactor welded, 2 Two contactors welded, 3 Invalid signal
  uint8_t ST_WELD() { return battery_status_error_disconnecting_switch; }
  // Status isolation, 0 not evaluated, 1 OK, 2 error active, 3 Invalid signal
  uint8_t ST_isolation() { return battery_status_warning_isolation; }
  // Status cold shutoff valve, 0 OK, 1 Short circuit to GND, 2 Short circuit to 12V, 3 Line break, 6 Driver error, 12 Stuck, 13 Stuck, 15 Invalid Signal
  uint8_t ST_cold_shutoff_valve() { return battery_status_cold_shutoff_valve; }
  // Status balancing
  uint8_t ST_balancing_status() { return UserRequestBalancing; }
  // Charge-abort request from the battery via 0x431 RQ_ABRT_CHGNG
  const char* get_abort_charging_string() {
    switch (battery_request_abort_charging) {
      case 0:
        return "None";
      case 1:
        return "Abort requested (charge finished)";
      case 2:
        return "Reserved";
      default:
        return "Signal invalid";
    }
  }
#ifndef SMALL_FLASH_DEVICE
  // Pack internal resistance estimate in mΩ
  uint32_t pack_resistance_mOhm() { return pack_resistance_uV_per_dA / 100; }
  // Voltage-based SOC estimate in pptt (0-10000)
  uint16_t SOC_havrla() { return soc_havrla_pptt; }

  // Balancing history the SME keeps while the pack sleeps, read over UDS 0x22 after it wakes.
  // The response layouts are not documented; they were worked out from reads before and after a balancing.
  static constexpr uint8_t SYM_DID_COUNT = 3;
  static constexpr uint8_t SYM_DATA_MAX = 48;
  struct SymDidRead {
    uint16_t did;
    const char* name;
    uint16_t length;        // payload length the SME announced, without 0x62 and the DID
    uint8_t stored;         // payload bytes kept in data, at most SYM_DATA_MAX
    uint8_t nrc;            // negative response code of the last answer, 0 = positive answer
    unsigned long read_ms;  // millis() of the last answer, 0 = not answered yet
    uint8_t data[SYM_DATA_MAX];
    bool asked;  // a request has been sent
  };
  const SymDidRead& sym_read(uint8_t index) const { return sym_reads[index]; }
  uint16_t cell_delta_mV() {
    return datalayer_battery->status.cell_max_voltage_mV - datalayer_battery->status.cell_min_voltage_mV;
  }

  // Outcome of the last Start/Stop Balancing session, empty when there was none since startup
  String balancing_session_text();
#endif  // SMALL_FLASH_DEVICE

  // Contactor-engagement watchdog state for the web UI
  const char* get_contactor_watchdog_string();
  uint8_t contactor_recovery_attempt_count() { return cw_recovery_attempts; }

  BatteryHtmlRenderer& get_status_renderer() { return renderer; }

 private:
  BmwI3HtmlRenderer renderer;

 private:
  bool UserRequestDTCreset = false;
#ifndef SMALL_FLASH_DEVICE
  bool UserRequestDTCread = false;
  bool dtc_answer_done = false;
  bool dtc_for_table = false;   // the running DTC read is the user's, not the crash flag check
  bool crash_check_due = true;  // one DTC read after startup, only to look for the crash flag
  bool crash_flag = false;

  uint8_t contactor_release = 0;
  uint8_t contactor_release_nrc_code = 0;
  unsigned long contactor_release_answer_ms = 0;
  bool contactor_release_due = true;  // read after startup, then every 5 minutes
  unsigned long contactor_release_last_poll_ms = 0;
  static constexpr unsigned long CONTACTOR_RELEASE_POLL_INTERVAL_MS = 300000;

  // ISO-TP reassembly of the SME's answers on 0x607 to our requests (tester address 0xF1). The
  // buffer holds a 19 02 answer with MAX_DTC_COUNT codes; longer answers are counted, not kept.
  static constexpr uint16_t UDS_RX_MAX = 3 + 4 * DATALAYER_BATTERY_DTC_TYPE::MAX_DTC_COUNT;
  uint8_t uds_rx[UDS_RX_MAX];
  uint16_t uds_rx_length = 0;    // length the SME announced
  uint16_t uds_rx_received = 0;  // bytes received, only the first UDS_RX_MAX are kept
  bool uds_rx_active = false;    // a multi-frame answer is being collected
  // The SME answered 7F xx 78 (answer coming). It ignores new requests until the real answer, which
  // can take up to 5 s, so polling waits for it, at most UDS_PENDING_TIMEOUT_MS.
  bool uds_rx_pending = false;
  unsigned long uds_pending_ms = 0;
  static constexpr unsigned long UDS_PENDING_TIMEOUT_MS = 6000;
  bool uds_answer_pending(unsigned long currentMillis) {
    return uds_rx_pending && currentMillis - uds_pending_ms < UDS_PENDING_TIMEOUT_MS;
  }
  void start_uds_request(const CAN_frame* request);
  bool collect_uds_answer(const CAN_frame& rx_frame);
  void handle_dtc_answer();
  void handle_contactor_release_answer();

  // 0xDFE2 SYMMETRIERBAND is left out: it answers 7F 22 72 after 5 s, also in the extended session.
  // 0x6516 ST_SYM_MODUS is left out too: it only ever answered 01.
  SymDidRead sym_reads[SYM_DID_COUNT] = {{0xDDC9, "Last balancing durations"},     // MAX_SYM_DAUER
                                         {0xDDC6, "Balancings in pack life"},      // HISTO_SYM_DAUER
                                         {0xDDC8, "Max SOC delta last 5 trips"}};  // SYM_DELTASOC
  uint8_t sym_index = 0;  // entry of sym_reads being polled while cmdState is SYM_INFO
  // Read after startup and after offline balancing ends: the history cannot change while the pack runs.
  // A round where a read got no answer is repeated.
  bool sym_poll_due = true;
  unsigned long sym_round_ms = 0;  // millis() when the current round started
  CAN_frame BMW_6F1_SYM = {.FD = false, .ext_ID = false, .DLC = 5, .ID = 0x6F1, .data = {0x07, 0x03, 0x22, 0x00, 0x00}};
  void send_sym_request();
  void handle_sym_response();

  // Last balancing session: the SME time of the newest 0xDDC9 record at Start Balancing. A different
  // newest record read after Stop Balancing means the pack balanced during the session.
  enum BalancingSession : uint8_t { SESSION_NONE, SESSION_RUNNING, SESSION_ENDED };
  BalancingSession balancing_session = SESSION_NONE;
  bool session_ref_valid = false;
  uint32_t session_ref_sme_time = 0;
  unsigned long session_end_ms = 0;
  // Cell delta at Start Balancing, and from the first min/max answer after Stop Balancing
  // (the values at Stop are still the ones from before the battery slept). -1 = not measured.
  int16_t session_start_delta_mV = -1;
  int16_t session_end_delta_mV = -1;
  const SymDidRead* last_balancings();  // the 0xDDC9 entry, if it holds at least one record

  // SOC calibration, run from transmit_can(). The steps keep this order: the code compares them.
  enum SocCalStep : uint8_t {
    CAL_IDLE,
    CAL_STOP_POWER,   // power limits 0 W, wait for the current to drop
    CAL_OPENING,      // 0x10B open, wait for the SME to report open contactors
    CAL_SETTLE,       // let the voltage settle
    CAL_READ_BEFORE,  // 22 DD C4
    CAL_WRITE,        // 2E DD 78 01
    CAL_WAIT,         // give the SME time to recalibrate
    CAL_READ_AFTER,   // 22 DD C4
    CAL_DONE,
    CAL_FAILED
  };
  enum SocCalFailure : uint8_t {
    CAL_FAIL_NONE,
    CAL_FAIL_BALANCING,
    CAL_FAIL_NOT_OPEN,
    CAL_FAIL_REFUSED,
    CAL_FAIL_NO_ANSWER,
    CAL_FAIL_READ
  };
  static constexpr unsigned long SOC_CAL_STOP_POWER_MAX_MS = 10000;
  static constexpr int16_t SOC_CAL_IDLE_CURRENT_DA = 10;  // 1 A
  static constexpr unsigned long SOC_CAL_OPEN_TIMEOUT_MS = 30000;
  static constexpr unsigned long SOC_CAL_SETTLE_MS = 5000;
  static constexpr unsigned long SOC_CAL_WAIT_MS = 30000;
  volatile bool soc_cal_requested = false;  // set by the button, taken by transmit_can()
  volatile SocCalStep soc_cal_step = CAL_IDLE;
  volatile SocCalFailure soc_cal_failure = CAL_FAIL_NONE;
  uint8_t soc_cal_nrc = 0;      // negative response code behind CAL_FAIL_REFUSED / CAL_FAIL_READ
  int32_t soc_cal_before = -1;  // raw SOC 0xDDC4 in 0.01 %, -1 = not read
  int32_t soc_cal_after = -1;
  unsigned long soc_cal_step_ms = 0;
  bool soc_cal_answered = false;     // the SME answered the request of the current SOC_CAL slot
  uint8_t soc_cal_resume_state = 0;  // CmdState where polling goes on after the SOC_CAL slot
  bool soc_cal_holds_contactors_open() { return soc_cal_step >= CAL_OPENING && soc_cal_step <= CAL_READ_AFTER; }
  bool soc_cal_wants_uds() {
    return soc_cal_step == CAL_READ_BEFORE || soc_cal_step == CAL_WRITE || soc_cal_step == CAL_READ_AFTER;
  }
  void soc_cal_set_step(SocCalStep step);
  void soc_cal_fail(SocCalFailure failure);
  void run_soc_calibration(unsigned long currentMillis);
  void handle_soc_cal_answer();

#endif  // SMALL_FLASH_DEVICE
  enum BalancingState { NONE, REQUESTED, STARTING, EXECUTING };
  BalancingState UserRequestBalancing = NONE;
  unsigned long UserRequestBalancingMillis = 0;

  const int MAX_CELL_VOLTAGE_60AH = 4110;   // Battery is put into emergency stop if one cell goes over this value
  const int MIN_CELL_VOLTAGE_60AH = 2700;   // Battery is put into emergency stop if one cell goes below this value
  const int MAX_CELL_VOLTAGE_94AH = 4150;   // Battery is put into emergency stop if one cell goes over this value
  const int MIN_CELL_VOLTAGE_94AH = 2700;   // Battery is put into emergency stop if one cell goes below this value
  const int MAX_CELL_VOLTAGE_120AH = 4210;  // Battery is put into emergency stop if one cell goes over this value
  const int MIN_CELL_VOLTAGE_120AH = 2790;  // Battery is put into emergency stop if one cell goes below this value
  const int MAX_CELL_DEVIATION_MV = 250;    // LED turns yellow on the board if mv delta exceeds this value
  const int MAX_PACK_VOLTAGE_60AH = 3950;   // Charge stops if pack voltage exceeds this value
  const int MIN_PACK_VOLTAGE_60AH = 2590;   // Discharge stops if pack voltage exceeds this value
  const int MAX_PACK_VOLTAGE_94AH = 3985;   // Charge stops if pack voltage exceeds this value
  const int MIN_PACK_VOLTAGE_94AH = 2590;   // Discharge stops if pack voltage exceeds this value
  const int MAX_PACK_VOLTAGE_120AH = 4032;  // Charge stops if pack voltage exceeds this value
  const int MIN_PACK_VOLTAGE_120AH = 2680;  // Discharge stops if pack voltage exceeds this value
  const int NUMBER_OF_CELLS = 96;

  DATALAYER_BATTERY_TYPE* datalayer_battery;

  // If not null, this battery decides when the contactor can be closed and writes the value here.
  bool* allows_contactor_closing;

  // If not null, this battery listens to this boolean to determine whether contactor closing is allowed
  bool* contactor_closing_allowed;

  gpio_num_t wakeup_pin;

  unsigned long previousMillis20 = 0;         // will store last time a 20ms CAN Message was send
  unsigned long previousMillis100 = 0;        // will store last time a 100ms CAN Message was send
  unsigned long previousMillis200 = 0;        // will store last time a 200ms CAN Message was send
  unsigned long previousMillis500 = 0;        // will store last time a 500ms CAN Message was send
  unsigned long previousMillis640 = 0;        // will store last time a 600ms CAN Message was send
  unsigned long previousMillis1000 = 0;       // will store last time a 1000ms CAN Message was send
  unsigned long previousMillis1000Part2 = 0;  // will store last time a 1000ms CAN Message was send

  unsigned long previousMillis5000 = 0;   // will store last time a 5000ms CAN Message was send
  unsigned long previousMillis10000 = 0;  // will store last time a 10000ms CAN Message was send

  static const int ALIVE_MAX_VALUE = 14;  // BMW CAN messages contain alive counter, goes from 0...14

#ifndef SMALL_FLASH_DEVICE
  // Internal resistance estimation (ΔV/ΔI EWMA)
  unsigned long previousMillis50 = 0;         // will store last time a 50ms snapshot was taken
  int16_t last_current_dA_50ms = 0;           // current snapshot at previous 50ms tick
  uint16_t last_volts_dV_50ms = 0;            // voltage snapshot at previous 50ms tick
  int16_t rstep_I_before_dA = 0;              // current before detected load step
  uint16_t rstep_V_before_dV = 0;             // voltage before detected load step
  int16_t prev_I_100ms_dA = 0;                // current at previous 100ms tick
  uint16_t prev_V_100ms_dV = 0;               // voltage at previous 100ms tick
  uint8_t rstep_armed = 0;                    // 1 = waiting for post-step voltage settle
  uint8_t rstep_post_delay_ticks = 0;         // ticks remaining before sampling post-step voltage
  uint8_t rstep_cooldown_ticks = 0;           // ticks remaining in cooldown after a measurement
  uint8_t r_est_inited = 0;                   // 1 = EWMA has been seeded
  int32_t r_est_ewma_uV_per_dA = 0;           // EWMA accumulator (scaled by R_EWMA_DEN)
  uint32_t pack_resistance_uV_per_dA = 8000;  // estimated pack resistance; default 80 mΩ

  static constexpr int32_t RSTEP_MIN_DELTA_I_DA = 10;    // minimum current change to trigger step (1 A)
  static constexpr uint8_t RSTEP_POST_DELAY_TICKS = 10;  // 100ms ticks to wait after step before sampling (1 s)
  static constexpr uint8_t RSTEP_COOLDOWN_TICKS = 50;    // 100ms ticks cooldown between measurements (5 s)
  static constexpr int32_t R_MIN_UV_PER_DA = 500;        // lower sanity limit (5 mΩ)
  static constexpr int32_t R_MAX_UV_PER_DA = 50000;      // upper sanity limit (500 mΩ)
  static constexpr int32_t R_EWMA_DEN = 100;             // EWMA denominator (α = 1/100)

  // SOC_Havrla voltage-based SOC estimation
  int16_t havrla_correction_offset_mOhm = -10;  // additional IR correction offset (tunable)
  uint16_t soc_havrla_pptt = 0;                 // voltage-based SOC in pptt (0-10000)
  int32_t soc_havrla_ewma = -1;                 // EWMA accumulator, stored as SOC * HAVRLA_EWMA_DEN
  bool soc_havrla_initialized = false;          // filter has been seeded
  uint32_t soc_havrla_last_slow_update_ms = 0;  // timestamp for the 1 %/min slow filter

  // SOC reported to the inverter while SOC_Havrla is active: whole percent with 1 % hysteresis
  uint16_t soc_report_pptt = 0;
  bool soc_report_initialized = false;

  // Cell voltage based charge/discharge limits: tightened immediately, released slowly
  bool havrla_cell_charge_limit_filter_initialized = false;
  uint16_t havrla_cell_charge_limit_filtered_current_dA = 0;
  uint32_t havrla_cell_charge_limit_last_update_ms = 0;
  bool havrla_cell_discharge_limit_filter_initialized = false;
  uint16_t havrla_cell_discharge_limit_filtered_current_dA = 0;
  uint32_t havrla_cell_discharge_limit_last_update_ms = 0;

  void calculate_soc_havrla();
  uint16_t update_soc_report_whole_percent(uint16_t source_soc_pptt);
  void apply_havrla_power_limits();
#endif  // SMALL_FLASH_DEVICE

  uint8_t increment_alive_counter(uint8_t counter);

  enum BatterySize { BATTERY_60AH, BATTERY_94AH, BATTERY_120AH };
  BatterySize detectedBattery = BATTERY_60AH;

  enum CmdState {
    SOH,
    CELL_VOLTAGE_MINMAX,
    CELL_VOLTAGE_MINMAX2,
    SOC,
    CELL_VOLTAGE_CELLNO,
    CELL_VOLTAGE_CELLNO_LAST,
    CLEAR_DTC,
    READ_DTC,
    READ_DTC_WAIT,
    CONTACTOR_RELEASE,
    SYM_INFO,
    SOC_CAL,  // a SOC calibration request takes one slot, then polling goes on where it was
    OFF
  };

  CmdState cmdState = SOC;

  /* CAN messages from PT-CAN2 not needed to operate the battery
     0AA 105 13D 0BB 0AD 0A5 150 100 1A1 10E 153 197 429 1AA 12F 59A 2E3 2BE 211 2b3 3FD 2E8 2B7 29D 29C 29B 2C0 330
     32F 326 55E 515 509 50A 51A 2F5 3A4 432 3C9
     */

  CAN_frame BMW_10B = {.FD = false,
                       .ext_ID = false,
                       .DLC = 3,
                       .ID = 0x10B,
                       .data = {0xCD, 0x00, 0xFC}};  // Contactor closing command
  static constexpr CAN_frame BMW_108 = {
      .FD = false,
      .ext_ID = false,
      .DLC = 8,
      .ID = 0x108,
      .data = {0x00, 0x7D, 0xFF, 0xFF, 0x07, 0xF1, 0xFF, 0xFF}};  // Actual Charging Electronics Data
  CAN_frame BMW_12F = {.FD = false,
                       .ext_ID = false,
                       .DLC = 8,
                       .ID = 0x12F,
                       .data = {0xE6, 0x24, 0x86, 0x1A, 0xF1, 0x31, 0x30, 0x00}};  //0x12F Wakeup VCU
  CAN_frame BMW_13E = {.FD = false,
                       .ext_ID = false,
                       .DLC = 8,
                       .ID = 0x13E,
                       .data = {0xFF, 0x31, 0xFA, 0xFA, 0xFA, 0xFA, 0x0C, 0x00}};
  static constexpr CAN_frame BMW_192 = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 8,
                                        .ID = 0x192,
                                        .data = {0xFF, 0xFF, 0xA3, 0x8F, 0x93, 0xFF, 0xFF, 0xFF}};
  CAN_frame BMW_19B = {.FD = false,
                       .ext_ID = false,
                       .DLC = 8,
                       .ID = 0x19B,
                       .data = {0x20, 0x40, 0x40, 0x55, 0xFD, 0xFF, 0xFF, 0xFF}};
  static constexpr CAN_frame BMW_19E = {
      .FD = false,
      .ext_ID = false,
      .DLC = 8,
      .ID = 0x19E,
      .data = {0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF}};  // Subsystems Control
  CAN_frame BMW_1D0 = {.FD = false,
                       .ext_ID = false,
                       .DLC = 8,
                       .ID = 0x1D0,
                       .data = {0x4D, 0xF0, 0xAE, 0xF8, 0xFF, 0xFF, 0xFF, 0xFF}};
  static constexpr CAN_frame BMW_2CA = {.FD = false, .ext_ID = false, .DLC = 2, .ID = 0x2CA, .data = {0x57, 0x57}};
  static constexpr CAN_frame BMW_2E2 = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 8,
                                        .ID = 0x2E2,
                                        .data = {0x4F, 0xDB, 0x7F, 0xB9, 0x07, 0x51, 0xff, 0x00}};
  CAN_frame BMW_30B = {.FD = false,
                       .ext_ID = false,
                       .DLC = 8,
                       .ID = 0x30B,
                       .data = {0xe1, 0xf0, 0xff, 0xff, 0xf1, 0xff, 0xff, 0xff}};
  CAN_frame BMW_328 = {.FD = false,
                       .ext_ID = false,
                       .DLC = 6,
                       .ID = 0x328,
                       .data = {0xB0, 0xE4, 0x87, 0x0E, 0x30, 0x22}};
  static constexpr CAN_frame BMW_37B = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 6,
                                        .ID = 0x37B,
                                        .data = {0x40, 0x00, 0x00, 0xFF, 0xFF, 0x00}};
  static constexpr CAN_frame BMW_380 = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 7,
                                        .ID = 0x380,
                                        .data = {0x56, 0x5A, 0x37, 0x39, 0x34, 0x34, 0x34}};
  static constexpr CAN_frame BMW_3A0 = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 8,
                                        .ID = 0x3A0,
                                        .data = {0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC}};
  CAN_frame BMW_3A7 = {.FD = false,
                       .ext_ID = false,
                       .DLC = 7,
                       .ID = 0x3A7,
                       .data = {0x05, 0xF5, 0x0A, 0x00, 0x4F, 0x11, 0xF0}};
  CAN_frame BMW_3C5 = {.FD = false,
                       .ext_ID = false,
                       .DLC = 8,
                       .ID = 0x3C5,
                       .data = {0x30, 0x05, 0x47, 0x70, 0x2c, 0xce, 0xc3, 0x34}};
  static constexpr CAN_frame BMW_3CA = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 8,
                                        .ID = 0x3CA,
                                        .data = {0x87, 0x80, 0x30, 0x0C, 0x0C, 0x81, 0xFF, 0xFF}};
  static constexpr CAN_frame BMW_3D0 = {.FD = false, .ext_ID = false, .DLC = 2, .ID = 0x3D0, .data = {0xFD, 0xFF}};
  static constexpr CAN_frame BMW_3E4 = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 6,
                                        .ID = 0x3E4,
                                        .data = {0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF}};
  CAN_frame BMW_3E5 = {.FD = false, .ext_ID = false, .DLC = 3, .ID = 0x3E5, .data = {0xFC, 0xFF, 0xFF}};
  CAN_frame BMW_3E8 = {.FD = false, .ext_ID = false, .DLC = 2, .ID = 0x3E8, .data = {0xF0, 0xFF}};  //1000ms OBD reset
  CAN_frame BMW_3E9 = {.FD = false,
                       .ext_ID = false,
                       .DLC = 8,
                       .ID = 0x3E9,
                       .data = {0x08, 0x52, 0x41, 0x00, 0x00, 0x00, 0x00, 0x00}};
  CAN_frame BMW_3EC = {.FD = false,
                       .ext_ID = false,
                       .DLC = 8,
                       .ID = 0x3EC,
                       .data = {0xF5, 0x10, 0x00, 0x00, 0x80, 0x25, 0x0F, 0xFC}};
  CAN_frame BMW_3F9 = {.FD = false,
                       .ext_ID = false,
                       .DLC = 8,
                       .ID = 0x3F9,
                       .data = {0xA7, 0x2A, 0x00, 0xE2, 0xA6, 0x30, 0xC3, 0xFF}};
  static constexpr CAN_frame BMW_3FB = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 6,
                                        .ID = 0x3FB,
                                        .data = {0xFF, 0xFF, 0xFF, 0xFF, 0x5F, 0x00}};
  CAN_frame BMW_3FC = {.FD = false, .ext_ID = false, .DLC = 3, .ID = 0x3FC, .data = {0xC0, 0xF9, 0x0F}};
  static constexpr CAN_frame BMW_418 = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 8,
                                        .ID = 0x418,
                                        .data = {0xFF, 0x7C, 0xFF, 0x00, 0xC0, 0x3F, 0xFF, 0xFF}};
  static constexpr CAN_frame BMW_41D = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 4,
                                        .ID = 0x41D,
                                        .data = {0xFF, 0xF7, 0x7F, 0xFF}};
  CAN_frame BMW_433 = {.FD = false,
                       .ext_ID = false,
                       .DLC = 4,
                       .ID = 0x433,
                       .data = {0xFF, 0x00, 0x0F, 0xFF}};  // HV specification
  static constexpr CAN_frame BMW_512 = {
      .FD = false,
      .ext_ID = false,
      .DLC = 8,
      .ID = 0x512,
      .data = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x12}};  // 0x512 Network management
  static constexpr CAN_frame BMW_592_0 = {.FD = false,
                                          .ext_ID = false,
                                          .DLC = 8,
                                          .ID = 0x592,
                                          .data = {0x86, 0x10, 0x07, 0x21, 0x6e, 0x35, 0x5e, 0x86}};
  static constexpr CAN_frame BMW_592_1 = {.FD = false,
                                          .ext_ID = false,
                                          .DLC = 8,
                                          .ID = 0x592,
                                          .data = {0x86, 0x21, 0xb4, 0xdd, 0x00, 0x00, 0x00, 0x00}};
  static constexpr CAN_frame BMW_5F8 = {.FD = false,
                                        .ext_ID = false,
                                        .DLC = 8,
                                        .ID = 0x5F8,
                                        .data = {0x64, 0x01, 0x00, 0x0B, 0x92, 0x03, 0x00, 0x05}};
  static constexpr CAN_frame BMW_6F1_CELL = {.FD = false,
                                             .ext_ID = false,
                                             .DLC = 5,
                                             .ID = 0x6F1,
                                             .data = {0x07, 0x03, 0x22, 0xDD, 0xBF}};
  static constexpr CAN_frame BMW_6F1_SOH = {.FD = false,
                                            .ext_ID = false,
                                            .DLC = 5,
                                            .ID = 0x6F1,
                                            .data = {0x07, 0x03, 0x22, 0x63, 0x35}};
  static constexpr CAN_frame BMW_6F1_SOC = {.FD = false,
                                            .ext_ID = false,
                                            .DLC = 5,
                                            .ID = 0x6F1,
                                            .data = {0x07, 0x03, 0x22, 0xDD, 0xBC}};
  static constexpr CAN_frame BMW_6F1_CELL_VOLTAGE_AVG = {.FD = false,
                                                         .ext_ID = false,
                                                         .DLC = 5,
                                                         .ID = 0x6F1,
                                                         .data = {0x07, 0x03, 0x22, 0xDF, 0xA0}};
  static constexpr CAN_frame BMW_6F1_CONTINUE = {.FD = false,
                                                 .ext_ID = false,
                                                 .DLC = 4,
                                                 .ID = 0x6F1,
                                                 .data = {0x07, 0x30, 0x00, 0x02}};
  // DTCs failed now or confirmed. Mask FF also lists the SME's whole history (225 codes on a test pack).
  static constexpr CAN_frame BMW_6F1_READ_DTC = {.FD = false,
                                                 .ext_ID = false,
                                                 .DLC = 5,
                                                 .ID = 0x6F1,
                                                 .data = {0x07, 0x03, 0x19, 0x02, 0x09}};
  static constexpr CAN_frame BMW_6F1_CONTACTOR_RELEASE = {.FD = false,
                                                          .ext_ID = false,
                                                          .DLC = 5,
                                                          .ID = 0x6F1,
                                                          .data = {0x07, 0x03, 0x22, 0xDD, 0x61}};
  static constexpr CAN_frame BMW_6F1_SOC_RECAL = {.FD = false,
                                                  .ext_ID = false,
                                                  .DLC = 6,
                                                  .ID = 0x6F1,
                                                  .data = {0x07, 0x04, 0x2E, 0xDD, 0x78, 0x01}};
  static constexpr CAN_frame BMW_6F1_SOC_RAW = {.FD = false,
                                                .ext_ID = false,
                                                .DLC = 5,
                                                .ID = 0x6F1,
                                                .data = {0x07, 0x03, 0x22, 0xDD, 0xC4}};
  static constexpr CAN_frame BMW_6F1_CLEAR_DTC = {.FD = false,
                                                  .ext_ID = false,
                                                  .DLC = 6,
                                                  .ID = 0x6F1,
                                                  .data = {0xDF, 0x04, 0x14, 0xFF, 0xFF, 0xFF}};
  CAN_frame BMW_6F4_CELL_VOLTAGE_CELLNO = {.FD = false,
                                           .ext_ID = false,
                                           .DLC = 7,
                                           .ID = 0x6F4,
                                           .data = {0x07, 0x05, 0x31, 0x01, 0xAD, 0x6E, 0x01}};
  static constexpr CAN_frame BMW_6F4_CELL_CONTINUE = {.FD = false,
                                                      .ext_ID = false,
                                                      .DLC = 6,
                                                      .ID = 0x6F4,
                                                      .data = {0x07, 0x04, 0x31, 0x03, 0xAD, 0x6E}};

  //The above CAN messages need to be sent towards the battery to keep it alive

  // Balancing shutdown sequence constants (mirrors real car discharge log).
  // Timing is measured from the moment 0x3E9 byte2 -> 0x41 (charge-finished signal),
  // which coincides with balancing_start_time.
  static const uint8_t BMW_12F_BYTE3_ACTIVE = 0xDD;       // Normal operation value for byte3
  static const int BALANCING_CONTACTOR_DELAY_MS = 54000;  // Open contactors ~54s after charge-finished
  static const int BALANCING_CAN_STOP_DELAY_MS = 96000;   // Stop all CAN ~96s after charge-finished (battery sleeps)
  static const int BALANCING_12F_STEPS = 9;
  // Charging power reported to the battery in 0x3E9 while in charge mode (not balancing)
  static const uint16_t CHARGING_PWR_REPORTED_W = 2000;
  const unsigned long balancing_12F_times[BALANCING_12F_STEPS] = {0, 625, 1250, 1875, 2500, 3125, 3750, 4375, 5000};
  const uint8_t balancing_12F_values[BALANCING_12F_STEPS] = {0xDD, 0x6D, 0x5D, 0x5C, 0x4C, 0x3C, 0x2C, 0x1C, 0x1A};

  bool balancing_mode_active = false;
  bool can_communication_stopped = false;
  unsigned long balancing_start_time = 0;

  // Contactor-engagement watchdog: recovers the battery when it latches "Error precharge
  // blocked" and refuses to engage despite a close command. After CONTACTOR_ENGAGE_TIMEOUT_MS
  // without "engaged", it pulses wakeup low (sending open on CAN), then wakeup high and
  // resumes the close command. Limited to MAX_CONTACTOR_RECOVERY_ATTEMPTS attempts.
  enum ContactorWatchdogState { CW_MONITOR, CW_RECOVERY_OPEN_LOW };
  ContactorWatchdogState cw_state = CW_MONITOR;
  unsigned long cw_close_request_start = 0;   // when the current un-engaged close began
  unsigned long cw_recovery_phase_start = 0;  // start of the wakeup-low pulse
  uint8_t cw_recovery_attempts = 0;
  bool cw_gave_up_event_sent = false;          // ensures EVENT_CONTACTOR_WATCHDOG_FAILED fires only once per arm cycle
  bool contactor_recovery_force_open = false;  // force BMW_10B open during recovery
  bool contactor_recovery_force_wakeup_low = false;  // force wakeup pin low during recovery
  static const unsigned long CONTACTOR_ENGAGE_TIMEOUT_MS = 3000;
  static const unsigned long RECOVERY_WAKEUP_LOW_MS = 2000;
  static const uint8_t MAX_CONTACTOR_RECOVERY_ATTEMPTS = 3;
  void monitor_contactor_engagement(unsigned long currentMillis);

  uint8_t startup_counter_contactor = 0;
  uint8_t alive_counter_20ms = 0;
  uint8_t alive_counter_100ms = 0;
  uint8_t alive_counter_200ms = 0;
  uint8_t alive_counter_500ms = 0;
  uint8_t alive_counter_1000ms = 0;
  uint8_t alive_counter_5000ms = 0;
  uint8_t BMW_1D0_counter = 0;
  uint8_t BMW_13E_counter = 0;
  uint8_t BMW_380_counter = 0;
  uint32_t BMW_328_seconds = 243785948;  // Initialized to make the battery think vehicle was made 7.7years ago
  uint16_t BMW_328_days =
      9244;  //Time since 1.1.2000. Hacky implementation to make it think current date is 23rd April 2025
  uint32_t BMS_328_seconds_to_day = 0;  //Counter to keep track of days uptime

  bool battery_awake = false;
  bool battery_info_available = false;
  bool skipCRCCheck = false;
  bool CRCCheckPassedPreviously = false;

  uint16_t cellvoltage_temp_mV = 0;
  uint32_t battery_serial_number = 0;
  uint32_t battery_available_power_shortterm_charge = 0;
  uint32_t battery_available_power_shortterm_discharge = 0;
  uint32_t battery_available_power_longterm_charge = 0;
  uint32_t battery_available_power_longterm_discharge = 0;
  uint32_t battery_BEV_available_power_shortterm_charge = 0;
  uint32_t battery_BEV_available_power_shortterm_discharge = 0;
  uint32_t battery_BEV_available_power_longterm_charge = 0;
  uint32_t battery_BEV_available_power_longterm_discharge = 0;
  uint16_t battery_energy_content_maximum_Wh = 0;
  uint16_t battery_display_SOC = 100;
  uint16_t battery_volts = 0;
  uint16_t temp_voltage = 0;
  uint16_t battery_HVBatt_SOC = 0;
  uint16_t battery_DC_link_voltage = 0;
  uint16_t battery_max_charge_voltage = 0;
  uint16_t battery_min_discharge_voltage = 0;
  uint16_t battery_predicted_energy_charge_condition = 0;
  uint16_t battery_predicted_energy_charging_target = 0;
  uint16_t battery_actual_value_power_heating = 0;  //0 - 4094 W
  uint16_t battery_prediction_voltage_shortterm_charge = 0;
  uint16_t battery_prediction_voltage_shortterm_discharge = 0;
  uint16_t battery_prediction_voltage_longterm_charge = 0;
  uint16_t battery_prediction_voltage_longterm_discharge = 0;
  uint16_t battery_prediction_duration_charging_minutes = 0;
  uint16_t battery_target_voltage_in_CV_mode = 0;
  uint16_t battery_soc = 0;
  uint16_t battery_soc_hvmax = 0;
  uint16_t battery_soc_hvmin = 0;
  uint16_t battery_capacity_cah = 0;
  int16_t battery_temperature_HV = 0;
  int16_t battery_temperature_heat_exchanger = 0;
  int16_t battery_temperature_max = 0;
  int16_t battery_temperature_min = 0;
  int16_t battery_max_charge_amperage = 0;
  int16_t battery_max_discharge_amperage = 0;
  int16_t battery_current = 0;
  uint8_t battery_status_error_isolation_external_Bordnetz = 0;
  uint8_t battery_status_error_isolation_internal_Bordnetz = 0;
  uint8_t battery_request_cooling = 0;
  uint8_t battery_status_valve_cooling = 0;
  uint8_t battery_status_error_locking = 0;
  uint8_t battery_status_precharge_locked = 0;
  uint8_t battery_status_disconnecting_switch = 0;
  uint8_t battery_status_emergency_mode = 0;
  uint8_t battery_request_service = 0;
  uint8_t battery_error_emergency_mode = 0;
  uint8_t battery_status_error_disconnecting_switch = 0;
  uint8_t battery_status_warning_isolation = 0;
  uint8_t battery_status_cold_shutoff_valve = 0;
  uint8_t battery_request_open_contactors = 0;
  uint8_t battery_request_open_contactors_instantly = 0;
  uint8_t battery_request_open_contactors_fast = 0;
  uint8_t battery_charging_condition_delta = 0;
  uint8_t battery_status_service_disconnection_plug = 0;
  uint8_t battery_status_measurement_isolation = 0;
  uint8_t battery_request_abort_charging = 0;
  uint8_t battery_prediction_time_end_of_charging_minutes = 0;
  uint8_t battery_request_operating_mode = 0;
  uint8_t battery_request_charging_condition_minimum = 0;
  uint8_t battery_request_charging_condition_maximum = 0;
  uint8_t battery_status_cooling_HV = 0;      //1 works, 2 does not start
  uint8_t battery_status_diagnostics_HV = 0;  // 0 all OK, 1 HV protection function error, 2 diag not yet expired
  uint8_t battery_status_diagnosis_powertrain_maximum_multiplexer = 0;
  uint8_t battery_status_diagnosis_powertrain_immediate_multiplexer = 0;
  uint8_t battery_ID2 = 0;
  uint8_t battery_soh = 99;

  uint8_t message_data[50];
  uint8_t next_data = 0;
  uint8_t current_cell_polled = 0;
};

#endif
