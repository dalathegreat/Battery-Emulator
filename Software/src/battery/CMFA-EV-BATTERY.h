#ifndef CMFA_EV_BATTERY_H
#define CMFA_EV_BATTERY_H

#include "../datalayer/datalayer.h"
#include "UdsCanBattery.h"

class CmfaEvBattery : public UdsCanBattery {
 public:
  // Use this constructor for the second battery.
  CmfaEvBattery(DATALAYER_BATTERY_TYPE* datalayer_ptr, CAN_Interface targetCan) : UdsCanBattery(targetCan) {
    datalayer_battery = datalayer_ptr;
    allows_contactor_closing = nullptr;
    dtc = &datalayer_battery->dtc;

    average_voltage_of_cells = 0;
  }

  // Use the default constructor to create the first or single battery.
  CmfaEvBattery() : UdsCanBattery() {
    datalayer_battery = &datalayer.battery;
    allows_contactor_closing = &datalayer.system.status.battery_allows_contactor_closing;
    dtc = &datalayer_battery->dtc;
  }

  virtual void setup(void);
  virtual void handle_incoming_can_frame(CAN_frame rx_frame);
  virtual void update_values();
  virtual void transmit_can(unsigned long currentMillis);
  static constexpr const char* Name = "CMFA platform, 27 kWh battery";

  String get_uds_info_html() override;
  const char* get_dtc_json_filename() override { return "cmfa_dacia_spring_renault_kze_dtc.json"; }

  // DTCs are read from / cleared on both the LBC and LBC2 (the second
  // controller, which measures the isolation). The LBC's codes go to the
  // datalayer `dtc`, LBC2's to `dtc_lbc2`.
  void read_DTC() override;
  void reset_DTC() override;
  String get_uds_dtc_html() override;

  static constexpr uint8_t FAULT_SEVERITY_UNKNOWN = 0xFF;
  // Fault severity (0-3) from 0x127 byte 3 and 0x3D7 byte 2, or
  // FAULT_SEVERITY_UNKNOWN. Bit positions are those of the Zoe Gen1 LBC
  // firmware (its 0x155 and 0x425), which only balances at severity 0.
  static uint8_t decode_fault_severity(uint8_t b3_127, uint8_t b2_3D7);
  // Isolation resistance in kOhm from 0x431 bytes 0-1, or -1 if unavailable.
  static int32_t decode_isolation_kOhm(uint16_t raw_431);

  // NVROL reset: 10 03 / 31 01 B0 09 / 10 03 / 2E 92 81 01, then let the BMS
  // sleep for 30 s (the same sequence as the Zoe Gen2).
  bool supports_reset_NVROL() override { return true; }
  void reset_NVROL() override;

  // BMS reset: ramp the current down, send the car's shutdown sequence, stay
  // silent for 30 s so the BMS goes to sleep, then wake it again.
  bool supports_reset_BMS() override { return true; }
  void reset_BMS() override { begin_sleep("BMS reset"); }

  // Pretend to be a charging car, the BMS then balances like it does on AC
  // charge.
  bool supports_balancing_request() override { return true; }
  void initiate_balancing() override { car_mode = CAR_MODE_CHARGING; }
  void end_balancing() override { car_mode = CAR_MODE_IDLE; }

 protected:
  // Called by the UDS superclass for each successful PID query response.
  uint16_t handle_pid(uint16_t pid, uint32_t value, const uint8_t* data, uint16_t length) override;
  void on_uds_sequence_step(uint16_t state, uint8_t sid, const uint8_t* data, uint16_t len) override;
  void on_uds_sequence_timeout(uint16_t state) override;

 private:
  DATALAYER_BATTERY_TYPE* datalayer_battery;

  // If not null, this battery decides when the contactor can be closed and writes the value here.
  bool* allows_contactor_closing;

  uint16_t rescale_raw_SOC(uint32_t raw_SOC);

  static const int MAX_PACK_VOLTAGE_DV = 3040;  // 5000 = 500.0V
  static const int MIN_PACK_VOLTAGE_DV = 2185;
  static const int MAX_CELL_DEVIATION_MV = 100;
  static const int MAX_CELL_VOLTAGE_MV = 4250;  // Emergency stop if above
  static const int MIN_CELL_VOLTAGE_MV = 2700;  // Emergency stop if below

