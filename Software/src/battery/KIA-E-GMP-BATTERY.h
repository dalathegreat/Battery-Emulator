#ifndef KIA_E_GMP_BATTERY_H
#define KIA_E_GMP_BATTERY_H
#include <atomic>
#include "UdsCanBattery.h"

extern bool user_selected_use_estimated_SOC;

class KiaEGmpBattery : public UdsCanBattery {
 public:
  bool mandatory_charge_taper() { return true; }
  // Use the default constructor to create the first or single battery.
  KiaEGmpBattery() : UdsCanBattery() {
    datalayer_battery = &datalayer.battery;
    dtc = &datalayer_battery->dtc;
  }

  virtual void setup(void);
  virtual void handle_incoming_can_frame(CAN_frame rx_frame);
  virtual void update_values();
  virtual void transmit_can(unsigned long currentMillis);
  bool supports_contactor_close() override { return true; }
  // Closes only while pack_may_close_contactors() holds and reports the 0x21A contactor status
  bool reports_contactor_state() override { return true; }
  void request_open_contactors() override;
  void request_close_contactors() override;
  bool supports_reset_BMS() override { return true; }
  void reset_BMS() override;
  void request_startup_sequence();
  static constexpr const char* Name = "Kia/Hyundai EGMP platform";

  String get_uds_info_html() override;
  const char* get_dtc_json_filename() override { return "kia_egmp_dtc.json"; }

 protected:
  // Called by the UDS superclass for each successful PID query response.
  uint16_t handle_pid(uint16_t pid, uint32_t value, const uint8_t* data, uint16_t length) override;

 private:
  DATALAYER_BATTERY_TYPE* datalayer_battery;

  uint16_t estimateSOC(uint16_t packVoltage, uint16_t cellCount, int16_t currentAmps);
  uint16_t selectSOC(uint16_t SOC_low, uint16_t SOC_high);
  uint16_t estimateSOCFromCell(uint16_t cellVoltage);
  uint8_t calculateCRC(CAN_frame rx_frame, uint8_t length, uint8_t initial_value);
  uint16_t calculate_transmit_checksum(const CAN_frame& frame);
  uint16_t transmit_checksum_xor(uint16_t can_id) const;
  static uint8_t find_transmit_counter_index(uint16_t can_id);
  CAN_frame build_startup_message(uint8_t message_index);
  bool has_transmit_counter(uint16_t can_id) const;
  void transmit_startup_message(uint8_t message_index);
  void apply_dc_link_voltage(CAN_frame& frame);
  void transmit_message(uint16_t can_id, uint32_t message_count);
  // void set_cell_voltages(uint8_t reading, uint8_t cellNumber);
  // void process_cell_voltage_group(const uint8_t* data, uint8_t baseCell);
  void set_voltage_minmax_limits();
  void set_cell_voltage_mv(uint16_t voltage_mV, uint8_t cellNumber);
  void handle_0x215_cell_voltages(const CAN_frame& rx_frame);
  bool contactor_close_traffic_allowed() const;
  void update_contactor_events();

  static const int MAX_PACK_VOLTAGE_DV = 8064;  //5000 = 500.0V
  static const int MIN_PACK_VOLTAGE_DV = 4320;
  static const int MAX_CELL_DEVIATION_MV = 150;
  static const int MAX_CELL_VOLTAGE_MV = 4220;  //Battery stops allowing charging above this voltage
  static const int MIN_CELL_VOLTAGE_MV = 2950;  //Battery stops allowingn discharge below this voltage
  static constexpr unsigned long CELL_VOLTAGE_STALE_MS = 5000;
  static constexpr uint8_t CONTACTOR_STATUS_OPEN = 0xFE;
  static constexpr uint8_t CONTACTOR_STATUS_PRECHARGE = 0x03;
  // Observed while the user-confirmed contactors were closed and discharging.
  // Treat as an active/closed state and keep the CAN support traffic running.
  static constexpr uint8_t CONTACTOR_STATUS_ACTIVE = 0x04;
  static constexpr uint8_t CONTACTOR_STATUS_CLOSED = 0x01;

