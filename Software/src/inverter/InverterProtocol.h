#ifndef INVERTER_PROTOCOL_H
#define INVERTER_PROTOCOL_H

#include <vector>

enum class InverterProtocolType {
  None = 0,
  AforeCan = 1,
  BydCan = 2,
  BydModbus = 3,
  FerroampCan = 4,
  Foxess = 5,
  GrowattHv = 6,
  GrowattLv = 7,
  GrowattWit = 8,
  Kostal = 9,
  Pylon = 10,
  PylonLv = 11,
  Schneider = 12,
  SmaBydH = 14,
  SmaLv = 15,
  SmaBydHvs = 16,
  Sofar = 17,
  Solax = 18,
  Solxpow = 19,
  SolArkLv = 20,
  Sungrow = 21,
  VCU = 22,
  PylonLV485 = 23,
  SmaSBSByd = 24,
  FoxessEp = 25,
#ifndef SMALL_FLASH_DEVICE
  //As of 2027, all new protocols are feature gated from the small flash devices
  DeyeBOS = 26,
  GivEnergyLV485 = 27,
#endif
  InterUnitNode = 28,  // This node acts as a battery Node in a multi-unit setup
  Highest
};

extern InverterProtocolType user_selected_inverter_protocol;

extern std::vector<InverterProtocolType> supported_inverter_protocols();
extern const char* name_for_inverter_type(InverterProtocolType type);
// Whether an inverter protocol talks over the RS485 transceiver - RS485 framing
// or Modbus RTU - rather than CAN, without constructing it.
extern bool inverter_type_uses_rs485(InverterProtocolType type);
// True for the protocols whose provides_shunt() returns true. Lets the web UI decide whether to
// offer "Using inverter values" for the inverter picked in the form, without instantiating it.
extern bool inverter_type_provides_shunt(InverterProtocolType type);

enum class InverterInterfaceType { Can, Rs485, Modbus };

// The abstract base class for all inverter protocols
class InverterProtocol {
 public:
  virtual const char* name() = 0;
  virtual bool setup() { return true; }
  virtual const char* interface_name() = 0;
  virtual InverterInterfaceType interface_type() = 0;

  // This function maps all the values fetched from battery to the correct battery emulator data structures
  virtual void update_values() = 0;

  // If true, this inverter supports a signal to control contactor (allows_contactor_closing)
  virtual bool controls_contactor() { return false; }

  virtual bool allows_contactor_closing() { return false; }

  virtual bool supports_battery_id() { return false; }

  // An override returning true must also be listed in inverter_type_provides_shunt().
  virtual bool provides_shunt() { return false; }
  virtual void enable_shunt() {}

  // Some inverters are slow to boot; suppress the CAN-missing fault during a startup grace window.
  virtual bool needs_can_startup_grace() { return false; }
};

extern InverterProtocol* inverter;

#endif
