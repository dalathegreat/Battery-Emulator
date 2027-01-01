#ifndef FIAT_500E_BATTERY_H
#define FIAT_500E_BATTERY_H

#include "UdsCanBattery.h"

#ifndef SMALL_FLASH_DEVICE

class Fiat500eBattery : public UdsCanBattery {
 public:
  // Use this constructor for the second battery.
  Fiat500eBattery(DATALAYER_BATTERY_TYPE* datalayer_ptr, CAN_Interface targetCan) : UdsCanBattery(targetCan) {
    datalayer_battery = datalayer_ptr;
    dtc = &datalayer_battery->dtc;
  }

  // Use the default constructor to create the first or single battery.
  Fiat500eBattery() : UdsCanBattery() {
    datalayer_battery = &datalayer.battery;
    dtc = &datalayer_battery->dtc;
  }
  virtual void setup(void);
  virtual void handle_incoming_can_frame(CAN_frame rx_frame);
  virtual void update_values();
  virtual void transmit_can(unsigned long currentMillis);
  static constexpr const char* Name = "Fiat 500e 2020+ 200/400km";

  String get_uds_info_html() override;

  // Sets the A004 'Enable HV Battery Contactors' register (disabling service mode)
  void request_enable_contactors();

  // Clear DTCs and iso/crash flags
  void reset_DTC() override;

 protected:
  uint16_t handle_pid(uint16_t pid, uint32_t value, const uint8_t* data, uint16_t length) override;
  void on_uds_sequence_step(uint16_t state, uint8_t sid, const uint8_t* data, uint16_t len) override;
  void on_uds_sequence_timeout(uint16_t state) override;

 private:
  DATALAYER_BATTERY_TYPE* datalayer_battery;

  enum : uint16_t {
    STATE_ENABLE_SESSION = 1,  // 10 03
    STATE_ENABLE_WRITE,        // 2E A0 04 FF
    STATE_ENABLE_DEFAULT,      // 10 01, back to the default session

    // Custom clear flags/DTC sequence
    STATE_CLEAR_SESSION,       // 10 03, extended session (the routines need it)
    STATE_CLEAR_ROUTINE_0311,  // 31 01 0311 01
    STATE_CLEAR_ROUTINE_0312,  // 31 01 0312 01
    STATE_CLEAR_DTC,           // 14 FF FF FF
    STATE_CLEAR_DEFAULT,       // 10 01, back to the default session
  };

  static constexpr uint16_t CLEAR_DTC_TIMEOUT_TICKS = 25;

  void set_variant(uint8_t cells, uint32_t capacity_Wh);  // from DID A029
  void balancing_html(String& content);                   // per-cell SOC + balancing preconditions

  // Track whether we've already tried request_enable_contactors()
  bool enable_write_attempted = false;

  static uint8_t crc8_j1850(const uint8_t* data, uint8_t len);  // poly 0x1D, init 0xFF, xorout 0xFF
  void send_e2e_frame(CAN_frame& frame, uint8_t counter_byte, uint8_t crc_byte);

  // Two pack variants, told apart by the calibrated nominal capacity in DID A029:
  //   60.0 Ah  -> 108s1p (23.8 kWh)      120.0 Ah -> 96s2p (42 kWh)
  // Until we've identified the pack, use widest possible voltage limits.

  static constexpr int MAX_CELLS = 108;
  static constexpr int MAX_CELL_VOLTAGE_MV = 4250;  // BPCM cell limits (DID A026)
  static constexpr int MIN_CELL_VOLTAGE_MV = 2800;
  static constexpr int MAX_PACK_VOLTAGE_WIDE_DV = 4590;  // 108 x 4.25 V
  static constexpr int MIN_PACK_VOLTAGE_WIDE_DV = 2688;  // 96 x 2.80 V
  static constexpr int MAX_CELL_DEVIATION_MV = 150;
  // Prevent discharge below a certain voltage (avoids issues due to SoC drift)
  static constexpr uint16_t LOW_CELL_GUARD_MV = 3200;
  static constexpr uint16_t LOW_CELL_RELEASE_MV = 3300;
  static constexpr uint8_t LOW_CELL_GUARD_UPDATES = 10;  // 10 seconds