  // Used for SoC compensation - Define internal resistance value in milliohms for the entire pack
  // How to calculate: voltage_drop_under_known_load [Volts] / load [Amps] = Resistance
  static const int PACK_INTERNAL_RESISTANCE_MOHM = 200;  // 200 milliohms for the whole pack

  uint32_t opTime = 0;
  uint32_t cumulativeChargeEnergy = 0;
  uint32_t cumulativeDischargeEnergy = 0;
  uint32_t cumulativeChargeEnergy2 = 0;
  uint32_t cumulativeDischargeEnergy2 = 0;
  uint16_t inverterVoltage = 0;
  uint16_t soc_calculated = 500;
  uint16_t SOC_BMS = 500;
  uint16_t SOC_Display = 500;
  uint16_t batterySOH = 1000;
  uint16_t CellVoltMax_mV = 3700;
  uint16_t CellVoltMin_mV = 3700;
  uint16_t batteryVoltage = 6700;
  int16_t leadAcidBatteryVoltage = 120;
  int16_t batteryAmps = 0;
  int16_t temperatureMax = 20;
  int16_t temperatureMin = 20;
  int16_t allowedDischargePower = 0;
  int16_t allowedChargePower = 0;
  uint8_t CellVmaxNo = 0;
  uint8_t CellVminNo = 0;
  uint8_t batteryManagementMode = 0;
  uint8_t BMS_ign = 0xff;
  uint8_t batteryRelay = 0;
  uint8_t contactorStatus21A = 0;
  bool contactorStatus21AValid = false;
  unsigned long contactorStatus21ALastRxMillis = 0;
  std::atomic<bool> manualContactorOpenRequested{false};
  std::atomic<bool> automaticResetAttempted{false};
  uint8_t waterleakageSensor = 164;
  bool startedUp = false;
  int8_t temperature_water_inlet = 20;
  int8_t heatertemp = 20;
  bool set_voltage_limits = false;
  bool cellVoltageFrameSeen = false;
  unsigned long cellVoltageRxMillis[MAX_AMOUNT_CELLS] = {};
  bool cellVoltageReceived[MAX_AMOUNT_CELLS] = {};

  // Define the data points for %SOC depending on cell voltage
  const uint8_t numPoints = 100;

  const uint16_t SOC[101] = {10000, 9900, 9800, 9700, 9600, 9500, 9400, 9300, 9200, 9100, 9000, 8900, 8800, 8700, 8600,
                             8500,  8400, 8300, 8200, 8100, 8000, 7900, 7800, 7700, 7600, 7500, 7400, 7300, 7200, 7100,
                             7000,  6900, 6800, 6700, 6600, 6500, 6400, 6300, 6200, 6100, 6000, 5900, 5800, 5700, 5600,
                             5500,  5400, 5300, 5200, 5100, 5000, 4900, 4800, 4700, 4600, 4500, 4400, 4300, 4200, 4100,
                             4000,  3900, 3800, 3700, 3600, 3500, 3400, 3300, 3200, 3100, 3000, 2900, 2800, 2700, 2600,
                             2500,  2400, 2300, 2200, 2100, 2000, 1900, 1800, 1700, 1600, 1500, 1400, 1300, 1200, 1100,
                             1000,  900,  800,  700,  600,  500,  400,  300,  200,  100,  0};

