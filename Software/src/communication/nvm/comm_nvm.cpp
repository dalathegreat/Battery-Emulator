#include "comm_nvm.h"
#include <esp_phy_init.h>  // esp_phy_erase_cal_data_in_nvs()
#include "../../battery/BATTERIES.h"
#include "../../battery/Battery.h"
#ifndef SMALL_FLASH_DEVICE  // Chargers are left out of the small flash devices
#include "../../charger/CanCharger.h"
#endif  // SMALL_FLASH_DEVICE
#include "../../communication/can/comm_can.h"
#include "../../datalayer/battery_aggregate.h"
#include "../../datalayer/datalayer_extended.h"
#include "../../devboard/mqtt/mqtt.h"
#ifdef HW_UNIFIED_S3
#include "../../devboard/hal/board_config.h"
#endif
#include "../../devboard/network/hostname.h"
#include "../../devboard/network/ntp.h"
#include "../../devboard/safety/safety.h"
#include "../../devboard/safety/tesla_lfp_soc100.h"
#include "../../devboard/utils/logging.h"
#include "../../devboard/webserver/webserver.h"
#include "../../devboard/wifi/wifi.h"
#include "../../inverter/INVERTERS.h"
#include "../../shunt/QNHCK2-16.h"
#include "../../shunt/Shunt.h"
#include "../contactorcontrol/comm_contactorcontrol.h"
#include "../equipmentstopbutton/comm_equipmentstopbutton.h"
#include "../inverter_off_grid/comm_inverter_off_grid.h"
#include "../precharge_control/precharge_control.h"
#ifdef HW_UNIFIED_S3
#include "../psu_monitor/comm_psu_monitor.h"
#endif

// Keys holding the static IP configuration, as dotted-quad strings.
static const char* const STATIC_IP_KEYS[] = {"LOCALIP", "GATEWAY", "SUBNET", "DNS"};

// Releases <= 10.x stored the static IP configuration as twelve separate octet keys. Fold them into the
// dotted-quad string keys once, then drop the old keys.
// Added in 2026.07. Can be removed couple of releases from now (suggested after 2027.01)
static void migrate_static_ip_settings(BatteryEmulatorSettingsStore& settings) {
  static const char* const legacy_keys[] = {"LOCALIP1", "LOCALIP2", "LOCALIP3", "LOCALIP4", "GATEWAY1", "GATEWAY2",
                                            "GATEWAY3", "GATEWAY4", "SUBNET1",  "SUBNET2",  "SUBNET3",  "SUBNET4"};

  if (settings.settingExists("LOCALIP1")) {
    for (int i = 0; i < 3; i++) {  // LOCALIP, GATEWAY, SUBNET - DNS did not exist before, leave it empty
      String value;
      for (int octet = 0; octet < 4; octet++) {
        value += settings.getUInt(legacy_keys[i * 4 + octet], 0);
        if (octet < 3) {
          value += '.';
        }
      }
      settings.saveString(STATIC_IP_KEYS[i], value.c_str());
    }
    DEBUG_PRINTLN("Static IPv4 settings migrated successfully");
  }

  for (auto key : legacy_keys) {
    settings.removeKey(key);
  }
}

// Initialization functions