  // OBD2 PID polls
  static const int PID_POLL_SOCZ = 0x9001;
  static const int PID_POLL_USOC = 0x9002;
  static const int PID_POLL_SOH_AVERAGE = 0x9003;
  static const int PID_POLL_PACK_VOLTAGE = 0x9005;
  static const int PID_POLL_AVERAGE_VOLTAGE_OF_CELLS = 0x9006;
  static const int PID_POLL_HIGHEST_CELL_VOLTAGE = 0x9007;
  static const int PID_POLL_CELL_NUMBER_HIGHEST_VOLTAGE = 0x9008;
  static const int PID_POLL_LOWEST_CELL_VOLTAGE = 0x9009;
  static const int PID_POLL_CELL_NUMBER_LOWEST_VOLTAGE = 0x900A;
  static const int PID_POLL_CURRENT_OFFSET = 0x900C;
  static const int PID_POLL_INSTANT_CURRENT = 0x900D;
  static const int PID_POLL_MAX_REGEN = 0x900E;
  static const int PID_POLL_MAX_DISCHARGE_POWER = 0x900F;
  static const int PID_POLL_12V_BATTERY = 0x9011;
  static const int PID_POLL_AVERAGE_TEMPERATURE = 0x9012;
  static const int PID_POLL_MIN_TEMPERATURE = 0x9013;
  static const int PID_POLL_MAX_TEMPERATURE = 0x9014;
  static const int PID_POLL_MAX_CHARGE_POWER = 0x9018;
  static const int PID_POLL_END_OF_CHARGE_FLAG = 0x9019;
  static const int PID_POLL_INTERLOCK_FLAG = 0x901A;
  static const int PID_POLL_BATTERY_IDENTIFICATION = 0x901B;
  static const int PID_POLL_SOC_MIN = 0x91B9;              //Same as on Zoe2
  static const int PID_POLL_SOC_MAX = 0x91BA;              //Same as on Zoe2
  static const int PID_POLL_100MS_CURRENT = 0x925D;        //Same as on Zoe?
  static const int PID_POLL_TEMPORISATION = 0x9281;        //Same as on Zoe?
  static const int PID_POLL_PACK_TIME_LIFE = 0x91C1;       //Same as on Zoe?
  static const int PID_POLL_ABSOLUTE_TIME_SAVED = 0x9261;  //Same as on Zoe?
  static const int PID_POLL_CELL_1 = 0x9021;
  static const int PID_POLL_CELL_2 = 0x9022;
  static const int PID_POLL_CELL_3 = 0x9023;
  static const int PID_POLL_CELL_4 = 0x9024;
  static const int PID_POLL_CELL_5 = 0x9025;
  static const int PID_POLL_CELL_6 = 0x9026;
  static const int PID_POLL_CELL_7 = 0x9027;
  static const int PID_POLL_CELL_8 = 0x9028;
  static const int PID_POLL_CELL_9 = 0x9029;
  static const int PID_POLL_CELL_10 = 0x902A;
  static const int PID_POLL_CELL_11 = 0x902B;
  static const int PID_POLL_CELL_12 = 0x902C;
  static const int PID_POLL_CELL_13 = 0x902D;
  static const int PID_POLL_CELL_14 = 0x902E;
  static const int PID_POLL_CELL_15 = 0x902F;
  static const int PID_POLL_CELL_16 = 0x9030;
  static const int PID_POLL_CELL_17 = 0x9031;
  static const int PID_POLL_CELL_18 = 0x9032;
  static const int PID_POLL_CELL_19 = 0x9033;
  static const int PID_POLL_CELL_20 = 0x9034;
  static const int PID_POLL_CELL_21 = 0x9035;
  static const int PID_POLL_CELL_22 = 0x9036;
  static const int PID_POLL_CELL_23 = 0x9037;
  static const int PID_POLL_CELL_24 = 0x9038;
  static const int PID_POLL_CELL_25 = 0x9039;
  static const int PID_POLL_CELL_26 = 0x903A;
  static const int PID_POLL_CELL_27 = 0x903B;
  static const int PID_POLL_CELL_28 = 0x903C;
  static const int PID_POLL_CELL_29 = 0x903D;
  static const int PID_POLL_CELL_30 = 0x903E;
  static const int PID_POLL_CELL_31 = 0x903F;