  const uint16_t voltage[101] = {
      4200, 4173, 4148, 4124, 4102, 4080, 4060, 4041, 4023, 4007, 3993, 3980, 3969, 3959, 3953, 3950, 3941,
      3932, 3924, 3915, 3907, 3898, 3890, 3881, 3872, 3864, 3855, 3847, 3838, 3830, 3821, 3812, 3804, 3795,
      3787, 3778, 3770, 3761, 3752, 3744, 3735, 3727, 3718, 3710, 3701, 3692, 3684, 3675, 3667, 3658, 3650,
      3641, 3632, 3624, 3615, 3607, 3598, 3590, 3581, 3572, 3564, 3555, 3547, 3538, 3530, 3521, 3512, 3504,
      3495, 3487, 3478, 3470, 3461, 3452, 3444, 3435, 3427, 3418, 3410, 3401, 3392, 3384, 3375, 3367, 3358,
      3350, 3338, 3325, 3313, 3299, 3285, 3271, 3255, 3239, 3221, 3202, 3180, 3156, 3127, 3090, 3000};
  /* These messages are needed for contactor closing */
  unsigned long lastTransmitMillis = 0;
  uint32_t transmit10msCount = 0;
  bool transmitScheduleStarted = false;
  unsigned long startupStartMillis = 0;
  uint8_t startupMessageIndex = 0;
  bool startupSequenceActive = false;
  bool startupSequenceComplete = false;
  bool startupSequenceRequested = false;
  // Keep the last observed counter for repeated startup/work IDs while tracking only the IDs that
  // actually carry a transmit counter. This preserves counter continuity without allocating a dense
  // 0x400 lookup table.
  static constexpr uint16_t transmit_counter_ids[] = {0x10A, 0x120, 0x19A, 0x2B5, 0x2C0, 0x2D5, 0x2E0, 0x2E5,
                                                      0x2EA, 0x308, 0x30A, 0x320, 0x33A, 0x350, 0x3B5};
  static constexpr uint8_t transmit_counter_id_count = sizeof(transmit_counter_ids) / sizeof(transmit_counter_ids[0]);
  static constexpr uint8_t invalid_transmit_counter_index = 0xFF;
  uint8_t last_transmit_counter[transmit_counter_id_count] = {};
  bool last_transmit_counter_valid[transmit_counter_id_count] = {};
  // Reduce the startup burst to a small trigger list. The repeated 0x10A/0x120/0x19A traffic is already
  // sent in the steady-state loop, so it does not need to be replayed as a large startup burst.
  static constexpr uint16_t startup_trigger_ids[] = {0x30A, 0x320, 0x2B5, 0x2E0, 0x2D5, 0x2EA, 0x306,
                                                     0x308, 0x33A, 0x350, 0x2E5, 0x3B5, 0x2C0};
  static constexpr uint8_t startup_trigger_count = sizeof(startup_trigger_ids) / sizeof(startup_trigger_ids[0]);
  static constexpr uint8_t startup_trigger_delays[startup_trigger_count] = {0,  15, 25, 35,  45,  55, 65,
                                                                            75, 85, 95, 110, 120, 130};
  static constexpr CAN_frame work_messages[] = {
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x10A, .data = {0x62, 0x36, 0x8c, 0x00, 0x00, 0x00, 0x00, 0x01,
                                                                     0xff, 0x01, 0x00, 0x00, 0x36, 0x39, 0x35, 0x35,
                                                                     0xc9, 0x02, 0x00, 0x00, 0x10, 0x00, 0x00, 0x35,
                                                                     0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x120, .data = {0xd4, 0x1b, 0x8c, 0x00, 0x00, 0x00, 0x00, 0x01,
                                                                     0xff, 0x01, 0x00, 0x00, 0x37, 0x35, 0x37, 0x37,
                                                                     0xc9, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x35,
                                                                     0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x19A, .data = {0x24, 0x9b, 0x7b, 0x55, 0x44, 0x64, 0xd8, 0x1b,
                                                                     0x40, 0x20, 0x00, 0x00, 0x00, 0x00, 0x11, 0x52,
                                                                     0x00, 0x12, 0x02, 0x64, 0x00, 0x00, 0x00, 0x08,
                                                                     0x13, 0x00, 0x00, 0x00, 0x00, 0x32, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x2B5, .data = {0xbd, 0xb2, 0x42, 0x00, 0x00, 0x00, 0x00, 0x80,
                                                                     0x59, 0x00, 0x2b, 0x00, 0x00, 0x04, 0x00, 0x00,
                                                                     0xfa, 0xd0, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x8f, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x2E0, .data = {0xc1, 0xf2, 0x42, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x7e, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x70, 0x01,
                                                                     0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x2D5, .data = {0x79, 0xfb, 0xa0, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x0b, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x34,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x2EA, .data = {0x6e, 0xbb, 0xa0, 0x0d, 0x04, 0x01, 0x00, 0x00,
                                                                     0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0xc7, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x306, .data = {0x00, 0x00, 0x00, 0xd2, 0x06, 0x92, 0x05, 0x34,
                                                                     0x07, 0x8e, 0x08, 0x73, 0x05, 0x80, 0x05, 0x83,
                                                                     0x05, 0x73, 0x05, 0x80, 0x05, 0xed, 0x01, 0xdd,
                                                                     0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x308, .data = {0xbe, 0x84, 0xa0, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff,
                                                                     0x75, 0x6c, 0x86, 0x0d, 0xfb, 0xdf, 0x03, 0x36,
                                                                     0xc3, 0x86, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x30A, .data = {0xb1, 0xe0, 0x26, 0x08, 0x54, 0x01, 0x04, 0x15,
                                                                     0x00, 0x1a, 0x76, 0x00, 0x25, 0x01, 0x10, 0x27,
                                                                     0x4f, 0x06, 0x18, 0x04, 0x33, 0x15, 0x34, 0x28,
                                                                     0x00, 0x00, 0x10, 0x06, 0x21, 0x00, 0x4b, 0x06}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x320, .data = {0xc6, 0xab, 0x26, 0x41, 0x00, 0x00, 0x01, 0x3c,
                                                                     0xac, 0x0d, 0x40, 0x20, 0x05, 0xc8, 0xa0, 0x03,
                                                                     0x40, 0x20, 0x2b, 0x04, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x33A, .data = {0x1a, 0x23, 0x26, 0x10, 0x27, 0x4f, 0x06, 0x00,
                                                                     0xf8, 0x1b, 0x19, 0x04, 0x30, 0x01, 0x00, 0x06,
                                                                     0x00, 0x00, 0x00, 0x2e, 0x2d, 0x81, 0x25, 0x20,
                                                                     0x00, 0x42, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x350, .data = {0x26, 0x82, 0x26, 0xf4, 0x01, 0x00, 0x00, 0x50,
                                                                     0x90, 0x15, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x2E5, .data = {0x69, 0x8a, 0x3f, 0x01, 0x00, 0x00, 0x00, 0x15,
                                                                     0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x3B5, .data = {0xa3, 0xc8, 0x9f, 0x00, 0x00, 0x00, 0x00, 0x36,
                                                                     0x37, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0xc7, 0x02, 0x00, 0x00, 0x00, 0x00, 0x6a, 0x09,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
      {.FD = true, .ext_ID = false, .DLC = 32, .ID = 0x2C0, .data = {0xcc, 0xcd, 0xa2, 0x21, 0x00, 0xa1, 0x00, 0x00,
                                                                     0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7d, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}}};
  static constexpr uint8_t work_message_count = sizeof(work_messages) / sizeof(work_messages[0]);

  static const int POLL_GROUP_1 = 0x0101;
  static const int POLL_GROUP_2 = 0x0102;  //Cellvoltages 1-32
  static const int POLL_GROUP_3 = 0x0103;  //Cellvoltages 33-64
  static const int POLL_GROUP_4 = 0x0104;  //Cellvoltages 65-96
  static const int POLL_GROUP_5 = 0x0105;
  static const int POLL_GROUP_6 = 0x0106;
  static const int POLL_GROUP_7 = 0x0107;
  static const int POLL_GROUP_8 = 0x0108;
  //static const int POLL_GROUP_9 = 0x0109; Does not exist
  static const int POLL_GROUP_A = 0x010A;  //Cellvoltages 97-128
  static const int POLL_GROUP_B = 0x010B;  //Cellvoltages 129-160
  static const int POLL_GROUP_C = 0x010C;  //Cellvoltages 161-192
  //static const int POLL_GROUP_D = 0x010D; Does not exist
};

#endif