void init_stored_settings() {
  static uint32_t temp = 0;
  BatteryEmulatorSettingsStore settings(false);
  //  ATTENTION ! The maximum length for settings keys is 15 characters

  // Always get the equipment stop status
  datalayer.system.info.equipment_stop_active = settings.getBool("EQUIPMENT_STOP", false);
  if (datalayer.system.info.equipment_stop_active) {
    DEBUG_PRINTF("Equipment stop status set in boot.");
  }
  sync_state_events();

  //settings.clear();  // If this clear function is executed, no settings will be read from storage. For dev

  esp32hal->set_default_configuration_values();

  ssid = settings.getString("SSID").c_str();
  password = settings.getString("PASSWORD").c_str();
  http_username = settings.getString("HTTPUSER", "admin").c_str();
  http_password = settings.getString("HTTPPASS").c_str();
  webserver_auth = settings.getBool("WEBAUTH", false) && !http_username.empty() && !http_password.empty();

  temp = settings.getUInt("BATTERY_WH_MAX", false);
  if (temp != 0) {
    datalayer.battery.info.total_capacity_Wh = temp;
    datalayer.battery2.info.total_capacity_Wh = temp;
    datalayer.battery3.info.total_capacity_Wh = temp;
  }
  /* The saved SOC window, held to the same limits as an edit on the settings page: an end that is
     missing or outside them keeps its default, and so does a minimum that is not below the
     maximum. Saved in 0.1 % steps for backwards compatibility, hence the * 10. */
  const uint32_t saved_max = settings.getUInt("MAXPERCENTAGE", 0);
  if (saved_max >= (uint32_t)(SOC_MAX_PERCENTAGE_LOWEST / 10) &&
      saved_max <= (uint32_t)(SOC_MAX_PERCENTAGE_HIGHEST / 10)) {
    datalayer.battery_settings.max_percentage = (uint16_t)(saved_max * 10);
  }
  int32_t saved_min = settings.getInt("MINPERCENTAGE", INT32_MIN);
  if (saved_min == INT32_MIN && settings.settingExists("MINPERCENTAGE")) {
    /* Saved unsigned until negative minimums came in (October 2025). getInt() cannot read such an
       entry, so an install that has not changed its minimum since got 0 % at every boot */
    saved_min = (int32_t)settings.getUInt("MINPERCENTAGE", 0);
  }
  if (saved_min >= SOC_MIN_PERCENTAGE_LOWEST / 10 && saved_min <= SOC_MIN_PERCENTAGE_HIGHEST / 10 &&
      soc_window_valid(saved_min * 10, datalayer.battery_settings.max_percentage)) {
    datalayer.battery_settings.min_percentage = (int16_t)(saved_min * 10);
  }
  // The window in use starts out as the saved one. MQTT SET_SCALESOC moves only the one in use
  datalayer.battery_settings.user_set_max_percentage = datalayer.battery_settings.max_percentage;
  datalayer.battery_settings.user_set_min_percentage = datalayer.battery_settings.min_percentage;
  datalayer.battery_settings.max_user_set_charge_dA =
      settings.getUInt("MAXCHARGEAMP", datalayer.battery_settings.max_user_set_charge_dA);
  datalayer.battery_settings.max_user_set_discharge_dA =
      settings.getUInt("MAXDISCHARGEAMP", datalayer.battery_settings.max_user_set_discharge_dA);
  datalayer.battery_settings.soc_scaling_active = settings.getBool("USE_SCALED_SOC", false);
  temp = settings.getUInt("TARGETCHVOLT", false);
  if (temp != 0) {
    datalayer.battery_settings.max_user_set_charge_voltage_dV = temp;
  }
  temp = settings.getUInt("TARGETDISCHVOLT", false);
  if (temp != 0) {
    datalayer.battery_settings.max_user_set_discharge_voltage_dV = temp;
  }
  datalayer.battery_settings.user_set_voltage_limits_active = settings.getBool("USEVOLTLIMITS", false);
  temp = settings.getUInt("SOFAR_ID", false);
  if (temp < 16) {
    datalayer.battery_settings.sofar_user_specified_battery_id = temp;
  }
  temp = settings.getUInt("BMSRESETDUR", false);
  if (temp != 0) {
    datalayer.battery_settings.user_set_bms_reset_duration_ms = temp;
  }

  user_selected_battery_type = (BatteryType)settings.getUInt("BATTTYPE", (int)BatteryType::None);
  user_selected_battery_chemistry =
      (battery_chemistry_enum)settings.getUInt("BATTCHEM", (int)battery_chemistry_enum::NCA);
  user_selected_inverter_protocol = (InverterProtocolType)settings.getUInt("INVTYPE", (int)InverterProtocolType::None);
#ifndef SMALL_FLASH_DEVICE
  user_selected_charger_type = (ChargerType)settings.getUInt("CHGTYPE", (int)ChargerType::None);
#endif  // SMALL_FLASH_DEVICE
  user_selected_shunt_type = (ShuntType)settings.getUInt("SHUNTTYPE", (int)ShuntType::None);
#ifdef SMALL_FLASH_DEVICE
  // A shunt type left out of this build (the CHAdeMO CT clamp) reads as none
  if (user_selected_shunt_type >= ShuntType::Highest) {
    user_selected_shunt_type = ShuntType::None;
  }
#endif  // SMALL_FLASH_DEVICE
  user_selected_max_pack_voltage_dV = settings.getUInt("BATTPVMAX", 0);
  user_selected_min_pack_voltage_dV = settings.getUInt("BATTPVMIN", 0);
  user_selected_max_cell_voltage_mV = settings.getUInt("BATTCVMAX", 0);
  user_selected_min_cell_voltage_mV = settings.getUInt("BATTCVMIN", 0);
  user_selected_pylon_send = settings.getUInt("PYLONSEND", 0);
  user_selected_pylon_30koffset = settings.getBool("PYLONOFFSET", false);
  user_selected_pylon_invert_byteorder = settings.getBool("PYLONORDER", false);
  user_selected_pylon_baudrate = settings.getUInt("PYLONBAUD", 500);
  user_selected_inverter_cells = settings.getUInt("INVCELLS", 0);
  user_selected_inverter_modules = settings.getUInt("INVMODULES", 0);
  user_selected_inverter_cells_per_module = settings.getUInt("INVCELLSPER", 0);
  user_selected_inverter_voltage_level = settings.getUInt("INVVLEVEL", 0);
  user_selected_inverter_ah_capacity = settings.getUInt("INVCAPACITY", 0);
  user_selected_inverter_battery_type = settings.getUInt("INVBTYPE", 0);
  user_selected_inverter_sungrow_type = settings.getUInt("INVSUNTYPE", 0);
  user_selected_inverter_pylon_type = settings.getUInt("PYLONBRAND", 0);
  user_selected_inverter_foxess_type = settings.getUInt("FOXESSTYPE", 0);
  user_selected_inverter_foxess_subtype = settings.getUInt("FOXESSSUBTYPE", 0);
  user_selected_inverter_foxess_modules = settings.getUInt("FOXESSMODULES", 0);
  user_selected_inverter_contactor_mode = (inverter_contactor_mode_enum)settings.getUInt("INVICNT", 0);
  user_selected_inverter_deye_workaround = settings.getBool("DEYEBYD", false);
  user_selected_inverter_offgrid = settings.getBool("INVOFFGRID", false);
  user_selected_inverter_long_CAN_timeout = settings.getBool("SLOWCANINV", false);
  user_selected_LEAF_interlock_mandatory = settings.getBool("INTERLOCKREQ", false);
  // Balancing strategy of each LEAF pack, stored as the two CHG_STA_RQ bits themselves. 11b is the
  // charge stop request and is not offered, so anything outside 00b/01b/10b falls back to the
  // default of no request. Packs 2 and 3 used to be sent pack 1's, so until a strategy of their
  // own is saved they keep following it.
  const char* const chg_sta_rq_keys[3] = {"CHGSTARQ", "CHGSTARQ2", "CHGSTARQ3"};
  for (uint8_t pack = 0; pack < 3; pack++) {
    const uint32_t request = settings.getUInt(chg_sta_rq_keys[pack], pack == 0 ? 0 : user_selected_LEAF_chg_sta_rq[0]);
    user_selected_LEAF_chg_sta_rq[pack] = request > 2 ? 0 : request;
  }
  user_selected_LEAF_auto_current_offset = settings.getBool("LEAFAUTOOFS", true);
  user_selected_volvo_inspection_mode = settings.getBool("VOLVOINSPECT", false);
  user_selected_daly_power_per_percent = settings.getUInt("DALYPWRPCT", 50);
  user_selected_daly_power_per_dV = settings.getUInt("DALYPWRDV", 50);
  user_selected_daly_power_per_dV_start = settings.getUInt("DALYDVSTART", 20);
  user_selected_daly_power_per_degree_C = settings.getUInt("DALYPWRDEG", 60);
  user_selected_daly_power_at_0_degree_C = settings.getUInt("DALYPWR0C", 800);
  user_selected_use_estimated_SOC = settings.getBool("SOCESTIMATED", false);
  user_selected_use_estimated_charge_limits = settings.getBool("CHGESTIMATED", false);
  user_selected_tesla_digital_HVIL = settings.getBool("DIGITALHVIL", false);
  load_tesla_lfp_balancing_settings(settings);
  tesla_lfp_balancing_rearm = settings.getUInt("TESLABALREARM", 0);
  const uint32_t run_mV = settings.getUInt("TESLABALRUNMV", 0);
  tesla_lfp_balancing_history = {settings.getUInt("TESLABALCHECK", 0),
                                 (TeslaLfpCheckResult)settings.getUInt("TESLABALRESULT", 0),
                                 settings.getUInt("TESLABALRUN", 0), (uint16_t)(run_mV >> 16), (uint16_t)run_mV};
#ifndef SMALL_FLASH_DEVICE
  user_selected_bmw_i3_soc_havrla = settings.getUInt("BMWI3SOCHAVR", user_selected_bmw_i3_soc_havrla);
  if (user_selected_bmw_i3_soc_havrla > 2) {
    user_selected_bmw_i3_soc_havrla = 0;
  }
  uint32_t bmw_i3_end_charge_power_W = settings.getUInt("BMWI3ENDCHGW", 400);
  if (bmw_i3_end_charge_power_W < 100 || bmw_i3_end_charge_power_W > 5000) {
    bmw_i3_end_charge_power_W = 400;
  }
  user_selected_bmw_i3_end_charge_power_W = (uint16_t)bmw_i3_end_charge_power_W;
  uint32_t bmw_i3_charge_ramp_shift_mV = settings.getUInt("BMWI3RAMPMV", 0);
  if (bmw_i3_charge_ramp_shift_mV > 10) {
    bmw_i3_charge_ramp_shift_mV = 0;
  }
  user_selected_bmw_i3_charge_ramp_shift_mV = (uint8_t)bmw_i3_charge_ramp_shift_mV;
#endif  // SMALL_FLASH_DEVICE
  user_selected_tesla_GTW_country = settings.getUInt("GTWCOUNTRY", user_selected_tesla_GTW_country);
  user_selected_tesla_GTW_rightHandDrive = settings.getBool("GTWRHD", user_selected_tesla_GTW_rightHandDrive);
  user_selected_tesla_GTW_mapRegion = settings.getUInt("GTWMAPREG", user_selected_tesla_GTW_mapRegion);
  user_selected_tesla_GTW_chassisType = settings.getUInt("GTWCHASSIS", user_selected_tesla_GTW_chassisType);
  user_selected_tesla_GTW_packEnergy = settings.getUInt("GTWPACK", user_selected_tesla_GTW_packEnergy);
  user_selected_tesla_lfp_version = settings.getUInt("TESLALFPVER", 0);
  user_selected_primo_gen24 = settings.getBool("PRIMOGEN24", false);
  user_selected_accept_inverter_reboot = settings.getBool("INVACCREB", false);
#ifndef SMALL_FLASH_DEVICE
  user_selected_givenergy_lv_serial = settings.getString("GIVSERIAL").c_str();
#endif  // SMALL_FLASH_DEVICE
  // Watchdog period the inverter last told us about, or the default if it never has
  inverter_modbus_watchdog_timeout_s = settings.getUInt("INVWDTMO", MODBUS_INV_WATCHDOG_DEFAULT_S);

  auto readIf = [&settings](const char* settingName) {
    auto batt1If = (comm_interface)settings.getUInt(settingName, (int)comm_interface::CanNative);
    switch (batt1If) {
      case comm_interface::CanNative:
        return CAN_Interface::CAN_NATIVE;
      case comm_interface::CanFdNative:
        return CAN_Interface::CANFD_NATIVE;
      case comm_interface::CanAddonMcp2515:
        return CAN_Interface::CAN_ADDON_MCP2515;
      case comm_interface::CanFdAddonMcp2518:
        return CAN_Interface::CANFD_ADDON_MCP2518;
      case comm_interface::CanFdAddonMcp2518_2:
        return CAN_Interface::CANFD_ADDON_MCP2518_2;
      case comm_interface::RS485:
      case comm_interface::Modbus:
      case comm_interface::Highest:
        return CAN_Interface::NO_CAN_INTERFACE;
    }

    return CAN_Interface::CAN_NATIVE;  //Failed to determine, return CAN native
  };

  can_config.battery = readIf("BATTCOMM");
  can_config.battery_double = readIf("BATT2COMM");
  can_config.battery_triple = readIf("BATT3COMM");
  can_config.inverter = readIf("INVCOMM");
#ifndef SMALL_FLASH_DEVICE
  can_config.charger = readIf("CHGCOMM");
#endif  // SMALL_FLASH_DEVICE
  can_config.shunt = readIf("SHUNTCOMM");

  equipment_stop_behavior = (STOP_BUTTON_BEHAVIOR)settings.getUInt("EQSTOP", (int)STOP_BUTTON_BEHAVIOR::NOT_CONNECTED);
  user_selected_second_battery = settings.getBool("DBLBTR", false);
  user_selected_triple_battery = settings.getBool("TRIBTR", false);
  datalayer.battery_settings.parallel_headroom_tracking = settings.getBool("PARHEADROOM", false);
  contactor_control_enabled = settings.getBool("CNTCTRL", false);
  inverter_low_pass_filter = settings.getBool("LOWPASSFILTER", false);
  charge_taper_soc = settings.getBool("CHGTAPERSOC", false);
  charge_taper_band_pptt = 10000 - (settings.getUInt("CHGTAPERSTART", 95) *
                                    100);  // Stored as start SOC in whole percent, used as band in pptt
  charge_taper_floor_W = settings.getUInt("CHGTAPERFLOOR", 400);
  contactor_control_inverted_logic = settings.getBool("NCCONTACTOR", false);
  precharge_time_ms = settings.getUInt("PRECHGMS", 100);
  contactor_control_enabled_double_battery = settings.getBool("CNTCTRLDBL", false);
  contactor_control_enabled_triple_battery = settings.getBool("CNTCTRLTRI", false);
  pwm_contactor_control = settings.getBool("PWMCNTCTRL", false);
  pwm_frequency = settings.getUInt("PWMFREQ", 20000);
  pwm_hold_duty = settings.getUInt("PWMHOLD", 250);
  periodic_bms_reset = settings.getBool("PERBMSRESET", false);
  // Firmware versions before the reset interval was configurable only stored the enable flag,
  // so an upgraded installation has no PERBMSRESETH key at all. Fall back to the previous
  // hardcoded 24h behaviour, and treat any value we don't offer in the UI the same way.
  periodic_bms_reset_interval_h = settings.getUInt("PERBMSRESETH", 24);
  if (periodic_bms_reset_interval_h != 24 && periodic_bms_reset_interval_h != 48) {
    periodic_bms_reset_interval_h = 24;
  }
  periodic_bms_reset_defer_low_soc = settings.getBool("PERBMSDEFSOC", false);
  periodic_bms_reset_skip_balancing = settings.getBool("PERBMSSKIPBAL", false);
#ifdef HW_UNIFIED_S3
  // On unless switched off. Without an inverter_off_grid port there is nothing for it to act on.
  inverter_off_grid_keep_battery = settings.getBool("OFFGRIDSKIP", true);
#endif  // HW_UNIFIED_S3
  remote_bms_reset = settings.getBool("REMBMSRESET", false);
  datalayer.system.info.CPU_measurement_enabled = settings.getBool("MEASURECPUTEMP", false);
  datalayer.system.info.CPU_temperature_calibration_offset = settings.getInt("CPUTEMPOFFSET", 0);
#ifdef HW_LILYGO2CAN
  user_selected_gpioopt1 = (GPIOOPT1)settings.getUInt("GPIOOPT1", 0);
#endif
#ifdef HW_LILYGO
  user_selected_gpioopt2 = (GPIOOPT2)settings.getUInt("GPIOOPT2", 0);
  user_selected_gpioopt3 = (GPIOOPT3)settings.getUInt("GPIOOPT3", 0);
  user_selected_gpioopt4 = (GPIOOPT4)settings.getUInt("GPIOOPT4", 0);
#endif
#ifdef HW_STARK
  user_selected_gpioopt5 = (GPIOOPT5)settings.getUInt("GPIOOPT5", 0);
#endif
#ifdef HW_WAVESHARE
  user_selected_gpioopt6 = (GPIOOPT6)settings.getUInt("GPIOOPT6", 0);
#endif

  precharge_control_enabled = settings.getBool("EXTPRECHARGE", false);
  precharge_inverter_normally_open_contactor = settings.getBool("NOINVDISC", false);
  precharge_max_precharge_time_before_fault = settings.getUInt("MAXPRETIME", 15000);
  Precharge_max_PWM_Freq = settings.getUInt("MAXPREFREQ", 34000);

#ifdef HW_UNIFIED_S3
  // The settings page hides a setting the board config gives no port to, and keeps its
  // saved value for when the port comes back. Until then the value is ignored, rather
  // than starting a feature that can only fail for want of its pins.
  if (!board_config.has_equipment_stop()) {
    equipment_stop_behavior = STOP_BUTTON_BEHAVIOR::NOT_CONNECTED;
  }
  contactor_control_enabled = contactor_control_enabled && board_config.has_contactors();
  contactor_control_enabled_double_battery =
      contactor_control_enabled_double_battery && board_config.has_second_battery_contactors();
  contactor_control_enabled_triple_battery =
      contactor_control_enabled_triple_battery && board_config.has_third_battery_contactors();
  periodic_bms_reset = periodic_bms_reset && board_config.has_bms_power();
  remote_bms_reset = remote_bms_reset && board_config.has_bms_power();
  precharge_control_enabled = precharge_control_enabled && board_config.has_precharge_control();
  // On unless switched off. Without a powersupply_bat_low port it has nothing to act on.
  psu_pause_on_battery_low = settings.getBool("PSUPAUSE", true);
#endif

  datalayer.system.info.performance_measurement_active = settings.getBool("PERFPROFILE", false);
  datalayer.system.info.CAN_usb_logging_active = settings.getBool("CANLOGUSB", false);
  datalayer.system.info.usb_logging_active = settings.getBool("USBENABLED", false);
  datalayer.system.info.web_logging_active = settings.getBool("WEBENABLED", false);
#ifdef SDCARD
  datalayer.system.info.CAN_SD_logging_active = settings.getBool("CANLOGSD", false);
  datalayer.system.info.SD_logging_active = settings.getBool("SDLOGENABLED", false);
#endif  // SDCARD
  datalayer.system.info.syslog_logging_active = settings.getBool("SYSLOGEN", false);
  syslog_ip = settings.getString("SYSLOGIP").c_str();
  syslog_port = settings.getUInt("SYSLOGPORT", 514);
  syslog_facility = settings.getUInt("SYSLOGFAC", 1);
  datalayer.battery.status.led_mode = (led_mode_enum)settings.getUInt("LEDMODE", false);

  //Some early integrations need manually set allowed charge/discharge power
  datalayer.battery.status.override_charge_power_W = settings.getUInt("CHGPOWER", 1000);
  datalayer.battery.status.override_discharge_power_W = settings.getUInt("DCHGPOWER", 1000);
  // Battery 2/3 reuse battery 1's manual power settings: battery_aggregate.cpp's
  // update_aggregate_limits() caps the combined system's max charge/discharge power to whichever
  // battery reports less, so leaving these at their unset default of 0 would silently zero out the
  // whole system for double/triple-battery setups using the same "estimated power" integrations as
  // above.
  datalayer.battery2.status.override_charge_power_W = settings.getUInt("CHGPOWER", 1000);
  datalayer.battery2.status.override_discharge_power_W = settings.getUInt("DCHGPOWER", 1000);
  datalayer.battery3.status.override_charge_power_W = settings.getUInt("CHGPOWER", 1000);
  datalayer.battery3.status.override_discharge_power_W = settings.getUInt("DCHGPOWER", 1000);

  // WIFI AP is enabled by default unless disabled in the settings
  wifiap_enabled = settings.getBool("WIFIAPENABLED", true);
  wifi_channel = settings.getUInt("WIFICHANNEL", 0);
  passwordAP = settings.getString("APPASSWORD", DEFAULT_AP_PASSWORD).c_str();
  espnow_enabled = settings.getBool("ESPNOWENABLED", false);
  espnow_peer_macs = settings.getString("ESPNOWMACS").c_str();
  mqtt_enabled = settings.getBool("MQTTENABLED", false);
  // Capped, so a value saved before the range was narrowed is taken into use within it.
  mqtt_timeout_ms = mqtt_clamp_timeout_ms(settings.getUInt("MQTTTIMEOUT", 2000));
  mqtt_publish_interval_ms = settings.getUInt("MQTTPUBLISHMS", 5000);
  ha_autodiscovery_enabled = settings.getBool("HADISC", false);
  // Publish after a firmware update when asked to: the configs carry sw_version and can
  // gain or change entities between releases, and nothing else ever republishes them. A
  // device with no stored signature reads back 0, which never matches a real one, so the
  // first boot after enabling this establishes the baseline.
  if (settings.getBool("HADISCFWU", false) && settings.getUInt("HADISCFW", 0) != mqtt_firmware_signature()) {
    ha_autodiscovery_enabled = true;
  }
  ha_autodiscovery_topic = settings.getString("HADISCTOPIC", "homeassistant").c_str();
  mqtt_transmit_all_cellvoltages = settings.getBool("MQTTCELLV", false);
  mqtt_publish_heap_metrics = settings.getBool("MQTTHEAP", false);
  custom_hostname = settings.getString("HOSTNAME").c_str();

  migrate_static_ip_settings(settings);
  wifi_static_IP_enabled = settings.getBool("STATICIP", false);
  wifi_static_local_IP = settings.getIP("LOCALIP");
  wifi_static_gateway = settings.getIP("GATEWAY");
  wifi_static_subnet = settings.getIP("SUBNET");
  wifi_static_dns = settings.getIP("DNS");
  // The clock NTP sets stays UTC, so no timezone or DST setting goes next to it: that is for the UI
  ntp_server = settings.getString("NTPSERVER").c_str();

  mqtt_server = settings.getString("MQTTSERVER").c_str();
  mqtt_port = settings.getUInt("MQTTPORT", 1883);
  mqtt_user = settings.getString("MQTTUSER").c_str();
  mqtt_password = settings.getString("MQTTPASSWORD").c_str();

#ifndef SMALL_FLASH_DEVICE
  // CHAdeMO CT Clamp settings
  ct_clamp_offset_mV = settings.getString("CTOFFSET", "-1.0").toFloat();
  ct_clamp_nominal_voltage_dV = settings.getUInt("CTVNOM", 40);
  ct_clamp_nominal_current_A = settings.getUInt("CTANOM", 100);
  ct_clamp_pin_atten = (adc_attenuation_enum)settings.getUInt("CTATTEN", 3);
  ct_invert_current = settings.getBool("CTINVERT", false);

  // QNHCK2-16 current sensor. Anything that is not one of its models, or a zero point it cannot
  // have, falls back to the defaults. The zero point is only stored once calibrated away from
  // the nominal 1.65 V.
  temp = settings.getUInt("QNHIPN", QNHCK_DEFAULT_RATED_CURRENT_A);
  qnhck_rated_current_A = qnhck_is_model(QNHCK_RATED_CURRENTS, temp) ? temp : QNHCK_DEFAULT_RATED_CURRENT_A;
  temp = settings.getUInt("QNHVO", QNHCK_DEFAULT_RATED_OUTPUT_MV);
  qnhck_rated_output_mV = qnhck_is_model(QNHCK_RATED_OUTPUTS, temp) ? temp : QNHCK_DEFAULT_RATED_OUTPUT_MV;
  temp = settings.getUInt("QNHZERO", QNHCK_NOMINAL_ZERO_MV);
  qnhck_zero_mV = qnhck_zero_plausible(temp) ? temp : QNHCK_NOMINAL_ZERO_MV;
  // Only the off state of the automatic calibration is ever stored
  qnhck_auto_calibration = settings.getBool("QNHAUTOCAL", true);
  // The zero point's temperature drift, within what the setting allows. Only stored when not 0.
  int32_t tempco = settings.getInt("QNHTC", 0);
  if (tempco > QNHCK_MAX_TEMPCO_UV_PER_C || tempco < -QNHCK_MAX_TEMPCO_UV_PER_C) {
    tempco = 0;
  }
  qnhck_zero_tempco_uV_per_C = (int16_t)tempco;
#endif  // SMALL_FLASH_DEVICE

  datalayer_extended.bydAtto3.auto_calibrate_soc_drift_percent =
      constrain(settings.getUInt("BYDAUTOCALDRIFT", 5), 1u, 20u);
  datalayer_extended.bydAtto3.auto_calibrate_soc_enabled = settings.getBool("BYDAUTOCALEN", true);
  datalayer_extended.bydAtto3_2.auto_calibrate_soc_drift_percent =
      constrain(settings.getUInt("BYDAUTOCALDRFT2", 5), 1u, 20u);
  datalayer_extended.bydAtto3_2.auto_calibrate_soc_enabled = settings.getBool("BYDAUTOCALEN2", true);
  // One isolation-monitor setting for both batteries
  datalayer_extended.bydAtto3.keep_iso_disabled = settings.getBool("BYDKEEPISOOFF", true);
  datalayer_extended.bydAtto3_2.keep_iso_disabled = datalayer_extended.bydAtto3.keep_iso_disabled;
  // Native termination is primary-battery only: inverter charge limits come from battery 1 alone,
  // so a secondary termination could not stop a parallel bank.
  datalayer_extended.bydAtto3.native_termination_enabled = settings.getBool("BYDNATTERM", true);
  datalayer_extended.bydAtto3.balancing_enabled = settings.getBool("BYDBALEN", false);
  datalayer_extended.bydAtto3.balancing_hold_minutes = constrain(settings.getUInt("BYDBALMIN", 30), 1u, 1440u);
  datalayer_extended.bydAtto3.balance_timer_auto_read = settings.getBool("BYDBALAUTO", false);
  datalayer_extended.bydAtto3_2.balance_timer_auto_read = settings.getBool("BYDBALAUTO2", false);
  datalayer_extended.bydAtto3.full_charge_every_days = settings.getUInt("BYDFCDAYS", 0);
}

