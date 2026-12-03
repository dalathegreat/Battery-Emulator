#include "hw_settings_filter.h"

#ifdef HW_UNIFIED_S3

#include "../hal/board_config.h"

// A field and the label just before it, the pair the settings grid lays out as a row.
static void hide_field(String& css, const char* name) {
  css += "label:has(+[name=";
  css += name;
  css += "]),[name=";
  css += name;
  css += "]{display:none!important}";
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
  if (!cfg.has_precharge_control()) {
    hide_field(css, "EXTPRECHARGE");
    hide_block(css, "if-extprecharge");
  }
  if (!cfg.has_status_led()) {
    hide_field(css, "LEDMODE");
  }
  return css;
}

const char* missing_ports(BatteryType type) {
  const BoardConfig& cfg = board_config;
  switch (type) {
    case BatteryType::BmwI3:
    case BatteryType::CmpSmartCar:
      // Both wake the pack through wup1 and give up at setup without it.
      return cfg.has_battery_wakeup() ? nullptr : "battery_wakeup";
    case BatteryType::Chademo:
      // Drives the vehicle connector and waits on the contactors it reads back.
      return cfg.has_chademo() && cfg.has_contactors() ? nullptr : "chademo, contactor_control";
    case BatteryType::ChargebyteCCSBattery:
      // Switches its contactors and the CP/PP disconnect on these outputs.
      return cfg.has_contactors() && cfg.has_bms_power() ? nullptr : "contactor_control, bms_power";
    default:
      return nullptr;
  }
}

const char* missing_ports(InverterProtocolType type) {
  switch (type) {
    case InverterProtocolType::SmaBydH:
    case InverterProtocolType::SmaBydHvs:
    case InverterProtocolType::SmaSBSByd:
      // The inverter's contactor enable input; setup fails without it.
      return board_config.has_sma_enable() ? nullptr : "sma_enable";
    default:
      return nullptr;
  }
}

#endif  // HW_UNIFIED_S3
