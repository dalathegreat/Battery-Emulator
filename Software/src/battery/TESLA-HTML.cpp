#include "TESLA-HTML.h"
#include <cstring>

static void appendFault(String& string, const char* name, bool faultActive) {
  if (!faultActive) {
    return;
  }
  string += "<h4>";
  string += name;
  string += ": ACTIVE</h4>";
}

// DETAIL PAGE RULE (get_status_html of both renderers): the rows are raw pack data, no post-processing: the value as
// received, N/A when it was not received yet or is SNA. What is calculated, held, or selected by firmware version or
// plausibility (SOH, capacity, filtered CAC and brick SOC) is only in the block "Calculated values" at the top of the
// page, clearly labelled, followed by the raw rows.
// TODO(tesla): in the future this page should show raw values only, the calculated block should move elsewhere.

// Calculated values: the nominal full pack energy as used for the SOH and the remaining capacity, held for 30 s (0 =
// unknown)
static float nominalFullPackKwh(const DATALAYER_INFO_TESLA& tesla) {
  return static_cast<float>(tesla.nominal_full_held_x10) * 0.1f;
}

// Detail page row of one raw SOC field in 0.1 %, N/A when it is 1023 (not available, also the value before the frame
// was received)
static String rawSocRow(const char* label, uint32_t raw_x10) {
  if (raw_x10 >= 1023) {
    return "<h4>" + String(label) + ": N/A</h4>";
  }
  return "<h4>" + String(label) + ": " + String(static_cast<float>(raw_x10) * 0.1f, 1) + "%</h4>";
}

// Calculated values: the brick SOC is only used when it is plausible: max <= 100 %, min <= max (the pack sends 1023 when not
// available)
static bool brickSocPlausible(const DATALAYER_INFO_TESLA& tesla) {
  return tesla.battery_soc_max > 0 && tesla.battery_soc_max <= 1000 && tesla.battery_soc_min <= tesla.battery_soc_max;
}

// Detail page row of one raw energy field, N/A when its frame was not received yet or the value is SNA (all ones, sna).
// A genuine 0 is shown as 0.
static String rawEnergyRow(const char* label, bool seen, uint16_t raw, uint16_t sna, float kwh_per_count,
                           int decimals) {
  if (!seen || raw >= sna) {
    return "<h4>" + String(label) + ": N/A</h4>";
  }
  return "<h4>" + String(label) + ": " + String(static_cast<float>(raw) * kwh_per_count, decimals) + " kWh</h4>";
}

// The SOH estimate (it is the SOH sent to the inverter)
// TODO(tesla): the main card shows the 99 % sent to the inverter (soh_available stays true) when the SOH is unknown,
// this row says unknown.
static String sohEstimateRow(const DATALAYER_INFO_TESLA& tesla, const DATALAYER_BATTERY_STATUS_TYPE& status) {
  if (!tesla.soh_estimate_known) {
    return "<h4>Calculated SOH: unknown (" + String((int)(status.soh_pptt / 100.0f + 0.5f)) +
           "% passed to inverter)</h4>";
  }
  return "<h4>Calculated SOH: " + String(status.soh_pptt * 0.01f, 1) + "% (" + String(nominalFullPackKwh(tesla), 1) +
         " kWh / " + String(tesla.battery_beginning_of_life * 0.1f, 1) + " kWh)</h4>";
}

// Brick IDs are only given by Model 3/Y packs
static String brick(uint8_t id) {
  return id > 0 ? " (brick " + String(id) + ")" : String();
}

// Detail page row of one raw CAC field in 0.1 Ah, N/A when its frame was not received yet or the value is SNA (all ones,
// sna). A genuine 0 is shown as 0. The brick ID is 1 based, 0 = none (S/X).
static String rawCacRow(const String& label, bool seen, uint16_t raw_x10, uint16_t sna, uint8_t brick_id) {
  if (!seen || raw_x10 >= sna) {
    return "<h4>" + label + ": N/A</h4>";
  }
  return "<h4>" + label + ": " + String(raw_x10 * 0.1f, 1) + " Ah" + brick(brick_id) + "</h4>";
}

// Capacity rows: the capacity when new (the value the pack reports, else N/A) and the current capacity (nominal full
// pack energy, held)
// TODO(tesla): S/X: the capacity when new is the configured capacity, read it from the pack if a frame with it is found
static String capacityRows(const DATALAYER_INFO_TESLA& tesla) {
  const float when_new_kwh = static_cast<float>(tesla.battery_beginning_of_life) * 0.1f;
  const float current_kwh = nominalFullPackKwh(tesla);
  return "<h4>Total capacity when new: " + (when_new_kwh > 0.0f ? String(when_new_kwh, 1) + " kWh" : String("N/A")) +
         "</h4><h4>Current total capacity: " + (current_kwh > 0.0f ? String(current_kwh, 1) + " kWh" : String("N/A")) +
         "</h4>";
}

// Brick CAC min/max and brick SOC rows. Legacy S/X has no brick IDs and no average SOC.
static String cellRows(const DATALAYER_INFO_TESLA& tesla) {
  String content;
  if (tesla.cac_valid) {
    content += "<h4>CAC: " + String(tesla.cac_min_x10 * 0.1f, 1) + " Ah" + brick(tesla.cac_min_brick_id) + " - " +
               String(tesla.cac_max_x10 * 0.1f, 1) + " Ah" + brick(tesla.cac_max_brick_id) + "</h4>";
    if (tesla.cac_max_x10 >= tesla.cac_min_x10 && tesla.cac_avg_x10 > 0) {
      // Percentage is relative to the average CAC, rounded to a whole percent
      uint16_t imbalance_x10 = tesla.cac_max_x10 - tesla.cac_min_x10;
      uint32_t percent = ((uint32_t)imbalance_x10 * 100 + tesla.cac_avg_x10 / 2) / tesla.cac_avg_x10;
      content += "<h4>CAC Imbalance: " + String(imbalance_x10 * 0.1f, 1) + " Ah (" + String(percent) + "%)</h4>";
    }
  }
  if (brickSocPlausible(tesla)) {
    content += "<h4>Brick SOC: " + String(tesla.battery_soc_min * 0.1f, 1) + "% - " +
               String(tesla.battery_soc_max * 0.1f, 1) + "%" +
               (tesla.battery_soc_ave > 0 && tesla.battery_soc_ave <= 1000
                    ? " (Ave " + String(tesla.battery_soc_ave * 0.1f, 1) + "%)"
                    : String()) +
               "</h4>";
    // Percentage points, max - min (min is never above max here)
    content +=
        "<h4>Brick SOC Imbalance: " + String((tesla.battery_soc_max - tesla.battery_soc_min) * 0.1f, 1) + "%</h4>";
  }
  return content;
}

// Temperature of the 0x332 mux 0 frame, N/A until it was received
static String temperatureRow(const DATALAYER_INFO_TESLA& tesla, const DATALAYER_BATTERY_STATUS_TYPE& status) {
  if (!tesla.temperature_seen) {
    return "<h4>Temperature min/max: N/A</h4>";
  }
  return "<h4>Temperature min/max: " + String(status.temperature_min_dC / 10.0f, 1) + " &deg;C / " +
         String(status.temperature_max_dC / 10.0f, 1) + " &deg;C</h4>";
}