void clear_wifi_sta_settings() {
  BatteryEmulatorSettingsStore settings;
  settings.saveString("SSID", "");
  settings.saveString("PASSWORD", "");
  settings.saveUInt("WIFICHANNEL", 0);
  settings.saveBool("STATICIP", false);
  // Force the AP on so the device is reachable after the STA settings are cleared,
  // overriding a user preference that may have disabled it:
  settings.saveBool("WIFIAPENABLED", true);
  // Clear the static IP settings (STATICIP=false already disables their use):
  for (auto key : STATIC_IP_KEYS) {
    settings.saveString(key, "");
  }
}

void load_tesla_lfp_balancing_settings(BatteryEmulatorSettingsStore& settings) {
  user_selected_tesla_lfp_balancing_soc100 = settings.getBool("TESLABAL100", false);
  user_selected_tesla_lfp_balancing_resume = settings.getBool("TESLABALRES", false);
  user_selected_tesla_lfp_balancing_delta_mV = constrain((int32_t)settings.getUInt("TESLABALMV", 10), 5, 50);
  user_selected_tesla_lfp_balancing_hours = constrain((int32_t)settings.getUInt("TESLABALHOURS", 0), 0, 72);
}

void store_settings_tesla_lfp_balancing_rearm() {
  BatteryEmulatorSettingsStore settings(false);
  settings.saveUInt("TESLABALREARM", tesla_lfp_balancing_rearm);
}