  static constexpr uint16_t DID_CONTACTOR_ENABLE = 0xA004;  // 0xFF = enabled, 0x00 = disabled (spare pack)
  static constexpr uint16_t DID_BALANCING = 0xA070;         // 29 bytes; [26] = number of cells with a balance request
  static constexpr uint16_t DID_NOMINAL_CAPACITY = 0xA029;  // [3..4] and [5..6] = calibrated nominal capacity,
                                                            // u16 0.1 Ah (600 = 108s1p, 1200 = 96s2p)
  static constexpr uint16_t DID_SOH = 0xA330;               // 27 x u16 0.1 %: SOH estimate history, oldest first,
                                                            // unused slots 0; the last non-zero entry is current
  static constexpr uint16_t DID_ISOLATION = 0xA016;         // 6 x u16 kOhm: [0..5] contactors closed, [6..11] open;
                                                            // each HV+ side, HV- side, total; 4194 = not measured
  static constexpr uint16_t ISOLATION_NOT_MEASURED = 4194;
  static constexpr uint16_t DID_CELLS_FIRST = 0xA100;  // A100..A108: 12 x u16 cell mV each (9 AFEs)
  static constexpr uint16_t DID_CELLS_LAST = 0xA108;
  static constexpr uint16_t DID_CELL_TEMPERATURE_SENSORS = 0xA200;
  static constexpr uint16_t DID_CELL_SOC_FIRST = 0xB004;  // B004..B00C: 12 x u8 per-cell SOC each, 100/255 %
  static constexpr uint16_t DID_CELL_SOC_LAST = 0xB00C;

  uint8_t contactor_enable = 0x01;  // DID A004, 0x01 = not read yet
  bool contactor_enable_read = false;

  uint8_t balancing_cells = 0;       // DID A070 [26]
  uint8_t cell_soc[MAX_CELLS] = {};  // DIDs B004..B00C, the BPCM's per-cell SOC that balancing works on
  uint16_t cell_soc_read = 0;        // bit n = DID B004 + n received
  // DID A016, kOhm. Index 0 = HV+ side, 1 = HV- side, 2 = total. Index [0] = contactors closed,
  // [1] = contactors open.
  uint16_t iso_kohm[2][3] = {};
  bool iso_valid[2] = {false, false};
  uint16_t iso_min_kohm[2] = {0xFFFF, 0xFFFF};  // lowest total seen in each state
  bool balancing_cells_read = false;
  uint16_t nominal_capacity_dAh = 0;  // DID A029, 0 = not read yet
  uint8_t timer_unknown_1 = 0;        // DID A029 byte 0, 0.2 hours/LSB, unknown purpose
  uint8_t timer_unknown_2 = 0;        // DID A029 byte 1, 0.2 hours/LSB, unknown purpose
  uint16_t unknown_A61F = 0;          //Same value as A61F (Value × 255/100)
  uint16_t unknown_A623 = 0;          //Same value as A623 (10000 / Value) × 255/100))
  uint16_t minimum_cell_capacity_SOH_estimate_A624 = 0;
  uint8_t number_of_cells = 0;  // 0 = pack not identified yet
  uint16_t soh_permille = 0;    // DID A330, last non-zero entry, 0.1 %
  bool soh_read = false;

  // Broadcast values
  int16_t bc_current_dA = 0;  // 0x150 bytes 1-2, converted to + = charge
  bool bc_current_read = false;
  uint16_t bc_pack_voltage_dV = 0;                                      // 0x150 bytes 3-4, 0 = not valid yet
  uint16_t bc_cell_avg_mV = 0, bc_cell_max_mV = 0, bc_cell_min_mV = 0;  // 0x220
  // 0x305: 3 x charge, 3 x discharge current limit (short-term .. continuous), 0.6 raw/A
  uint8_t bc_charge_limit_raw[3] = {}, bc_discharge_limit_raw[3] = {};
  bool bc_limits_read = false;
  uint16_t bc_soc_raw = 0;  // 0x306 bytes 6-7 & 0x0FFF, 4080 = 100 % (= DID A010 byte 0 x 16)
  bool bc_soc_read = false;
  int16_t bc_temp_min_C = 0, bc_temp_max_C = 0, bc_temp_avg_C = 0;  // 0x307 bytes 4/5/6
  bool bc_temps_valid = false;                                      // false until the first valid 0x307 (FF = invalid)

  uint8_t low_cell_count = 0;  // consecutive updates with the lowest cell below LOW_CELL_GUARD_MV
  bool low_cell_guard = false;
  uint8_t bc_balancing_status = 0;  // 0x2C4 byte 7: 0x01 = idle, 0x04 = balancing (only values seen)
  bool bc_balancing_status_read = false;
  uint8_t bc_contactor_state = 0;  // 0x150 byte 5 bits 1:0: 0 = open, 1 = precharging, 2 = closed
  bool bc_contactor_state_read = false;

  uint8_t e2e_counter = 0;
  unsigned long previousMillis20 = 0;

  CAN_frame F5_0B4 = {.FD = false, .ext_ID = false, .DLC = 7, .ID = 0x0B4, .data = {0x00, 0x04, 0x60, 0, 0, 0, 0}};
  CAN_frame F5_108 = {.FD = false, .ext_ID = false, .DLC = 8, .ID = 0x108, .data = {0, 0, 0, 0, 0, 0, 0, 0}};
  CAN_frame F5_1D8 = {.FD = false, .ext_ID = false, .DLC = 8, .ID = 0x1D8, .data = {0, 0, 0, 0, 0x00, 0, 0, 0}};
};

#endif  // SMALL_FLASH_DEVICE

#endif
