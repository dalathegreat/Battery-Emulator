#include "hw_settings_filter.h"

#ifdef HW_UNIFIED_S3

#include "../hal/board_config.h"

// A settings row: the label and the field after it. Once help.js has run, the
// field sits in a wrapper (.hw) beside its help button, followed by its help text
// (.hb) while that is open, and those go with the row.
static void hide_field(String& css, const char* name) {
  const String field = String("[name=") + name + "]";
  const String wrapper = String(".hw:has(>") + field + ")";
  css += String("label:has(+") + field + ",+.hw>" + field + ")," + field + "," + wrapper + "," + wrapper +
         "+.hb{display:none!important}";
}

// Fields that open beneath a switch, which a saved value could otherwise still open.
static void hide_block(String& css, const char* cls) {
  css += "form .";
  css += cls;
  css += "{display:none!important}";
}

String unavailable_settings_css() {
  const BoardConfig& cfg = board_config;
  String css;

  if (!cfg.has_equipment_stop()) {
    hide_field(css, "EQSTOP");
  }
  if (!cfg.has_contactors()) {
    hide_field(css, "CNTCTRL");
    hide_block(css, "if-cntctrl");
  }
  if (!cfg.has_second_battery_contactors()) {
    hide_field(css, "CNTCTRLDBL");
  }
  if (!cfg.has_third_battery_contactors()) {
    hide_field(css, "CNTCTRLTRI");
  }
  // PWM economizing opens beneath any of the three contactor switches, so only
  // the switches still on the page may open it.
  if (!cfg.has_contactors() || !cfg.has_second_battery_contactors() || !cfg.has_third_battery_contactors()) {
    String shown;
    auto opened_by = [&shown](bool on_page, const char* field) {
      if (on_page) {
        shown += shown.length() ? "," : "";
        shown += String("form[data-") + field + "=\"true\"] .if-anycntctrl";
      }
    };
    opened_by(cfg.has_contactors(), "cntctrl");
    opened_by(cfg.has_second_battery_contactors(), "cntctrldbl");
    opened_by(cfg.has_third_battery_contactors(), "cntctrltri");
    hide_block(css, "if-anycntctrl");
    if (shown.length()) {
      css += shown + "{display:contents!important}";
    }
  }
  if (!cfg.has_bms_power()) {
    hide_field(css, "PERBMSRESET");
    hide_block(css, "if-perbmsreset");
    hide_field(css, "REMBMSRESET");
  }
  // Acts on the inverter's off grid signal, so without its input there is nothing to set
  if (!cfg.has_inverter_off_grid()) {
    hide_field(css, "OFFGRIDSKIP");
  }
  if (!cfg.has_precharge_control()) {
    hide_field(css, "EXTPRECHARGE");
    hide_block(css, "if-extprecharge");
  }
  if (cfg.dallas_temps.empty()) {
    hide_field(css, "INVTEMPSRC");
    hide_field(css, "QNHTEMPSRC");
  }
  if (!cfg.has_status_led()) {
    hide_field(css, "LEDMODE");
  }
  // The pause follows the backup battery, so without its Bat. Low input there is nothing to set
  if (!cfg.has_psu_bat_low()) {
    hide_field(css, "PSUPAUSE");
  }
#ifdef SDCARD
  if (!cfg.has_sd_card()) {
    hide_field(css, "SDLOGENABLED");
    hide_field(css, "CANLOGSD");
  }
#endif
  return css;
}

// Adds a port the integration needs to the list, unless the file enables it.
static void need(String& missing, bool enabled, const char* port) {
  if (!enabled) {
    missing += missing.length() ? " " : "";
    missing += port;
  }
}

String missing_ports(BatteryType type) {
  const BoardConfig& cfg = board_config;
  String missing;
  switch (type) {
    case BatteryType::BmwI3:
    case BatteryType::CmpSmartCar:
      // Both wake the pack through wup1 and give up at setup without it.
      need(missing, cfg.has_battery_wakeup(), "battery_wakeup");
      break;
    case BatteryType::Chademo:
      // Drives the vehicle connector and waits on the contactors it reads back.
      need(missing, cfg.has_chademo(), "chademo");
      need(missing, cfg.has_contactors(), "contactor_control");
      break;
    case BatteryType::ChargebyteCCSBattery:
      // Switches its contactors and the CP/PP disconnect on these outputs.
      need(missing, cfg.has_contactors(), "contactor_control");
      need(missing, cfg.has_bms_power(), "bms_power");
      break;
    default:
      break;
  }
  return missing;
}

String missing_ports(InverterProtocolType type) {
  String missing;
  switch (type) {
    case InverterProtocolType::SmaBydH:
    case InverterProtocolType::SmaBydHvs:
    case InverterProtocolType::SmaSBSByd:
      // The inverter's contactor enable input; setup fails without it.
      need(missing, board_config.has_sma_enable(), "sma_enable");
      break;
    default:
      break;
  }
  return missing;
}

#endif  // HW_UNIFIED_S3