void store_settings_tesla_lfp_balancing_history() {
  const TeslaLfpBalancingHistory& history = tesla_lfp_balancing_history;
  BatteryEmulatorSettingsStore settings(false);
  settings.saveUInt("TESLABALCHECK", history.check_utc_s);
  settings.saveUInt("TESLABALRESULT", (uint32_t)history.result);
  settings.saveUInt("TESLABALRUN", history.run_end_utc_s);
  settings.saveUInt("TESLABALRUNMV", (uint32_t)history.run_start_mV << 16 | history.run_end_mV);
}

void store_settings_equipment_stop() {
  BatteryEmulatorSettingsStore settings(false);
  settings.saveBool("EQUIPMENT_STOP", datalayer.system.info.equipment_stop_active);
}

void store_settings_inverter_watchdog() {
  if (!inverter_modbus_watchdog_changed) {
    return;
  }
  inverter_modbus_watchdog_changed = false;
  BatteryEmulatorSettingsStore settings(false);
  // Never write a value NVM already holds. saveUInt() skips an unchanged key on its own, but it
  // writes when the key is missing, which would put the default into flash the first time an
  // inverter declares it.
  if (settings.getUInt("INVWDTMO", MODBUS_INV_WATCHDOG_DEFAULT_S) != inverter_modbus_watchdog_timeout_s) {
    settings.saveUInt("INVWDTMO", inverter_modbus_watchdog_timeout_s);
  }
}

