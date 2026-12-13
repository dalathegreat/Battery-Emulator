#include "BMW-I3-HTML.h"
#include "BMW-I3-BATTERY.h"

// Helper function for safe array access
static const char* safeArrayAccess(const char* const arr[], size_t arrSize, int idx) {
  if (idx >= 0 && static_cast<size_t>(idx) < arrSize) {
    return arr[idx];
  }
  return "Unknown";
}

String BmwI3HtmlRenderer::get_status_html() {
  String content;
#ifndef SMALL_FLASH_DEVICE
  if (batt.crash_flag_active()) {
    content +=
        "<h4 style='color:#ff5252;'>SME crash flag active (DTC 21F0A3): the high voltage battery stays disabled "
        "until the flag is cleared</h4>";
  }
#endif

  content += "<h4>SOC raw: " + String(batt.SOC_raw()) + "</h4>";
  content += "<h4>SOC dash: " + String(batt.SOC_dash()) + "</h4>";
  content += "<h4>SOC OBD2: " + String(batt.SOC_OBD2()) + "</h4>";
  static const char* statusText[16] = {
      "Not evaluated", "OK", "Error!", "Invalid signal", "", "", "", "", "", "", "", "", "", "", "", ""};
  content += "<h4>Interlock: " + String(safeArrayAccess(statusText, 16, batt.ST_interlock())) + "</h4>";
  content += "<h4>Isolation external: " + String(safeArrayAccess(statusText, 16, batt.ST_iso_ext())) + "</h4>";
  content += "<h4>Isolation internal: " + String(safeArrayAccess(statusText, 16, batt.ST_iso_int())) + "</h4>";
  content += "<h4>Isolation: " + String(safeArrayAccess(statusText, 16, batt.ST_isolation())) + "</h4>";
  content += "<h4>Cooling valve: " + String(safeArrayAccess(statusText, 16, batt.ST_valve_cooling())) + "</h4>";
  content += "<h4>Emergency: " + String(safeArrayAccess(statusText, 16, batt.ST_EMG())) + "</h4>";
  static const char* prechargeText[16] = {"Not evaluated",
                                          "Not active, closing not blocked",
                                          "Error precharge blocked",
                                          "Invalid signal",
                                          "",
                                          "",
                                          "",
                                          "",
                                          "",
                                          "",
                                          "",
                                          "",
                                          "",
                                          "",
                                          "",
                                          ""};
  content += "<h4>Precharge: " + String(safeArrayAccess(prechargeText, 16, batt.ST_precharge())) +
             "</h4>";  //Still unclear of enum
  static const char* DCSWText[16] = {"Contactors open",
                                     "Precharge ongoing",
                                     "Contactors engaged",
                                     "Invalid signal",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     ""};
  content += "<h4>Contactor status: " + String(safeArrayAccess(DCSWText, 16, batt.ST_DCSW())) + "</h4>";
  content += "<h4>Contactor watchdog: " + String(batt.get_contactor_watchdog_string()) +
             " (attempts: " + String(batt.contactor_recovery_attempt_count()) + ")</h4>";
  static const char* contText[16] = {"Contactors OK",
                                     "One contactor welded!",
                                     "Two contactors welded!",
                                     "Invalid signal",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     "",
                                     ""};
  content += "<h4>Contactor weld: " + String(safeArrayAccess(contText, 16, batt.ST_WELD())) + "</h4>";
  static const char* valveText[16] = {"OK",
                                      "Short circuit to GND",
                                      "Short circuit to 12V",
                                      "Line break",
                                      "",
                                      "",
                                      "Driver error",
                                      "",
                                      "",
                                      "",
                                      "",
                                      "",
                                      "Stuck",
                                      "Stuck",
                                      "",
                                      "Invalid Signal"};
  content +=
      "<h4>Cold shutoff valve: " + String(safeArrayAccess(valveText, 16, batt.ST_cold_shutoff_valve())) + "</h4>";
  static const char* balancingText[16] = {"Not requested",
                                          "Requested",
                                          "Starting",
                                          "Executing",
                                          "4",
                                          "5",
                                          "6",
                                          "7",
                                          "8",
                                          "9",
                                          "10",
                                          "11",
                                          "12",
                                          "13",
                                          "14",
                                          "15"};
  content +=
      "<h4>Balancing status: " + String(safeArrayAccess(balancingText, 16, batt.ST_balancing_status())) + "</h4>";
  content += "<h4>Charge abort request: " + String(batt.get_abort_charging_string()) + "</h4>";
#ifndef SMALL_FLASH_DEVICE
  content += "<h4>Internal resistance: " + String(batt.pack_resistance_mOhm()) + " m\u03a9</h4>";
  content += "<h4>SOC Havrla: " + String(batt.SOC_havrla() / 100.0f, 1) + " %</h4>";
  content += "<h4>Contactor release (SME 0xDD61): ";
  if (!batt.contactor_release_read()) {
    content += "Not read yet";
  } else if (batt.contactor_release_nrc()) {
    content += "Negative response 0x" + String(batt.contactor_release_nrc(), HEX);
  } else {
    char hex[4];
    snprintf(hex, sizeof(hex), "%02X", batt.contactor_release_value());
    content += hex;
  }
  content += "</h4>";
#endif  // SMALL_FLASH_DEVICE

  return content;
}

#ifndef SMALL_FLASH_DEVICE
// BMW codes are shown as raw 6-digit hex and matched against bmw_i3_dtc.json by their decimal code
String BmwI3HtmlRenderer::get_dtc_html() {
  return render_dtc_section_html(batt.dtc_data(), "bmw_i3_dtc.json", false);
}
#endif  // SMALL_FLASH_DEVICE