// The block at the top of the detail page (the end marker is the header of the raw rows)
static String calculatedValuesBlock(const DATALAYER_INFO_TESLA& tesla, const DATALAYER_BATTERY_STATUS_TYPE& status) {
  return "<h3>Calculated values</h3>" + sohEstimateRow(tesla, status) + capacityRows(tesla) + cellRows(tesla) +
         temperatureRow(tesla, status) + "<h3>Raw values</h3>";
}

// A raw CAN index can be wider than the table (unused codes, all-ones). That used to read off the end.
template <size_t N>
static const char* txt(const char* (&table)[N], unsigned index) {
  return index < N ? table[index] : "UNKNOWN";
}

const char* getContactorText(int index) {
  static const char* table[] = {"UNKNOWN(0)",  "OPEN",        "CLOSING",    "BLOCKED", "OPENING",
                                "CLOSED",      "UNKNOWN(6)",  "WELDED",     "POS_CL",  "NEG_CL",
                                "UNKNOWN(10)", "UNKNOWN(11)", "UNKNOWN(12)"};
  return index < 0 ? "UNKNOWN" : txt(table, static_cast<unsigned>(index));
}

const char* getContactorState(int index) {
  static const char* table[] = {"SNA",        "OPEN",   "PRECHARGE",  "BLOCKED",    "PULLED_IN",   "OPENING",
                                "ECONOMIZED", "WELDED", "UNKNOWN(8)", "UNKNOWN(9)", "UNKNOWN(10)", "UNKNOWN(11)"};
  return index < 0 ? "UNKNOWN" : txt(table, static_cast<unsigned>(index));
}

