#ifndef RIVIAN_BATTERY_H
#define RIVIAN_BATTERY_H
#include "CanBattery.h"
#include "RIVIAN-HTML.h"

class RivianBattery : public CanBattery {
 public:
  virtual void setup(void);
  virtual void handle_incoming_can_frame(CAN_frame rx_frame);
  virtual void update_values();
  virtual void transmit_can(unsigned long currentMillis);
  static constexpr const char* Name = "Rivian R1T large 135kWh battery";
  // Moves to GO mode only while pack_may_close_contactors() holds and reports the 0x06E contactor state
  bool reports_contactor_state() { return true; }

  BatteryHtmlRenderer& get_status_renderer() { return renderer; }

 private:
  RivianHtmlRenderer renderer;
  uint8_t calculateCRC(CAN_frame rx_frame, uint8_t length, uint8_t initial_value);

  static const int MAX_PACK_VOLTAGE_DV = 4480;
  static const int MIN_PACK_VOLTAGE_DV = 2920;
  static const int MAX_CELL_DEVIATION_MV = 150;
  static const int MAX_CELL_VOLTAGE_MV = 4200;  //Battery is put into emergency stop if one cell goes over this value
  static const int MIN_CELL_VOLTAGE_MV = 3300;  //Battery is put into emergency stop if one cell goes below this value

  uint8_t BMS_state = 0;
  uint16_t pre_contactor_voltage = 3700;
  uint16_t main_contactor_voltage = 0;
  uint16_t voltage_reference = 0;
  uint16_t DCFC_contactor_voltage = 0;
  uint16_t battery_SOC_average = 5000;
  uint16_t battery_SOC_max = 0;
  uint16_t battery_SOC_min = 0;
  int32_t battery_current = 32000;
  uint16_t kWh_available_total = 135;
  uint16_t kWh_available_max = 135;
  int16_t battery_min_temperature = 0;
  int16_t battery_max_temperature = 0;
  uint16_t battery_discharge_limit_amp = 0;
  uint16_t battery_charge_limit_amp = 0;
  uint16_t cell_min_voltage_mV = 0;
  uint16_t cell_max_voltage_mV = 0;
  uint8_t error_flags_from_BMS = 0;
  uint8_t contactor_state = 0;
  uint8_t HVIL = 0;
  uint8_t HMI_part1 = 0;
  uint8_t HMI_part2 = 0;
  uint8_t isolation_fault_status = 0;
  uint8_t system_safe_state = 0;
  bool error_relay_open = false;
  bool IsolationMeasurementOngoing = false;
  bool battery_thermal_runaway = false;
  bool puncture_fault = false;
  bool liquid_fault = false;
  bool contactor_DCFC_welded = false;
  bool NACS_charger_detected = false;
  bool slewrate_potential_violation = false;
  bool minimum_power_potential_violation = false;
  bool operation_limit_violation_warning = false;
  static const uint8_t SLEEP = 0;
  static const uint8_t STANDBY = 1;
  static const uint8_t READY = 2;
  static const uint8_t GO = 3;
  unsigned long previousMillis10 = 0;  // will store last time a 10ms CAN Message was sent

  CAN_frame RIVIAN_150 = {.FD = false,
                          .ext_ID = false,
                          .DLC = 6,
                          .ID = 0x150,
                          .data = {0x03, 0x00, 0x01, 0x00, 0x01, 0x00}};
  CAN_frame RIVIAN_420 = {.FD = false,
                          .ext_ID = false,
                          .DLC = 8,
                          .ID = 0x420,
                          .data = {0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
  CAN_frame RIVIAN_41F = {.FD = false, .ext_ID = false, .DLC = 3, .ID = 0x41F, .data = {0x62, 0x10, 0x00}};
  CAN_frame RIVIAN_245 = {.FD = false,
                          .ext_ID = false,
                          .DLC = 6,
                          .ID = 0x245,
                          .data = {0x10, 0x00, 0x00, 0x00, 0x00, 0x00}};
  CAN_frame RIVIAN_200 = {.FD = false, .ext_ID = false, .DLC = 1, .ID = 0x200, .data = {0x08}};
  CAN_frame RIVIAN_207 = {.FD = false,
                          .ext_ID = false,
                          .DLC = 1,
                          .ID = 0x207,
                          .data = {0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00}};
};

#endif