  static const int PID_POLL_DIDS_SUPPORTED_IN_RANGE_9041_9060 = 0x9040;

  static const int PID_POLL_CELL_32 = 0x9041;
  static const int PID_POLL_CELL_33 = 0x9042;
  static const int PID_POLL_CELL_34 = 0x9043;
  static const int PID_POLL_CELL_35 = 0x9044;
  static const int PID_POLL_CELL_36 = 0x9045;
  static const int PID_POLL_CELL_37 = 0x9046;
  static const int PID_POLL_CELL_38 = 0x9047;
  static const int PID_POLL_CELL_39 = 0x9048;
  static const int PID_POLL_CELL_40 = 0x9049;
  static const int PID_POLL_CELL_41 = 0x904A;
  static const int PID_POLL_CELL_42 = 0x904B;
  static const int PID_POLL_CELL_43 = 0x904C;
  static const int PID_POLL_CELL_44 = 0x904D;
  static const int PID_POLL_CELL_45 = 0x904E;
  static const int PID_POLL_CELL_46 = 0x904F;
  static const int PID_POLL_CELL_47 = 0x9050;
  static const int PID_POLL_CELL_48 = 0x9051;
  static const int PID_POLL_CELL_49 = 0x9052;
  static const int PID_POLL_CELL_50 = 0x9053;
  static const int PID_POLL_CELL_51 = 0x9054;
  static const int PID_POLL_CELL_52 = 0x9055;
  static const int PID_POLL_CELL_53 = 0x9056;
  static const int PID_POLL_CELL_54 = 0x9057;
  static const int PID_POLL_CELL_55 = 0x9058;
  static const int PID_POLL_CELL_56 = 0x9059;
  static const int PID_POLL_CELL_57 = 0x905A;
  static const int PID_POLL_CELL_58 = 0x905B;
  static const int PID_POLL_CELL_59 = 0x905C;
  static const int PID_POLL_CELL_60 = 0x905D;
  static const int PID_POLL_CELL_61 = 0x905E;
  static const int PID_POLL_CELL_62 = 0x905F;

  static const int PID_POLL_DIDS_SUPPORTED_IN_RANGE_9061_9080 = 0x9060;

  static const int PID_POLL_CELL_63 = 0x9061;
  static const int PID_POLL_CELL_64 = 0x9062;
  static const int PID_POLL_CELL_65 = 0x9063;
  static const int PID_POLL_CELL_66 = 0x9064;
  static const int PID_POLL_CELL_67 = 0x9065;
  static const int PID_POLL_CELL_68 = 0x9066;
  static const int PID_POLL_CELL_69 = 0x9067;
  static const int PID_POLL_CELL_70 = 0x9068;
  static const int PID_POLL_CELL_71 = 0x9069;
  static const int PID_POLL_CELL_72 = 0x906A;

  static const int PID_POLL_SOH_AVAILABLE_POWER_CALCULATION = 0x91BC;
  static const int PID_POLL_SOH_GENERATED_POWER_CALCULATION = 0x91BD;

  static const int PID_POLL_CUMULATIVE_ENERGY_WHEN_CHARGING = 0x9243;
  static const int PID_POLL_CUMULATIVE_ENERGY_WHEN_DISCHARGING = 0x9245;
  static const int PID_POLL_CUMULATIVE_ENERGY_IN_REGEN = 0x9247;