String TeslaHtmlRenderer::get_status_html() {
  const DATALAYER_INFO_TESLA& tesla = *tesla_info;
  String content = calculatedValuesBlock(tesla, core_data->status);

  float battTempPct = static_cast<float>(tesla.battery_battTempPct) * 0.4f;
  float dcdcLvBusVolt = static_cast<float>(tesla.battery_dcdcLvBusVolt) * 0.01f;
  float dcdcHvBusVolt = static_cast<float>(tesla.battery_dcdcHvBusVolt) * 0.1f;
  float dcdcLvOutputCurrent = static_cast<float>(tesla.battery_dcdcLvOutputCurrent) * 0.1f;
  float nominal_full_pack_energy = static_cast<float>(tesla.battery_nominal_full_pack_energy) * 0.1f;
  float nominal_full_pack_energy_m0 = static_cast<float>(tesla.battery_nominal_full_pack_energy_m0) * 0.02f;
  float ideal_energy_remaining = static_cast<float>(tesla.battery_ideal_energy_remaining) * 0.1f;
  float ideal_energy_remaining_m0 = static_cast<float>(tesla.battery_ideal_energy_remaining_m0) * 0.02f;
  float energy_to_charge_complete = static_cast<float>(tesla.battery_energy_to_charge_complete) * 0.1f;
  float energy_to_charge_complete_m1 = static_cast<float>(tesla.battery_energy_to_charge_complete_m1) * 0.02f;
  float energy_buffer = static_cast<float>(tesla.battery_energy_buffer) * 0.1f;
  float energy_buffer_m1 = static_cast<float>(tesla.battery_energy_buffer_m1) * 0.01f;
  float expected_energy_remaining_m1 = static_cast<float>(tesla.battery_expected_energy_remaining_m1) * 0.02f;
  float total_discharge = static_cast<float>(core_data->status.total_discharged_battery_Wh) * 0.001f;
  float total_charge = static_cast<float>(core_data->status.total_charged_battery_Wh) * 0.001f;
  float packMass = static_cast<float>(tesla.battery_packMass);
  float platformMaxBusVoltage = static_cast<float>(tesla.battery_platformMaxBusVoltage);
  float bms_min_voltage = static_cast<float>(tesla.BMS_min_voltage) * 0.01f * 2;
  float bms_max_voltage = static_cast<float>(tesla.BMS_max_voltage) * 0.01f * 2;
  float max_charge_current = static_cast<float>(tesla.battery_max_charge_current);
  float max_discharge_current = static_cast<float>(tesla.battery_max_discharge_current);
  float BrickVoltageMax = static_cast<float>(tesla.battery_BrickVoltageMax) * 0.002f;
  float BrickVoltageMin = static_cast<float>(tesla.battery_BrickVoltageMin) * 0.002f;
  //float BrickModelTMax = static_cast<float>(tesla.battery_BrickModelTMax) * 0.5 - 40;
  //float BrickModelTMin = static_cast<float>(tesla.battery_BrickModelTMin) * 0.5 - 40;
  float isolationResistance = static_cast<float>(tesla.BMS_isolationResistance) * 10;
  float PCS_dcdcMaxOutputCurrentAllowed = static_cast<float>(tesla.PCS_dcdcMaxOutputCurrentAllowed) * 0.1f;
  float PCS_dcdcTemp = static_cast<float>(tesla.PCS_dcdcTemp) * 0.1f + 40.0f;
  float PCS_ambientTemp = static_cast<float>(tesla.PCS_ambientTemp) * 0.1f + 40.0f;
  float PCS_chgPhATemp = static_cast<float>(tesla.PCS_chgPhATemp) * 0.1f + 40.0f;
  float PCS_chgPhBTemp = static_cast<float>(tesla.PCS_chgPhBTemp) * 0.1f + 40.0f;
  float PCS_chgPhCTemp = static_cast<float>(tesla.PCS_chgPhCTemp) * 0.1f + 40.0f;
  float BMS_maxRegenPower = static_cast<float>(tesla.BMS_maxRegenPower) * 0.01f;
  float BMS_maxDischargePower = static_cast<float>(tesla.BMS_maxDischargePower) * 0.013f;
  //float BMS_maxStationaryHeatPower = static_cast<float>(tesla.BMS_maxStationaryHeatPower) * 0.01f;
  //float BMS_hvacPowerBudget = static_cast<float>(tesla.BMS_hvacPowerBudget) * 0.02;
  float BMS_powerDissipation = static_cast<float>(tesla.BMS_powerDissipation) * 0.02f;
  float BMS_flowRequest = static_cast<float>(tesla.BMS_flowRequest) * 0.3f;
  float BMS_inletActiveCoolTargetT = static_cast<float>(tesla.BMS_inletActiveCoolTargetT) * 0.25f - 25;
  float BMS_inletPassiveTargetT = static_cast<float>(tesla.BMS_inletPassiveTargetT) * 0.25f - 25;
  float BMS_inletActiveHeatTargetT = static_cast<float>(tesla.BMS_inletActiveHeatTargetT) * 0.25f - 25;
  float BMS_packTMin = static_cast<float>(tesla.BMS_packTMin) * 0.25f - 25;
  float BMS_packTMax = static_cast<float>(tesla.BMS_packTMax) * 0.25f - 25;
  float PCS_dcdcMaxLvOutputCurrent = static_cast<float>(tesla.PCS_dcdcMaxLvOutputCurrent) * 0.1f;
  float PCS_dcdcCurrentLimit = static_cast<float>(tesla.PCS_dcdcCurrentLimit) * 0.1f;
  float PCS_dcdcLvOutputCurrentTempLimit = static_cast<float>(tesla.PCS_dcdcLvOutputCurrentTempLimit) * 0.1f;
  float PCS_dcdcUnifiedCommand = static_cast<float>(tesla.PCS_dcdcUnifiedCommand) * 0.001f;
  float PCS_dcdcCLAControllerOutput = static_cast<float>(tesla.PCS_dcdcCLAControllerOutput * 0.001f);
  float PCS_dcdcTankVoltage = static_cast<float>(tesla.PCS_dcdcTankVoltage);
  float PCS_dcdcTankVoltageTarget = static_cast<float>(tesla.PCS_dcdcTankVoltageTarget);
  float PCS_dcdcClaCurrentFreq = static_cast<float>(tesla.PCS_dcdcClaCurrentFreq) * 0.0976563f;
  float PCS_dcdcTCommMeasured = static_cast<float>(tesla.PCS_dcdcTCommMeasured) * 0.00195313f;
  float PCS_dcdcShortTimeUs = static_cast<float>(tesla.PCS_dcdcShortTimeUs) * 0.000488281f;
  float PCS_dcdcHalfPeriodUs = static_cast<float>(tesla.PCS_dcdcHalfPeriodUs) * 0.000488281f;
  float PCS_dcdcIntervalMaxFrequency = static_cast<float>(tesla.PCS_dcdcIntervalMaxFrequency);
  float PCS_dcdcIntervalMaxHvBusVolt = static_cast<float>(tesla.PCS_dcdcIntervalMaxHvBusVolt) * 0.1f;
  float PCS_dcdcIntervalMaxLvBusVolt = static_cast<float>(tesla.PCS_dcdcIntervalMaxLvBusVolt) * 0.1f;
  float PCS_dcdcIntervalMaxLvOutputCurr = static_cast<float>(tesla.PCS_dcdcIntervalMaxLvOutputCurr);
  float PCS_dcdcIntervalMinFrequency = static_cast<float>(tesla.PCS_dcdcIntervalMinFrequency);
  float PCS_dcdcIntervalMinHvBusVolt = static_cast<float>(tesla.PCS_dcdcIntervalMinHvBusVolt) * 0.1f;
  float PCS_dcdcIntervalMinLvBusVolt = static_cast<float>(tesla.PCS_dcdcIntervalMinLvBusVolt) * 0.1f;
  float PCS_dcdcIntervalMinLvOutputCurr = static_cast<float>(tesla.PCS_dcdcIntervalMinLvOutputCurr);
  float PCS_dcdc12vSupportLifetimekWh = static_cast<float>(tesla.PCS_dcdc12vSupportLifetimekWh) * 0.01f;
  float HVP_hvp1v5Ref = static_cast<float>(tesla.HVP_hvp1v5Ref) * 0.1f;
  float HVP_shuntCurrentDebug = static_cast<float>(tesla.HVP_shuntCurrentDebug) * 0.1f;
  float HVP_dcLinkVoltage = static_cast<float>(tesla.HVP_dcLinkVoltage) * 0.1f;
  float HVP_packVoltage = static_cast<float>(tesla.HVP_packVoltage) * 0.1f;
  //float HVP_fcLinkVoltage = static_cast<float>(tesla.HVP_fcLinkVoltage) * 0.1f;
  float HVP_packContVoltage = static_cast<float>(tesla.HVP_packContVoltage) * 0.1f;
  //float HVP_packNegativeV = static_cast<float>(tesla.HVP_packNegativeV) * 0.1f;
  //float HVP_packPositiveV = static_cast<float>(tesla.HVP_packPositiveV) * 0.1f;
  float HVP_pyroAnalog = static_cast<float>(tesla.HVP_pyroAnalog) * 0.1f;
  //float HVP_dcLinkNegativeV = static_cast<float>(tesla.HVP_dcLinkNegativeV) * 0.1f;
  //float HVP_dcLinkPositiveV = static_cast<float>(tesla.HVP_dcLinkPositiveV) * 0.1f;
  //float HVP_fcLinkNegativeV = static_cast<float>(tesla.HVP_fcLinkNegativeV) * 0.1f;
  //float HVP_fcContCoilCurrent = static_cast<float>(tesla.HVP_fcContCoilCurrent) * 0.1f;
  //float HVP_fcContVoltage = static_cast<float>(tesla.HVP_fcContVoltage) * 0.1f;
  float HVP_hvilInVoltage = static_cast<float>(tesla.HVP_hvilInVoltage) * 0.1f;
  float HVP_hvilOutVoltage = static_cast<float>(tesla.HVP_hvilOutVoltage) * 0.1f;
  //float HVP_fcLinkPositiveV = static_cast<float>(tesla.HVP_fcLinkPositiveV) * 0.1f;
  float HVP_packContCoilCurrent = static_cast<float>(tesla.HVP_packContCoilCurrent) * 0.1f;
  float HVP_battery12V = static_cast<float>(tesla.HVP_battery12V) * 0.1f;
  //float HVP_shuntRefVoltageDbg = static_cast<float>(tesla.HVP_shuntRefVoltageDbg) * 0.001f;
  //float HVP_shuntAuxCurrentDbg = static_cast<float>(tesla.HVP_shuntAuxCurrentDbg) * 0.1f;
  //float HVP_shuntBarTempDbg = static_cast<float>(tesla.HVP_shuntBarTempDbg) * 0.01f;
  //float HVP_shuntAsicTempDbg = static_cast<float>(tesla.HVP_shuntAsicTempDbg) * 0.01f;

  static const char* hvilStatusState[] = {"UNKNOWN or CONTACTORS OPEN",
                                          "STATUS_OK",
                                          "CURRENT_SOURCE_FAULT",
                                          "INTERNAL_OPEN_FAULT",
                                          "VEHICLE_OPEN_FAULT",
                                          "PENTHOUSE_LID_OPEN_FAULT",
                                          "UNKNOWN_LOCATION_OPEN_FAULT",
                                          "VEHICLE_NODE_FAULT",
                                          "NO_12V_SUPPLY",
                                          "VEHICLE_OR_PENTHOUSE_LID_OPENFAULT",
                                          "UNKNOWN(10)",
                                          "UNKNOWN(11)",
                                          "UNKNOWN(12)",
                                          "UNKNOWN(13)",
                                          "UNKNOWN(14)",
                                          "UNKNOWN(15)"};
  static const char* BMS_state[] = {"STANDBY",     "DRIVE", "SUPPORT", "CHARGE", "FEIM",
                                    "CLEAR_FAULT", "FAULT", "WELD",    "TEST",   "SNA"};
  static const char* BMS_contactorState[] = {"SNA", "OPEN", "OPENING", "CLOSING", "CLOSED", "WELDED", "BLOCKED"};
  static const char* BMS_hvState[] = {"DOWN",          "COMING_UP",        "GOING_DOWN", "UP_FOR_DRIVE",
                                      "UP_FOR_CHARGE", "UP_FOR_DC_CHARGE", "UP"};
  static const char* BMS_uiChargeStatus[] = {"DISCONNECTED", "NO_POWER",        "ABOUT_TO_CHARGE",
                                             "CHARGING",     "CHARGE_COMPLETE", "CHARGE_STOPPED"};
  static const char* PCS_dcdcStatus[] = {"IDLE", "ACTIVE", "FAULTED"};
  static const char* BMS_nmKeepAwakeReason[] = {"NONE",       "CONTACTORS_CLOSED", "CRITICAL_ALERT", "FC_CTR_CLEANING",
                                                "HVP_ACTIVE", "BMS_ACTIVE",        "CP_ACTIVE",      "PRECONDITIONING",
                                                "OTA"};
  static const char* BMS_nmWakeUpReason[] = {"NONE",           "CAN_VEH",        "CAN_HVS",
                                             "WANT_TO_CHARGE", "CRITICAL_ALERT", "WANT_TO_WARM"};
  static const char* BMS_chargeCurrentLimitMode[] = {"NONE",
                                                     "EVSE",
                                                     "PCS",
                                                     "CP",
                                                     "BRICK_TEMP_OPTIMAL_CELL_PROFILE",
                                                     "BRICK_TEMP_TOO_HOT",
                                                     "BRICK_TEMP_TOO_COLD",
                                                     "BRICK_VOLTAGE_REG",
                                                     "LEAKY_BUCKET",
                                                     "TETHERING",
                                                     "CONFIG",
                                                     "HV_CHAIN",
                                                     "HVAC_COOLING",
                                                     "RAMP_UP_PHASE",
                                                     "EVSE_IMPLICIT",
                                                     "PCS_IMPLICIT",
                                                     "CAC_IMBALANCE",
                                                     "MISSING_CELL",
                                                     "LIMP_MODE",
                                                     "NEAR_HWOT_LIMIT",
                                                     "RIPPLE_HEAT_ACTIVE"};
  static const char* BMS_userChargeCurrentLimitMode[] = {"NONE", "EVSE", "BATT_TEMP_LOW", "HIGH_SOC",
                                                         "EVSE_RELOCATION_RECOMMENDED"};  // 5: older firmware only
  static const char* PCS_dcdcMainState[] = {"STANDBY",          "12V_SUPPORT_ACTIVE", "PRECHARGE_STARTUP",
                                            "PRECHARGE_ACTIVE", "DIS_HVBUS_ACTIVE",   "SHUTDOWN",
                                            "FAULTED"};
  static const char* PCS_dcdcSubState[] = {"PWR_UP_INIT",
                                           "STANDBY",
                                           "12V_SUPPORT_ACTIVE",
                                           "DIS_HVBUS",
                                           "PCHG_FAST_DIS_HVBUS",
                                           "PCHG_SLOW_DIS_HVBUS",
                                           "PCHG_DWELL_CHARGE",
                                           "PCHG_DWELL_WAIT",
                                           "PCHG_DI_RECOVERY_WAIT",
                                           "PCHG_ACTIVE",
                                           "PCHG_FLT_FAST_DIS_HVBUS",
                                           "SHUTDOWN",
                                           "12V_SUPPORT_FAULTED",
                                           "DIS_HVBUS_FAULTED",
                                           "PCHG_FAULTED",
                                           "CLEAR_FAULTS",
                                           "FAULTED",
                                           "NUM"};
  static const char* BMS_powerLimitState[] = {"NOT_CALCULATED_FOR_DRIVE", "CALCULATED_FOR_DRIVE"};
  //static const char* HVP_status[] = {"INVALID", "NOT_AVAILABLE", "STALE", "VALID"};
  static const char* HVP_contactor[] = {"NOT_ACTIVE", "ACTIVE", "COMPLETED"};
  static const char* falseTrue[] = {"False", "True"};
  static const char* noYes[] = {"No", "Yes"};

  //Main battery info
  char readableBatterySerialNumber[15];  // One extra space for null terminator
  memcpy(readableBatterySerialNumber, tesla.battery_serialNumber, sizeof(tesla.battery_serialNumber));
  readableBatterySerialNumber[14] = '\0';  // Null terminate the string
  content += "<h4>Battery Serial Number: " + String(readableBatterySerialNumber) + "</h4>";
  char readableBatteryPartNumber[13];  // One extra space for null terminator
  memcpy(readableBatteryPartNumber, tesla.battery_partNumber, sizeof(tesla.battery_partNumber));
  readableBatteryPartNumber[12] = '\0';  // Null terminate the string
  content += "<h4>Battery Part Number: " + String(readableBatteryPartNumber) + "</h4>";
  //0x3C4 PCS_info
  char readablePCSPartNumber[13];  // One extra space for null terminator
  memcpy(readablePCSPartNumber, tesla.PCS_partNumber, sizeof(tesla.PCS_partNumber));
  readablePCSPartNumber[12] = '\0';  // Null terminate the string
  content += "<h4>PCS Part Number: " + String(readablePCSPartNumber) + "</h4>";
  content += "<h4>Battery Manufacture Date: " + String(tesla.battery_manufactureDate) + "</h4>";
  content += "<h4>Battery Pack Mass: " + String(packMass) + " KG</h4>";
  //0x3D2 978 BMS_kwhCounter
  content += "<h4>Battery Total Discharge: " + String(total_discharge) + " kWh</h4>";
  content += "<h4>Battery Total Charge: " + String(total_charge) + " kWh</h4>";
  //0x20A 522 HVP_contactorState + HVIL
  //content += "<h4>HVIL Fault: " + String(noYes[tesla.BMS_hvilFault]) + "</h4>";
  content += "<h4>HVIL Status: " + String(txt(hvilStatusState, tesla.hvil_status)) + "</h4>";
  content += "<h4>HVP Contactor State: " + String(getContactorText(tesla.packContactorSetState)) + "</h4>";
  content += "<h4>BMS Contactor State: " + String(txt(BMS_contactorState, tesla.BMS_contactorState)) + "</h4>";
  content += "<h4>Negative Contactor: " + String(getContactorState(tesla.packContNegativeState)) + "</h4>";
  content += "<h4>Positive Contactor: " + String(getContactorState(tesla.packContPositiveState)) + "</h4>";
  if (tesla.packContactorSetState == 5) {  //Closed
    content += "<h4>Closing blocked: " + String(txt(noYes, tesla.packCtrsClosingBlocked)) + " (already CLOSED)</h4>";
  } else {
    content += "<h4>Closing blocked: " + String(txt(noYes, tesla.packCtrsClosingBlocked)) + "</h4>";
  }
  content += "<h4>Pyrotest in progress: " + String(txt(noYes, tesla.pyroTestInProgress)) + "</h4>";
  content +=
      "<h4>Contactors Open Now Requested: " + String(txt(noYes, tesla.battery_packCtrsOpenNowRequested)) + "</h4>";
  content += "<h4>Contactors Open Requested: " + String(txt(noYes, tesla.battery_packCtrsOpenRequested)) + "</h4>";
  content +=
      "<h4>Contactors Request Status: " + String(txt(HVP_contactor, tesla.battery_packCtrsRequestStatus)) + "</h4>";
  content +=
      "<h4>Contactors Reset Request Required: " + String(txt(noYes, tesla.battery_packCtrsResetRequestRequired)) +
      "</h4>";
  content += "<h4>DC Link Allowed to Energize: " + String(txt(noYes, tesla.battery_dcLinkAllowedToEnergize)) + "</h4>";
  // TODO(tesla): the rows of this page that are not marked as raw (from master) are not yet checked for N/A / SNA values
  // Comment what data you would like to display, order can be changed.
  //0x352 850 BMS_energyStatus
  if (tesla.BMS352_mux == false) {
    content += "<h3>BMS 0x352 w/o mux</h3>";  //if using older BMS <2021 and comment 0x352 without MUX
    content += "<h4>Nominal Full Pack Energy: " + String(nominal_full_pack_energy) + " kWh</h4>";
    content += "<h4>Ideal Energy Remaining: " + String(ideal_energy_remaining) + " kWh</h4>";
    content += "<h4>Energy to Charge Complete: " + String(energy_to_charge_complete) + " kWh</h4>";
    content += "<h4>Energy Buffer: " + String(energy_buffer) + " kWh</h4>";
    content += "<h4>Full Charge Complete: " + String(txt(noYes, tesla.battery_full_charge_complete)) + "</h4>";  //bool
  }
  //0x352 850 BMS_energyStatus
  if (tesla.BMS352_mux == true) {
    content += "<h3>BMS 0x352 w/ mux</h3>";  //if using newer BMS >2021 and comment 0x352 with MUX
    content += "<h4>Nominal Full Pack Energy: " + String(nominal_full_pack_energy_m0) + " kWh</h4>";
    content += "<h4>Ideal Energy Remaining: " + String(ideal_energy_remaining_m0) + " kWh</h4>";
    content += "<h4>Energy to Charge Complete: " + String(energy_to_charge_complete_m1) + " kWh</h4>";
    content += "<h4>Energy Buffer: " + String(energy_buffer_m1) + " kWh</h4>";
    content += "<h4>Expected Energy Remaining: " + String(expected_energy_remaining_m1) + " kWh</h4>";
    content += "<h4>Fully Charged: " + String(txt(noYes, tesla.battery_fully_charged)) + "</h4>";
  }
  // Nominal energy remaining, the pack's own value (what the UI SOC is based on). Both 0x352 variants are always
  // listed, the one the pack does not send stays N/A: 11 bit, 0.1 kWh without mux, 16 bit, 0.02 kWh with mux 0
  content += rawEnergyRow("Nominal Energy Remaining (0x352 no mux)", tesla.nominal_remaining_seen,
                          tesla.battery_nominal_energy_remaining, 0x7FF, 0.1f, 1);
  content += rawEnergyRow("Nominal Energy Remaining (0x352 mux 0)", tesla.nominal_remaining_m0_seen,
                          tesla.battery_nominal_energy_remaining_m0, 0xFFFF, 0.02f, 2);
  // Capacity when new as received, the calculated block shows the one of the firmware that sends a plausible value
  content +=
      rawEnergyRow("Total Capacity When New (0x392 mux 1)", tesla.bol_0x392_seen, tesla.bol_0x392_x10, 1023, 0.1f, 1);
  content += rawEnergyRow("Total Capacity When New (0x292)", tesla.bol_0x292_seen, tesla.bol_0x292_x10, 1023, 0.1f, 1);
  //0x212 530 BMS_status
  content += "<h4>Isolation Resistance: " + String(isolationResistance) + " kOhms</h4>";
  content += "<h4>BMS State: " + String(txt(BMS_state, tesla.BMS_state)) + "</h4>";
  content += "<h4>BMS HV State: " + String(txt(BMS_hvState, tesla.BMS_hvState)) + "</h4>";
  content += "<h4>BMS UI Charge Status: " + String(txt(BMS_uiChargeStatus, tesla.BMS_uiChargeStatus)) + "</h4>";
  //0x2F2 754 BMS_vehNm. BMS_ACTIVE with the contactors open means the BMS is still working (e.g. balancing)
  if (tesla.BMS_vehNm_seen) {
    content +=
        "<h4>BMS Keep Awake Reason: " + String(txt(BMS_nmKeepAwakeReason, tesla.BMS_nmKeepAwakeReason)) + "</h4>";
    content += "<h4>BMS Wake Up Reason: " + String(txt(BMS_nmWakeUpReason, tesla.BMS_nmWakeUpReason)) + "</h4>";
    content += "<h4>BMS Going To Sleep: " + String(txt(noYes, tesla.BMS_nmGoingToSleep)) + "</h4>";
    content += "<h4>BMS HVS Bus Asleep: " + String(txt(noYes, tesla.BMS_hvsBusAsleep)) + "</h4>";
  } else {
    content += "<h4>BMS Keep Awake Reason: Not received (0x2F2)</h4>";
  }
  //0x472 1138 BMS_chargeInfo: what the BMS asks for while charging
  if (tesla.BMS_chargeInfo_format == 1) {
    content +=
        "<h4>BMS Charge Limit Reason: " + String(txt(BMS_chargeCurrentLimitMode, tesla.BMS_chargeCurrentLimitMode)) +
        "</h4>";
    content += "<h4>BMS User Charge Limit Reason: " +
               String(txt(BMS_userChargeCurrentLimitMode, tesla.BMS_userChargeCurrentLimitMode)) + "</h4>";
    content +=
        "<h4>BMS Voltage Regulator Current Target: " + String(tesla.BMS_voltageRegCurrentTarget * 0.5f, 1) + " A</h4>";
    content +=
        "<h4>BMS Charge DC Current Limit: " + String(tesla.BMS_vehicleChargeDcCurrentLimit * 0.5f, 1) + " A</h4>";
  } else if (tesla.BMS_chargeInfo_format == 2) {
    content += "<h4>BMS Charge Info: Older firmware format (0x472 not 8 bytes), not decoded</h4>";
  } else {
    content += "<h4>BMS Charge Info: Not received (0x472)</h4>";
  }
  content += "<h4>BMS_buildConfigId: " + String(tesla.BMS_info_buildConfigId) + "</h4>";
  content += "<h4>BMS_hardwareId: " + String(tesla.BMS_info_hardwareId) + "</h4>";
  content += "<h4>BMS_componentId: " + String(tesla.BMS_info_componentId) + "</h4>";
  appendFault(content, "BMS PCS PWM Enabled", tesla.BMS_pcsPwmEnabled);
  //0x292 658 BMS_socStates
  content += rawSocRow("Battery SOC UI", tesla.battery_soc_ui);  // live value, the SOC of the inverter is the held one
  content += rawSocRow("Brick SOC Ave (0x292)", tesla.battery_soc_ave);
  content += rawSocRow("Brick SOC Max (0x292)", tesla.battery_soc_max);
  content += rawSocRow("Brick SOC Min (0x292)", tesla.battery_soc_min);
  content += "<h4>Battery Temp Percent: " + String(battTempPct) + " </h4>";
  //0x2B4 PCS_dcdcRailStatus
  content += "<h4>PCS Lv Output: " + String(dcdcLvOutputCurrent) + " A</h4>";
  content += "<h4>PCS Lv Bus: " + String(dcdcLvBusVolt) + " V</h4>";
  content += "<h4>PCS Hv Bus: " + String(dcdcHvBusVolt) + " V</h4>";
  //0x392 BMS_packConfig
  //content += "<h4>packConfigMultiplexer: " + String(tesla.battery_packConfigMultiplexer) + "</h4>"; // Not giving useable data
  //content += "<h4>moduleType: " + String(tesla.battery_moduleType) + "</h4>";  // Not giving useable data
  //content += "<h4>reserveConfig: " + String(tesla.battery_reservedConfig) + "</h4>";  // Not giving useable data
  //content += "<h4>Battery Pack Mass: " + String(packMass) + " KG</h4>";
  content += "<h4>Platform Max Bus Voltage: " + String(platformMaxBusVoltage) + " V</h4>";
  //0x2D2 722 BMSVAlimits
  content += "<h4>BMS Min Voltage: " + String(bms_min_voltage) + " V</h4>";
  content += "<h4>BMS Max Voltage: " + String(bms_max_voltage) + " V</h4>";
  content += "<h4>Max Charge Current: " + String(max_charge_current) + " A</h4>";
  content += "<h4>Max Discharge Current: " + String(max_discharge_current) + " A</h4>";
  //0x332 818 BMS_bmbMinMax
  content += "<h4>Brick Voltage Max: " + String(BrickVoltageMax) + " V (brick " +
             String(tesla.battery_BrickVoltageMaxNum) + ")</h4>";
  content += "<h4>Brick Voltage Min: " + String(BrickVoltageMin) + " V (brick " +
             String(tesla.battery_BrickVoltageMinNum) + ")</h4>";
  content += "<h4>Brick Temp Max Num: " + String(tesla.battery_BrickTempMaxNum) + " </h4>";
  content += "<h4>Brick Temp Min Num: " + String(tesla.battery_BrickTempMinNum) + " </h4>";
  // 0x3B2 BMS_log2 mux 0, pack level CAC (a frame every ~30 s). Each frame is decoded in both layouts, A (2022 era) and
  // B (2024.8.9+), one of them is not the pack's.
  for (int i = 0; i < 2; i++) {
    const String layout = String(" (0x3B2 layout ") + (i ? "B" : "A") + ")";
    content += rawCacRow("CAC Average" + layout, tesla.cac_raw_seen[i], tesla.cac_raw_avg_x10[i], 8191, 0);
    content += rawCacRow("CAC Min" + layout, tesla.cac_raw_seen[i], tesla.cac_raw_min_x10[i], 8191,
                         tesla.cac_raw_min_brick_id[i]);
    content += rawCacRow("CAC Max" + layout, tesla.cac_raw_seen[i], tesla.cac_raw_max_x10[i], 8191,
                         tesla.cac_raw_max_brick_id[i]);
  }
  //content += "<h4>Brick Model Temp Max: " + String(BrickModelTMax) + " C</h4>";// Not giving useable data
  //content += "<h4>Brick Model Temp Min: " + String(BrickModelTMin) + " C</h4>";// Not giving useable data
  //0x2A4 676 PCS_thermalStatus
  content += "<h4>PCS dcdc Temp: " + String(PCS_dcdcTemp) + " DegC</h4>";
  content += "<h4>PCS Ambient Temp: " + String(PCS_ambientTemp) + " DegC</h4>";
  content += "<h4>PCS Chg PhA Temp: " + String(PCS_chgPhATemp) + " DegC</h4>";
  content += "<h4>PCS Chg PhB Temp: " + String(PCS_chgPhBTemp) + " DegC</h4>";
  content += "<h4>PCS Chg PhC Temp: " + String(PCS_chgPhCTemp) + " DegC</h4>";
  //0x252 594 BMS_powerAvailable
  content += "<h4>Max Regen Power: " + String(BMS_maxRegenPower) + " kW</h4>";
  content += "<h4>Max Discharge Power: " + String(BMS_maxDischargePower) + " kW</h4>";
  //content += "<h4>Max Stationary Heat Power: " + String(BMS_maxStationaryHeatPower) + " kWh</h4>"; // Not giving useable data
  //content += "<h4>HVAC Power Budget: " + String(BMS_hvacPowerBudget) + " kW</h4>"; // Not giving useable data
  //content += "<h4>Not Enough Power For Heat Pump: " + String(noYes[tesla.BMS_notEnoughPowerForHeatPump]) + "</h4>"; // Not giving useable data
  content += "<h4>Power Limit State: " + String(txt(BMS_powerLimitState, tesla.BMS_powerLimitState)) + "</h4>";
  //content += "<h4>Inverter TQF: " + String(tesla.BMS_inverterTQF) + "</h4>"; // Not giving useable data
  //0x312 786 BMS_thermalStatus
  content += "<h4>Power Dissipation: " + String(BMS_powerDissipation) + " kW</h4>";
  content += "<h4>Flow Request: " + String(BMS_flowRequest) + " LPM</h4>";
  content += "<h4>Inlet Active Cool Target Temp: " + String(BMS_inletActiveCoolTargetT) + " DegC</h4>";
  content += "<h4>Inlet Passive Target Temp: " + String(BMS_inletPassiveTargetT) + " DegC</h4>";
  content += "<h4>Inlet Active Heat Target Temp: " + String(BMS_inletActiveHeatTargetT) + " DegC</h4>";
  // TODO(tesla): these two come from 0x312 (see the decode), the temperature the pack reports on 0x332 mux 0 is in the calculated block
  content += "<h4>Pack Temp Min: " + String(BMS_packTMin) + " DegC</h4>";
  content += "<h4>Pack Temp Max: " + String(BMS_packTMax) + " DegC</h4>";
  appendFault(content, "PCS No Flow Request", tesla.BMS_pcsNoFlowRequest);
  appendFault(content, "BMS No Flow Request", tesla.BMS_noFlowRequest);
  //0x224 548 PCS_dcdcStatus
  content += "<h4>Precharge Status: " + String(txt(PCS_dcdcStatus, tesla.PCS_dcdcPrechargeStatus)) + "</h4>";
  content += "<h4>12V Support Status: " + String(txt(PCS_dcdcStatus, tesla.PCS_dcdc12VSupportStatus)) + "</h4>";
  content +=
      "<h4>HV Bus Discharge Status: " + String(txt(PCS_dcdcStatus, tesla.PCS_dcdcHvBusDischargeStatus)) + "</h4>";
  content += "<h4>Main State: " + String(txt(PCS_dcdcMainState, tesla.PCS_dcdcMainState)) + "</h4>";
  content += "<h4>Sub State: " + String(txt(PCS_dcdcSubState, tesla.PCS_dcdcSubState)) + "</h4>";
  appendFault(content, "PCS Faulted", tesla.PCS_dcdcFaulted);
  appendFault(content, "Output Is Limited", tesla.PCS_dcdcOutputIsLimited);
  content += "<h4>Max Output Current Allowed: " + String(PCS_dcdcMaxOutputCurrentAllowed) + " A</h4>";
  content += "<h4>Precharge Rty Cnt: " + String(txt(falseTrue, tesla.PCS_dcdcPrechargeRtyCnt)) + "</h4>";
  content += "<h4>12V Support Rty Cnt: " + String(txt(falseTrue, tesla.PCS_dcdc12VSupportRtyCnt)) + "</h4>";
  content += "<h4>Discharge Rty Cnt: " + String(txt(falseTrue, tesla.PCS_dcdcDischargeRtyCnt)) + "</h4>";
  appendFault(content, "PWM Enable Line", tesla.PCS_dcdcPwmEnableLine);
  appendFault(content, "Supporting Fixed LV Target", tesla.PCS_dcdcSupportingFixedLvTarget);
  content += "<h4>Precharge Restart Cnt: " + String(txt(falseTrue, tesla.PCS_dcdcPrechargeRestartCnt)) + "</h4>";
  content +=
      "<h4>Initial Precharge Substate: " + String(txt(PCS_dcdcSubState, tesla.PCS_dcdcInitialPrechargeSubState)) +
      "</h4>";
  //0x3C4 PCS_info
  content += "<h4>PCS_buildConfigId: " + String(tesla.PCS_info_buildConfigId) + "</h4>";
  content += "<h4>PCS_hardwareId: " + String(tesla.PCS_info_hardwareId) + "</h4>";
  content += "<h4>PCS_componentId: " + String(tesla.PCS_info_componentId) + "</h4>";
  //0x2C4 708 PCS_logging
  content += "<h4>PCS_dcdcMaxLvOutputCurrent: " + String(PCS_dcdcMaxLvOutputCurrent) + " A</h4>";
  content += "<h4>PCS_dcdcCurrentLimit: " + String(PCS_dcdcCurrentLimit) + " A</h4>";
  content += "<h4>PCS_dcdcLvOutputCurrentTempLimit: " + String(PCS_dcdcLvOutputCurrentTempLimit) + " A</h4>";
  content += "<h4>PCS_dcdcUnifiedCommand: " + String(PCS_dcdcUnifiedCommand) + "</h4>";
  content += "<h4>PCS_dcdcCLAControllerOutput: " + String(PCS_dcdcCLAControllerOutput) + "</h4>";
  content += "<h4>PCS_dcdcTankVoltage: " + String(PCS_dcdcTankVoltage) + " V</h4>";
  content += "<h4>PCS_dcdcTankVoltageTarget: " + String(PCS_dcdcTankVoltageTarget) + " V</h4>";
  content += "<h4>PCS_dcdcClaCurrentFreq: " + String(PCS_dcdcClaCurrentFreq) + " kHz</h4>";
  content += "<h4>PCS_dcdcTCommMeasured: " + String(PCS_dcdcTCommMeasured) + " us</h4>";
  content += "<h4>PCS_dcdcShortTimeUs: " + String(PCS_dcdcShortTimeUs) + " us</h4>";
  content += "<h4>PCS_dcdcHalfPeriodUs: " + String(PCS_dcdcHalfPeriodUs) + " us</h4>";
  content += "<h4>PCS_dcdcIntervalMaxFrequency: " + String(PCS_dcdcIntervalMaxFrequency) + " kHz</h4>";
  content += "<h4>PCS_dcdcIntervalMaxHvBusVolt: " + String(PCS_dcdcIntervalMaxHvBusVolt) + " V</h4>";
  content += "<h4>PCS_dcdcIntervalMaxLvBusVolt: " + String(PCS_dcdcIntervalMaxLvBusVolt) + " V</h4>";
  content += "<h4>PCS_dcdcIntervalMaxLvOutputCurr: " + String(PCS_dcdcIntervalMaxLvOutputCurr) + " A</h4>";
  content += "<h4>PCS_dcdcIntervalMinFrequency: " + String(PCS_dcdcIntervalMinFrequency) + " kHz</h4>";
  content += "<h4>PCS_dcdcIntervalMinHvBusVolt: " + String(PCS_dcdcIntervalMinHvBusVolt) + " V</h4>";
  content += "<h4>PCS_dcdcIntervalMinLvBusVolt: " + String(PCS_dcdcIntervalMinLvBusVolt) + " V</h4>";
  content += "<h4>PCS_dcdcIntervalMinLvOutputCurr: " + String(PCS_dcdcIntervalMinLvOutputCurr) + " A</h4>";
  content += "<h4>PCS_dcdc12vSupportLifetimekWh: " + String(PCS_dcdc12vSupportLifetimekWh) + " kWh</h4>";
  //0x310 HVP_info
  content += "<h4>HVP_buildConfigId: " + String(tesla.HVP_info_buildConfigId) + "</h4>";
  content += "<h4>HVP_hardwareId: " + String(tesla.HVP_info_hardwareId) + "</h4>";
  content += "<h4>HVP_componentId: " + String(tesla.HVP_info_componentId) + "</h4>";
  //0x7AA 1962 HVP_debugMessage
  content += "<h4>HVP_battery12V: " + String(HVP_battery12V) + " V</h4>";
  content += "<h4>HVP_dcLinkVoltage: " + String(HVP_dcLinkVoltage) + " V</h4>";
  content += "<h4>HVP_packVoltage: " + String(HVP_packVoltage) + " V</h4>";
  content += "<h4>HVP_packContVoltage: " + String(HVP_packContVoltage) + " V</h4>";
  content += "<h4>HVP_packContCoilCurrent: " + String(HVP_packContCoilCurrent) + " A</h4>";
  content += "<h4>HVP_pyroAnalog: " + String(HVP_pyroAnalog) + " V</h4>";
  content += "<h4>HVP_hvp1v5Ref: " + String(HVP_hvp1v5Ref) + " V</h4>";
  content += "<h4>HVP_hvilInVoltage: " + String(HVP_hvilInVoltage) + " V</h4>";
  content += "<h4>HVP_hvilOutVoltage: " + String(HVP_hvilOutVoltage) + " V</h4>";
  appendFault(content, "HVP_gpioPassivePyroDepl", tesla.HVP_gpioPassivePyroDepl);
  appendFault(content, "HVP_gpioPyroIsoEn", tesla.HVP_gpioPyroIsoEn);
  appendFault(content, "HVP_gpioCpFaultIn", tesla.HVP_gpioCpFaultIn);
  appendFault(content, "HVP_gpioPackContPowerEn", tesla.HVP_gpioPackContPowerEn);
  appendFault(content, "HVP_gpioHvCablesOk", tesla.HVP_gpioHvCablesOk);
  appendFault(content, "HVP_gpioHvpSelfEnable", tesla.HVP_gpioHvpSelfEnable);
  appendFault(content, "HVP_gpioLed", tesla.HVP_gpioLed);
  appendFault(content, "HVP_gpioCrashSignal", tesla.HVP_gpioCrashSignal);
  appendFault(content, "HVP_gpioShuntDataReady", tesla.HVP_gpioShuntDataReady);
  appendFault(content, "HVP_gpioFcContPosAux", tesla.HVP_gpioFcContPosAux);
  appendFault(content, "HVP_gpioFcContNegAux", tesla.HVP_gpioFcContNegAux);
  appendFault(content, "HVP_gpioBmsEout", tesla.HVP_gpioBmsEout);
  appendFault(content, "HVP_gpioCpFaultOut", tesla.HVP_gpioCpFaultOut);
  appendFault(content, "HVP_gpioPyroPor", tesla.HVP_gpioPyroPor);
  appendFault(content, "HVP_gpioShuntEn", tesla.HVP_gpioShuntEn);
  appendFault(content, "HVP_gpioHvpVerEn", tesla.HVP_gpioHvpVerEn);
  appendFault(content, "HVP_gpioFcContFlywheelEnable", tesla.HVP_gpioFcContFlywheelEnable);
  appendFault(content, "HVP_gpioCpLatchEnable", tesla.HVP_gpioCpLatchEnable);
  appendFault(content, "HVP_gpioFcContPowerEnable", tesla.HVP_gpioFcContPowerEnable);
  appendFault(content, "HVP_gpioHvilEnable", tesla.HVP_gpioHvilEnable);
  appendFault(content, "HVP_gpioPortSelSpiRdy", tesla.HVP_gpioPortSelSpiRdy);
  appendFault(content, "HVP_gpioPyroUnlock", tesla.HVP_gpioPyroUnlock);
  content += "<h4>HVP_shuntCurrentDebug: " + String(HVP_shuntCurrentDebug) + " A</h4>";
  content += "<h4>HVP_packCurrentMia: " + String(txt(noYes, tesla.HVP_packCurrentMia)) + "</h4>";
  content += "<h4>HVP_auxCurrentMia: " + String(txt(noYes, tesla.HVP_auxCurrentMia)) + "</h4>";
  content += "<h4>HVP_currentSenseMia: " + String(txt(noYes, tesla.HVP_currentSenseMia)) + "</h4>";
  //content += "<h4>HVP_fcLinkVoltage: " + String(HVP_fcLinkVoltage) + " V</h4>"; // Not giving useable data
  //content += "<h4>HVP_packNegativeV: " + String(HVP_packNegativeV) + " V</h4>"; // Not giving useable data
  //content += "<h4>HVP_packPositiveV: " + String(HVP_packPositiveV) + " V</h4>"; // Not giving useable data
  //content += "<h4>HVP_dcLinkNegativeV: " + String(HVP_dcLinkNegativeV) + " V</h4>"; // Not giving useable data
  //content += "<h4>HVP_dcLinkPositiveV: " + String(HVP_dcLinkPositiveV) + " V</h4>"; // Not giving useable data
  //content += "<h4>HVP_fcLinkNegativeV: " + String(HVP_fcLinkNegativeV) + " V</h4>"; // Not giving useable data
  //content += "<h4>HVP_fcContCoilCurrent: " + String(HVP_fcContCoilCurrent) + " A</h4>"; // Not giving useable data
  //content += "<h4>HVP_fcContVoltage: " + String(HVP_fcContVoltage) + " V</h4>"; // Not giving useable data
  //content += "<h4>HVP_fcLinkPositiveV: " + String(HVP_fcLinkPositiveV) + " V</h4>"; // Not giving useable data
  //content += "<h4>HVP_shuntRefVoltageDbg: " + String(HVP_shuntRefVoltageDbg) + " V</h4>"; // Not giving useable data
  //content += "<h4>HVP_shuntAuxCurrentDbg: " + String(HVP_shuntAuxCurrentDbg) + " A</h4>"; // Not giving useable data
  //content += "<h4>HVP_shuntBarTempDbg: " + String(HVP_shuntBarTempDbg) + " DegC</h4>"; // Not giving useable data
  //content += "<h4>HVP_shuntAsicTempDbg: " + String(HVP_shuntAsicTempDbg) + " DegC</h4>"; // Not giving useable data
  //content += "<h4>HVP_shuntAuxCurrentStatus: " + String(HVP_status[tesla.HVP_shuntAuxCurrentStatus]) + "</h4>"; // Not giving useable data
  //content += "<h4>HVP_shuntBarTempStatus: " + String(HVP_status[tesla.HVP_shuntBarTempStatus]) + "</h4>"; // Not giving useable data
  //content += "<h4>HVP_shuntAsicTempStatus: " + String(HVP_status[tesla.HVP_shuntAsicTempStatus]) + "</h4>"; // Not giving useable data

  // ---- Active alert-matrix faults (0x320 BMS / 0x3A4 PCS / 0x31E CP) ----
  // Only ACTIVE faults are listed, to keep the page small. Nothing about the fault names/codes
  // is stored on the ESP32: each row emits only an integer match key (ECU base + the index into
  // the corresponding *_alertMatrixActive[] array). get_dtc_json_loader_html() then loads the
  // DTC JSON from GitHub (or a local copy) and fills the description cell with the readable text
  // (l_dsc) plus the full Tesla token (s_dsc, which carries the real code e.g. BMS_a036). See
  // web_data/dtc/README.md; the JSON "code" field must match "base + index" below.
  {
    struct AlertGroup {
      const char* label;
      int base;  // integer "code" base for this ECU (BMS 1xx, PCS 2xx, CP 3xx)
      const bool* active;
      int count;
    };
    const AlertGroup groups[] = {
        {"BMS 0x320", 100, tesla.BMS_alertMatrixActive, 100},
        {"PCS 0x3A4", 200, tesla.PCS_alertMatrixActive, 94},
        {"CP 0x31E", 300, tesla.CP_alertMatrixActive, 96},
    };

    int total_active = 0;
    for (auto& g : groups) {
      for (int i = 0; i < g.count; i++) {
        if (g.active[i]) {
          total_active++;
        }
      }
    }

    content += "<h3>Active Faults: " + String(total_active) + "</h3>";
    // Only render the table (and fetch the DTC JSON) when something is actually active, so a
    // healthy device does no network request on every page load.
    if (total_active > 0) {
      content +=
          "<table style='border-collapse: collapse; margin: 0 auto;'>"
          "<tr><th style='text-align:left;padding:2px 20px 2px 0'>ECU</th>"
          "<th style='text-align:left;padding:2px 0'>Description</th></tr>";
      for (auto& g : groups) {
        for (int i = 0; i < g.count; i++) {
          if (!g.active[i]) {
            continue;
          }
          String code = String(g.base + i);  // integer match key; JSON maps it to code + description
          content += "<tr><td style='text-align:left;padding:2px 20px 2px 0'>";
          content += g.label;
          // Description cell: the shared loader replaces the placeholder integer with l_dsc + s_dsc
          // (s_dsc carries the real Tesla code, e.g. BMS_a036_SW_HvpHvilFault).
          content += "</td><td style='text-align:left;padding:2px 0' data-dtc-code='";
          content += code;
          content += "'>";
          content += code;
          content += "</td></tr>";
        }
      }
      content += "</table>";
      // Fetch descriptions from GitHub (falls back to a local-file picker when offline).
      content += get_dtc_json_loader_html(GITHUB_RAW_BASE_URL, "tesla_model3y_dtc.json");
    }
  }

  return content;
}