// Erase RF PHY calibration data (the "phy" NVS namespace — untouched by
// clearAll(), which only clears our own settings namespace). A full RF
// calibration runs on the next boot (~100 ms extra WiFi/RF init).
void erase_phy_cal_data() {
  esp_err_t err = esp_phy_erase_cal_data_in_nvs();
  if (err == ESP_OK) {
    logging.println("RF PHY calibration data erased, full RF calibration will run on next boot.");
  } else {
    logging.printf("RF PHY calibration data erase failed (err %d)\n", err);
  }
}

void store_settings() {
  //  ATTENTION ! The maximum length for settings keys is 15 characters
  BatteryEmulatorSettingsStore settings(false);

  settings.saveUInt("BATTERY_WH_MAX", datalayer.battery.info.total_capacity_Wh);
  settings.saveBool("USE_SCALED_SOC", datalayer.battery_settings.soc_scaling_active);
  // The saved window, not the one in use: that may hold an MQTT SET_SCALESOC value, which must
  // not outlive a reboot just because some other setting was saved meanwhile
  settings.saveUInt("MAXPERCENTAGE", datalayer.battery_settings.user_set_max_percentage / 10);
  settings.saveInt("MINPERCENTAGE", datalayer.battery_settings.user_set_min_percentage / 10);
  settings.saveUInt("MAXCHARGEAMP", datalayer.battery_settings.max_user_set_charge_dA);
  settings.saveUInt("MAXDISCHARGEAMP", datalayer.battery_settings.max_user_set_discharge_dA);
  settings.saveBool("USEVOLTLIMITS", datalayer.battery_settings.user_set_voltage_limits_active);
  settings.saveUInt("TARGETCHVOLT", datalayer.battery_settings.max_user_set_charge_voltage_dV);
  settings.saveUInt("TARGETDISCHVOLT", datalayer.battery_settings.max_user_set_discharge_voltage_dV);
  settings.saveUInt("BMSRESETDUR", datalayer.battery_settings.user_set_bms_reset_duration_ms);
  settings.saveUInt("BYDAUTOCALDRIFT", datalayer_extended.bydAtto3.auto_calibrate_soc_drift_percent);
  settings.saveBool("BYDAUTOCALEN", datalayer_extended.bydAtto3.auto_calibrate_soc_enabled);
  settings.saveBool("BYDKEEPISOOFF", datalayer_extended.bydAtto3.keep_iso_disabled);
  settings.saveUInt("BYDAUTOCALDRFT2", datalayer_extended.bydAtto3_2.auto_calibrate_soc_drift_percent);
  settings.saveBool("BYDAUTOCALEN2", datalayer_extended.bydAtto3_2.auto_calibrate_soc_enabled);
  settings.saveBool("BYDNATTERM", datalayer_extended.bydAtto3.native_termination_enabled);
  settings.saveBool("BYDBALEN", datalayer_extended.bydAtto3.balancing_enabled);
  settings.saveUInt("BYDBALMIN", datalayer_extended.bydAtto3.balancing_hold_minutes);
  settings.saveBool("BYDBALAUTO", datalayer_extended.bydAtto3.balance_timer_auto_read);
  settings.saveBool("BYDBALAUTO2", datalayer_extended.bydAtto3_2.balance_timer_auto_read);
  settings.saveUInt("BYDFCDAYS", datalayer_extended.bydAtto3.full_charge_every_days);
}
