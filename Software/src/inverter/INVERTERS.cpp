#include "INVERTERS.h"
#include <type_traits>

//As of 2027, all new protocols are feature gated from the small flash devices
//Add new integrations here
#ifndef SMALL_FLASH_DEVICE
#include "DEYE-BOS-CAN.h"
#include "GIVENERGY-LV-RS485.h"
#endif

//Do not add new integrations below
#include "AFORE-CAN.h"
#include "BYD-CAN.h"
#include "FERROAMP-CAN.h"
#include "FOXESS-CAN.h"
#include "FOXESS-EP-CAN.h"
#include "FRONIUS-MODBUS-V1.h"
#include "FRONIUS-MODBUS-V2.h"
#include "GROWATT-HV-CAN.h"
#include "GROWATT-LV-CAN.h"
#include "GROWATT-WIT-CAN.h"
#include "KOSTAL-RS485.h"
#include "PYLON-CAN.h"
#include "PYLON-LV-CAN.h"
#include "PYLON-LV-RS485.h"
#include "SCHNEIDER-CAN.h"
#include "SMA-BYD-H-CAN.h"
#include "SMA-BYD-HVS-CAN.h"
#include "SMA-LV-CAN.h"
#include "SMA-SBS-BYD-CAN.h"
#include "SOFAR-CAN.h"
#include "SOL-ARK-LV-CAN.h"
#include "SOLAX-CAN.h"
#include "SOLXPOW-CAN.h"
#include "SUNGROW-CAN.h"
#include "VCU-CAN.h"

InverterProtocol* inverter = nullptr;

InverterProtocolType user_selected_inverter_protocol = InverterProtocolType::BydModbus;

// Some user-configurable settings that can be used by inverters. These
// inverters should use sensible defaults if the corresponding user_selected
// value is zero.
uint16_t user_selected_pylon_send = 0;
uint16_t user_selected_inverter_cells = 0;
uint16_t user_selected_inverter_modules = 0;
uint16_t user_selected_inverter_cells_per_module = 0;
uint16_t user_selected_inverter_voltage_level = 0;
uint16_t user_selected_inverter_ah_capacity = 0;
uint16_t user_selected_inverter_battery_type = 0;
uint16_t user_selected_inverter_sungrow_type = 0;
uint16_t user_selected_inverter_foxess_type = 0;
uint16_t user_selected_inverter_foxess_subtype = 0;
uint16_t user_selected_inverter_foxess_modules = 0;
uint16_t user_selected_inverter_pylon_type = 0;
inverter_contactor_mode_enum user_selected_inverter_contactor_mode = inverter_contactor_mode_enum::NoWorkaround;
bool user_selected_inverter_long_CAN_timeout = false;
bool user_selected_pylon_30koffset = false;
bool user_selected_pylon_invert_byteorder = false;
bool user_selected_inverter_deye_workaround = false;
bool user_selected_primo_gen24 =
    false;  //Used by BYD-Modbus (Fronius Primo Gen24) inverters to determine if we should cap voltage to 450V or not
bool user_selected_fronius_iso_check =
    false;  //Used by Fronius Generic Storage: should the inverter include the battery in its insulation test?

bool inverter_low_pass_filter = false;  //Should the charge/discharge limits be filtered with a low pass filter?

bool charge_taper_soc = false;  //Should the charge power limit be tapered based on scaled SOC near full?
uint16_t charge_taper_band_pptt =
    500;  //Taper band in pptt. 500 = taper starts at 95.00% scaled SOC, reaching 0W at 100.00%
uint16_t charge_taper_floor_W =
    0;  //Minimum charge power in W held during tapering until 100.00% scaled SOC. 0 = disabled, taper goes linearly to 0W

uint32_t inverter_modbus_watchdog_timeout_s = MODBUS_INV_WATCHDOG_DEFAULT_S;
bool inverter_modbus_watchdog_changed = false;
bool user_selected_accept_inverter_reboot = false;
#ifndef SMALL_FLASH_DEVICE
std::string user_selected_givenergy_lv_serial;  //Battery serial for GivEnergy LV to report. Empty = the default
#endif                                          // SMALL_FLASH_DEVICE