  static const int PID_POLL_BALANCE_CAPACITY_TOTAL = 0x924F;  //Same as on Zoe?
  static const int PID_POLL_BALANCE_TIME_TOTAL = 0x9250;
  static const int PID_POLL_BALANCE_CAPACITY_SLEEP = 0x9251;
  static const int PID_POLL_BALANCE_TIME_SLEEP = 0x9252;
  static const int PID_POLL_BALANCE_CAPACITY_WAKE = 0x9262;
  static const int PID_POLL_BALANCE_TIME_WAKE = 0x9263;
  static const int PID_POLL_BMS_STATE = 0x9259;
  static const int PID_POLL_BALANCE_SWITCHES = 0x912B;
  static const int PID_POLL_SAFETY_MODE_ROOT_CAUSE = 0x9216;

  // UDS sequence states (see reset_NVROL()).
  enum CmfaSequenceState : uint16_t {
    CMFA_STATE_NVROL_START = 1,
    CMFA_STATE_NVROL_SESSION_1,
    CMFA_STATE_NVROL_ROUTINE,
    CMFA_STATE_NVROL_SESSION_2,
    CMFA_STATE_NVROL_WRITE_TEMPORISATION,
    // DTC read/clear on both controllers. Each step goes to the controller
    // named in the state. The UDS target always goes back to the LBC when the
    // sequence ends, so PID scanning never runs against LBC2.
    CMFA_STATE_DTC_READ_START,
    CMFA_STATE_DTC_READ_LBC,
    CMFA_STATE_DTC_READ_LBC2,
    CMFA_STATE_DTC_CLEAR_START,
    CMFA_STATE_DTC_CLEAR_LBC_SESSION,
    CMFA_STATE_DTC_CLEAR_LBC,
    CMFA_STATE_DTC_CLEAR_LBC2_SESSION,
    CMFA_STATE_DTC_CLEAR_LBC2,
  };
  static constexpr uint32_t LBC_UDS_REQUEST_ID = 0x79B;
  static constexpr uint32_t LBC_UDS_RESPONSE_ID = 0x7BB;
  static constexpr uint32_t LBC2_UDS_REQUEST_ID = 0x796;
  static constexpr uint32_t LBC2_UDS_RESPONSE_ID = 0x7B6;
  void set_uds_target(bool lbc2);
  // The step after `state`, or 0 at the end. `answered` false (the controller
  // stayed silent) skips the rest of that controller's steps.
  static uint16_t next_dtc_step(uint16_t state, bool answered);
  void send_dtc_step(uint16_t state);
  void advance_dtc_sequence(uint16_t state, bool answered);
  DATALAYER_BATTERY_DTC_TYPE dtc_lbc2 = {};
  String last_sequence_status = "None";

  // BMS sleep sequence (reset_BMS() and the end of the NVROL reset)
  enum SleepPhase : uint8_t {
    SLEEP_AWAKE = 0,
    SLEEP_STOPPING,  // Power limits at 0, waiting for the current to settle
    SLEEP_SHUTDOWN,  // Sending the car's 0.9s shutdown sequence (0x3D3 = 0x44)
    SLEEP_SILENT,    // Sending nothing, the BMS goes to sleep
  };
  SleepPhase sleep_phase = SLEEP_AWAKE;
  unsigned long sleep_phase_started_ms = 0;
  unsigned long sleep_low_current_since_ms = 0;
  unsigned long last_rx_ms = 0;
  bool bms_went_silent = false;
  static const unsigned long SLEEP_STOP_SETTLE_MS = 3000;
  static const unsigned long SLEEP_STOP_MAX_WAIT_MS = 30000;
  static const int16_t SLEEP_MAX_CURRENT_DA = 10;  // 1.0A
  static const unsigned long SLEEP_SHUTDOWN_MS = 900;
  static const unsigned long SLEEP_SILENT_MS = 30000;
  static const unsigned long BMS_SILENT_THRESHOLD_MS = 500;
  void begin_sleep(const char* reason);
  void handle_sleep(unsigned long currentMillis);
  void finish_sleep(const char* reason);

  // What state the emulated car is in
  enum CarMode : uint8_t { CAR_MODE_IDLE = 0, CAR_MODE_CHARGING = 1 };
  CarMode car_mode = CAR_MODE_IDLE;
  void update_car_state_frames();