String TeslaLegacyHtmlRenderer::get_status_html() {
  const DATALAYER_INFO_TESLA& tesla = *tesla_info;
  String content = calculatedValuesBlock(tesla, core_data->status);

  content += rawEnergyRow("Nominal Full Pack Energy (0x382)", tesla.nominal_0x382_seen,
                          tesla.battery_nominal_full_pack_energy, 1023, 0.1f, 1);
  // 0x382 bit 11, 11 bits, 0.1 kWh: the layout of this pack. The public 10 bit layout (wk057) has the energy fields
  // 10 bits wide at bit 0, 10, 20, ... and would read a different value, there is no layout detection.
  content += rawEnergyRow("Nominal Energy Remaining (0x382)", tesla.nominal_0x382_seen,
                          tesla.battery_nominal_energy_remaining, 0x7FF, 0.1f, 1);
  // Live values, the SOC of the inverter is the held UI SOC. 0x302 SOC min is not the brick SOC min of 0x7E2 page 7
  content += rawSocRow("Battery SOC UI (0x302)", tesla.battery_soc_ui);
  content += rawSocRow("Brick SOC Min (0x302)", tesla.battery_soc_min_0x302);
  content += rawSocRow("Brick SOC Max (0x7E2 page 7)", tesla.battery_soc_max);
  content += rawSocRow("Brick SOC Min (0x7E2 page 7)", tesla.battery_soc_min);

  content += rawCacRow("CAC Average (0x7E2 page 0)", tesla.cac_raw_seen[0], tesla.cac_raw_avg_x10[0], 4095, 0);
  content += rawCacRow("CAC Min (0x7E2 page 0)", tesla.cac_raw_seen[0], tesla.cac_raw_min_x10[0], 4095, 0);
  content += rawCacRow("CAC Max (0x7E2 page 0)", tesla.cac_raw_seen[0], tesla.cac_raw_max_x10[0], 4095, 0);

  return content;
}