std::vector<InverterProtocolType> supported_inverter_protocols() {
  std::vector<InverterProtocolType> types;

  for (int i = 0; i < (int)InverterProtocolType::Highest; i++) {
    types.push_back((InverterProtocolType)i);
  }

  return types;
}

bool inverter_type_uses_rs485(InverterProtocolType type) {
  // Every protocol not listed here is a CanInverterProtocol. Add a new RS485 or
  // Modbus protocol here, or the settings page will hide the interface it needs.
  switch (type) {
    case InverterProtocolType::BydModbus:
    case InverterProtocolType::FroniusGenericStorage:
    case InverterProtocolType::Kostal:
    case InverterProtocolType::PylonLV485:
#ifndef SMALL_FLASH_DEVICE
    case InverterProtocolType::GivEnergyLV485:
#endif
      return true;
    default:
      return false;
  }
}
static_assert(std::is_base_of<ModbusInverterProtocol, BydModbusInverter>::value,
              "inverter_type_uses_rs485() lists BydModbus, which no longer derives from ModbusInverterProtocol");
static_assert(std::is_base_of<ModbusInverterProtocol, FroniusGenericStorageInverter>::value,
              "inverter_type_uses_rs485() lists FroniusGenericStorage, which no longer derives from "
              "ModbusInverterProtocol");
static_assert(std::is_base_of<Rs485InverterProtocol, KostalInverterProtocol>::value,
              "inverter_type_uses_rs485() lists Kostal, which no longer derives from Rs485InverterProtocol");
static_assert(std::is_base_of<Rs485InverterProtocol, PylonLV485InverterProtocol>::value,
              "inverter_type_uses_rs485() lists PylonLV485, which no longer derives from Rs485InverterProtocol");
#ifndef SMALL_FLASH_DEVICE
static_assert(std::is_base_of<Rs485InverterProtocol, GivEnergyLvRs485Inverter>::value,
              "inverter_type_uses_rs485() lists GivEnergyLV485, which no longer derives from Rs485InverterProtocol");
#endif

extern const char* name_for_inverter_type(InverterProtocolType type) {
  switch (type) {
    case InverterProtocolType::None:
      return "None";

      //As of 2027, all new protocols are feature gated from the small flash devices
#ifndef SMALL_FLASH_DEVICE
    //Add new integrations here:
    case InverterProtocolType::DeyeBOS:
      return DeyeBOSInverter::Name;

    case InverterProtocolType::GivEnergyLV485:
      return GivEnergyLvRs485Inverter::Name;
#endif

    case InverterProtocolType::AforeCan:
      return AforeCanInverter::Name;

    case InverterProtocolType::BydCan:
      return BydCanInverter::Name;

    case InverterProtocolType::BydModbus:
      return BydModbusInverter::Name;

    case InverterProtocolType::FerroampCan:
      return FerroampCanInverter::Name;

    case InverterProtocolType::Foxess:
      return FoxessCanInverter::Name;

    case InverterProtocolType::FoxessEp:
      return FoxessEpCanInverter::Name;

    case InverterProtocolType::FroniusGenericStorage:
      return FroniusGenericStorageInverter::Name;

    case InverterProtocolType::GrowattHv:
      return GrowattHvInverter::Name;

    case InverterProtocolType::GrowattLv:
      return GrowattLvInverter::Name;

    case InverterProtocolType::GrowattWit:
      return GrowattWitInverter::Name;

    case InverterProtocolType::Kostal:
      return KostalInverterProtocol::Name;

    case InverterProtocolType::Pylon:
      return PylonInverter::Name;

    case InverterProtocolType::PylonLv:
      return PylonLvInverter::Name;

    case InverterProtocolType::PylonLV485:
      return PylonLV485InverterProtocol::Name;

    case InverterProtocolType::Schneider:
      return SchneiderInverter::Name;

    case InverterProtocolType::SmaBydH:
      return SmaBydHInverter::Name;

    case InverterProtocolType::SmaLv:
      return SmaLvInverter::Name;

    case InverterProtocolType::SmaBydHvs:
      return SmaBydHvsInverter::Name;

    case InverterProtocolType::SmaSBSByd:
      return SmaSBSBydHvsInverter::Name;

    case InverterProtocolType::Sofar:
      return SofarInverter::Name;

    case InverterProtocolType::Solax:
      return SolaxInverter::Name;

    case InverterProtocolType::Solxpow:
      return SolxpowInverter::Name;

    case InverterProtocolType::SolArkLv:
      return SolArkLvInverter::Name;

    case InverterProtocolType::Sungrow:
      return SungrowInverter::Name;

    case InverterProtocolType::VCU:
      return VCUInverter::Name;

    case InverterProtocolType::Highest:
      return "None";
  }
  return nullptr;
}