  // 0x3D4 vehicle clock (bytes 3-5, minutes). Without it the BMS clock is
  // frozen. It continues from the time the BMS last saved (DID 0x9261).
  bool vehicle_time_valid = false;
  uint32_t vehicle_time_last_minute_ms = 0;  // 32 bits, wraps with millis()
  uint32_t vehicle_time_sent = 0;
  void update_vehicle_time();

  // Values broadcast by the battery
  uint8_t mode_3D7 = 0;
  uint8_t flags_43C = 0;
  uint8_t severity_127 = 0;             // 0x127 byte 3, 0 until received
  uint8_t severity_3D7 = 0;             // 0x3D7 byte 2, 0 until received
  uint16_t isolation_431 = 0xFFFC;      // 0x431 bytes 0-1, 0xFFFC = unavailable
  int16_t safety_mode_root_cause = -1;  // -1 until the DID has been read
  uint16_t charge_request_127_w = 0;

  // Frames sent in place of the car. Values match a real Spring log
  // (experiments/dacia/README.md).
  CAN_frame CMFA_1EA = {.FD = false, .ext_ID = false, .DLC = 1, .ID = 0x1EA, .data = {0x00}};
  CAN_frame CMFA_125 = {.FD = false,
                        .ext_ID = false,
                        .DLC = 7,
                        .ID = 0x125,
                        .data = {0x7D, 0x7D, 0x7D, 0x07, 0x82, 0x6A, 0x8A}};
  CAN_frame CMFA_134 = {.FD = false,
                        .ext_ID = false,
                        .DLC = 8,
                        .ID = 0x134,
                        .data = {0x90, 0x8A, 0x7E, 0x3E, 0xB2, 0x4C, 0x80, 0x00}};
  CAN_frame CMFA_135 = {.FD = false, .ext_ID = false, .DLC = 5, .ID = 0x135, .data = {0xD5, 0x85, 0x38, 0x80, 0x01}};
  CAN_frame CMFA_3D3 = {.FD = false,
                        .ext_ID = false,
                        .DLC = 8,
                        .ID = 0x3D3,
                        .data = {0x47, 0x30, 0x00, 0x02, 0x5D, 0x80, 0x5D, 0xE7}};
  CAN_frame CMFA_3D4 = {.FD = false,
                        .ext_ID = false,
                        .DLC = 8,
                        .ID = 0x3D4,
                        .data = {0x01, 0x2A, 0xD9, 0x00, 0x00, 0x00, 0x80, 0x04}};
  CAN_frame CMFA_3D5 = {.FD = false,
                        .ext_ID = false,
                        .DLC = 7,
                        .ID = 0x3D5,
                        .data = {0xFF, 0xFF, 0x1E, 0x00, 0x00, 0x00, 0x00}};
  CAN_frame CMFA_42B = {.FD = false,
                        .ext_ID = false,
                        .DLC = 7,
                        .ID = 0x42B,
                        .data = {0x40, 0x00, 0x0E, 0xB0, 0x00, 0x00, 0x00}};
  CAN_frame CMFA_442 = {.FD = false,
                        .ext_ID = false,
                        .DLC = 6,
                        .ID = 0x442,
                        .data = {0x60, 0x00, 0x29, 0x00, 0x40, 0x10}};
  CAN_frame CMFA_443 = {.FD = false, .ext_ID = false, .DLC = 3, .ID = 0x443, .data = {0x00, 0x35, 0x00}};
  CAN_frame CMFA_511 = {.FD = false,
                        .ext_ID = false,
                        .DLC = 7,
                        .ID = 0x511,
                        .data = {0x04, 0x3F, 0x1C, 0xCC, 0xC8, 0x1D, 0x34}};
  CAN_frame CMFA_59B = {.FD = false, .ext_ID = false, .DLC = 3, .ID = 0x59B, .data = {0x00, 0x02, 0x00}};
  CAN_frame CMFA_69F = {.FD = false, .ext_ID = false, .DLC = 4, .ID = 0x69F, .data = {0x16, 0x63, 0x22, 0x5F}};
  uint8_t counter_100ms = 0;

  bool end_of_charge = false;
  bool interlock_flag = false;
  uint16_t soc_z = 0;  // pptt
  uint16_t soc_u = 0;  // pptt
  // SOC of the lowest and highest cell, INT16_MIN until read
  int16_t cell_soc_min = INT16_MIN;  // pptt
  int16_t cell_soc_max = INT16_MIN;  // pptt
  uint16_t pack_voltage_uds_dV = 0;
  uint16_t max_regen_power = 0;      // 10W
  uint16_t max_discharge_power = 0;  // 10W
  int16_t average_temperature = 0;
  int16_t minimum_temperature = 0;
  int16_t maximum_temperature = 0;
  uint16_t maximum_charge_power = 0;  // 10W
  uint16_t SOH_available_power = 0;
  uint16_t SOH_generated_power = 0;
  uint32_t average_voltage_of_cells = 270000;
  uint16_t highest_cell_voltage_mv = 3700;
  uint16_t lowest_cell_voltage_mv = 3700;
  uint16_t lead_acid_voltage = 12000;  // mV
  uint8_t highest_cell_voltage_number = 0;
  uint8_t lowest_cell_voltage_number = 0;
  uint32_t cumulative_energy_when_discharging = 0;
  uint32_t cumulative_energy_when_charging = 0;
  uint32_t cumulative_energy_in_regen = 0;
  uint32_t pack_time_life = 0;       // Minutes
  uint32_t absolute_time_saved = 0;  // Minutes
  // Initial values, UINT32_MAX until the DID has been read at least once
  uint32_t initial_pack_time_life = UINT32_MAX;
  uint32_t initial_absolute_time_saved = UINT32_MAX;
  uint16_t soh_average = 10000;
  int32_t balance_capacity_total = 0;  // 1/1024 Ah
  int32_t balance_time_total = 0;      // 1/1024 h
  int32_t balance_capacity_sleep = 0;  // 1/1024 Ah
  int32_t balance_time_sleep = 0;      // 1/1024 h
  int32_t balance_capacity_wake = 0;   // 1/1024 Ah
  int32_t balance_time_wake = 0;       // 1/1024 h
  int32_t initial_balance_capacity_total = INT32_MIN;
  int32_t initial_balance_time_total = INT32_MIN;
  int32_t initial_balance_capacity_sleep = INT32_MIN;
  int32_t initial_balance_time_sleep = INT32_MIN;
  int32_t initial_balance_capacity_wake = INT32_MIN;
  int32_t initial_balance_time_wake = INT32_MIN;
  uint8_t bms_state = 0;
  uint8_t temporisation = 0xFF;  // 0xFF until the DID has been read at least once

  uint8_t counter_10ms = 0;
  uint8_t content_125[16] = {0x07, 0x0C, 0x01, 0x06, 0x0B, 0x00, 0x05, 0x0A,
                             0x0F, 0x04, 0x09, 0x0E, 0x03, 0x08, 0x0D, 0x02};
  uint8_t content_135[16] = {0x85, 0xD5, 0x25, 0x75, 0xC5, 0x15, 0x65, 0xB5,
                             0x05, 0x55, 0xA5, 0xF5, 0x45, 0x95, 0xE5, 0x35};
  unsigned long previousMillis100ms = 0;
  unsigned long previousMillis10ms = 0;
  unsigned long previousMillis1s = 0;

  static const int MAXSOC = 9000;  //90.00 Raw SOC displays this value when battery is at 100%
  static const int MINSOC = 500;   //5.00 Raw SOC displays this value when battery is at 0%

  uint8_t heartbeat = 0;   //Alternates between 0x55 and 0xAA every 5th frame
  uint8_t heartbeat2 = 0;  //Alternates between 0x55 and 0xAA every 5th frame
  uint32_t SOC_raw = 20000;
  uint16_t SOH = 99;
  int16_t current_raw = 2000;
  uint32_t instant_current_raw = 48000;
  uint32_t averaged_current_raw = 32640;
  uint16_t pack_voltage = 0;
  int16_t highest_cell_temperature = 0;
  int16_t lowest_cell_temperature = 0;
  uint32_t discharge_power_w = 0;
  uint32_t charge_power_w = 0;
};

#endif