// Must match the provides_shunt() overrides of the inverter classes.
bool inverter_type_provides_shunt(InverterProtocolType type) {
  switch (type) {
    case InverterProtocolType::BydCan:
      return true;
    default:
      return false;
  }
}

bool setup_inverter() {
  if (inverter) {
    return true;
  }

  switch (user_selected_inverter_protocol) {

    //As of 2027, all new protocols are feature gated from the small flash devices
#ifndef SMALL_FLASH_DEVICE
    //Add new integrations here:
    case InverterProtocolType::DeyeBOS:
      inverter = new DeyeBOSInverter();
      break;

    case InverterProtocolType::GivEnergyLV485:
      inverter = new GivEnergyLvRs485Inverter();
      break;
#endif

    case InverterProtocolType::AforeCan:
      inverter = new AforeCanInverter();
      break;

    case InverterProtocolType::BydCan:
      inverter = new BydCanInverter();
      break;

    case InverterProtocolType::BydModbus:
      inverter = new BydModbusInverter();
      break;

    case InverterProtocolType::FerroampCan:
      inverter = new FerroampCanInverter();
      break;

    case InverterProtocolType::Foxess:
      inverter = new FoxessCanInverter();
      break;

    case InverterProtocolType::FoxessEp:
      inverter = new FoxessEpCanInverter();
      break;

    case InverterProtocolType::FroniusGenericStorage:
      inverter = new FroniusGenericStorageInverter();
      break;

    case InverterProtocolType::GrowattHv:
      inverter = new GrowattHvInverter();
      break;

    case InverterProtocolType::GrowattLv:
      inverter = new GrowattLvInverter();
      break;

    case InverterProtocolType::GrowattWit:
      inverter = new GrowattWitInverter();
      break;

    case InverterProtocolType::Kostal:
      inverter = new KostalInverterProtocol();
      break;

    case InverterProtocolType::Pylon:
      inverter = new PylonInverter();
      break;

    case InverterProtocolType::PylonLv:
      inverter = new PylonLvInverter();
      break;

    case InverterProtocolType::PylonLV485:
      inverter = new PylonLV485InverterProtocol();
      break;

    case InverterProtocolType::Schneider:
      inverter = new SchneiderInverter();
      break;

    case InverterProtocolType::SmaBydH:
      inverter = new SmaBydHInverter();
      break;

    case InverterProtocolType::SmaSBSByd:
      inverter = new SmaSBSBydHvsInverter();
      break;

    case InverterProtocolType::SmaLv:
      inverter = new SmaLvInverter();
      break;

    case InverterProtocolType::SmaBydHvs:
      inverter = new SmaBydHvsInverter();
      break;

    case InverterProtocolType::Sofar:
      inverter = new SofarInverter();
      break;

    case InverterProtocolType::Solax:
      inverter = new SolaxInverter();
      break;

    case InverterProtocolType::Solxpow:
      inverter = new SolxpowInverter();
      break;

    case InverterProtocolType::SolArkLv:
      inverter = new SolArkLvInverter();
      break;

    case InverterProtocolType::Sungrow:
      inverter = new SungrowInverter();
      break;

    case InverterProtocolType::VCU:
      inverter = new VCUInverter();
      break;

    case InverterProtocolType::None:
      return true;
    case InverterProtocolType::Highest:
    default:
      inverter = nullptr;  // Or handle as error
      break;
  }

  if (inverter) {
    return inverter->setup();
  }

  return false;
}
