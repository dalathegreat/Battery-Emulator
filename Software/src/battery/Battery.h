#ifndef BATTERY_H
#define BATTERY_H

#include <vector>
#include "../../src/devboard/utils/types.h"
#include "../../src/devboard/webserver/BatteryHtmlRenderer.h"

enum class BatteryType {
  None = 0,
  BmwI3 = 2,
  BmwIX = 3,
  BoltAmpera = 4,
  BydAtto3 = 5,
  CellPowerBms = 6,
  Chademo = 7,
  CmfaEv = 8,
  Foxess = 9,
  GeelyGeometryC = 10,
  OrionBms = 11,
  Sono = 12,
  StellantisEcmp = 13,
  ImievCZeroIon = 14,
  JaguarIpace = 15,
  KiaEGmp = 16,
  KiaHyundai64 = 17,
  KiaHyundaiHybrid = 18,
  Meb = 19,
  Mg5 = 20,
  NissanLeaf = 21,
  Pylon = 22,
  DalyBms = 23,
  RjxzsBms = 24,
  RangeRoverPhev = 25,
  RenaultKangoo = 26,
  RenaultTwizy = 27,
  RenaultZoe1 = 28,
  RenaultZoe2 = 29,
  SantaFePhev = 30,
  SimpBms = 31,
  TeslaModel3Y = 32,
  TeslaModelSX = 33,
  TestFake = 34,
  VolvoSpa = 35,
  VolvoSpaHybrid = 36,
  MgGen1 = 37,
  SamsungSdiLv = 38,
  HyundaiIoniq28 = 39,
  Kia64FD = 40,
  RelionBattery = 41,
  RivianBattery = 42,
  BmwPhev = 43,
  FordMachE = 44,
  CmpSmartCar = 45,
  ThinkCity = 47,
  TeslaLegacy = 48,
  GrowattHvArk = 49,
  GeelySea = 50,
  ThunderstruckBMS = 51,
  EnnoidBMS = 52,
  StellantisSmallWide4x4 = 53,
  ChargebyteCCSBattery = 54,
  VAGMqbEvo = 55,
  Akasol = 56,
  GrowattLv = 57,
  StellantisProOne = 58,
  BYDBatteryBoxPremium = 59,
  StellantisEcmpV2 = 60,
  FiskerOcean = 61,
  Fiat500e = 62,
  InterUnitController = 63,  // This node acts as Controller in a multi-unit setup
  Highest
};

extern std::vector<BatteryType> supported_battery_types();
extern const char* name_for_battery_type(BatteryType type);
// Whether a battery talks RS485 rather than CAN, without constructing it - the
// constructors register transmitters and receivers, so probing one is not free.
// The settings page uses this to offer only interfaces the battery can use.
extern bool battery_type_uses_rs485(BatteryType type);
extern const char* name_for_chemistry(battery_chemistry_enum chem);
extern const char* name_for_comm_interface(comm_interface comm);

extern BatteryType user_selected_battery_type;
extern bool user_selected_second_battery;
extern bool user_selected_triple_battery;

extern battery_chemistry_enum user_selected_battery_chemistry;

// Abstract base class for next-generation battery implementations.
// Defines the interface to call battery specific functionality.
class Battery {
 public:
  virtual void setup(void) = 0;
  virtual void update_values() = 0;

  // The name of the comm interface the battery is using.
  virtual const char* interface_name() = 0;

  // These are commands from external I/O (UI, MQTT etc.)
  // Override in battery if it supports them. Otherwise they are NOP.

  /* True for battery types where the SOC-based charge power taper is
     mandatory: the taper cannot be disabled and the start SOC is restricted
     to 50-85%. Enforced at boot and reflected in the settings UI. */
  virtual bool mandatory_charge_taper() { return false; }

  virtual bool supports_clear_isolation() { return false; }
  virtual bool supports_reset_BMS() { return false; }
  virtual bool supports_reset_SOC() { return false; }
  virtual bool supports_reset_crash() { return false; }
  virtual bool supports_reset_NVROL() { return false; }
  virtual bool supports_reset_DTC() { return false; }
  virtual bool supports_read_DTC() { return false; }
#ifndef SMALL_FLASH_DEVICE
  virtual bool supports_reset_SOH() { return false; }
#endif
  virtual bool supports_reset_BECM() { return false; }
  virtual bool supports_calibrate_SOC() { return false; }
  virtual bool supports_contactor_close() { return false; }
  virtual bool supports_contactor_reset() { return false; }
  /* True if the driver closes the pack's contactors (over CAN) only while pack_may_close_contactors()
     holds, opens them when it no longer does, and reports the resulting state with
     report_pack_contactor_state(). A battery node without GPIO contactor control needs this, so the
     controller decides when the pack joins the shared DC bus. Declare it only once both halves are
     in place. */
  virtual bool reports_contactor_state() { return false; }
  virtual bool supports_manual_balancing() { return false; }
  virtual bool supports_real_BMS_status() { return false; }
  virtual bool supports_toggle_SOC_method() { return false; }
  virtual bool supports_energy_saving_mode_reset() { return false; }
  virtual bool supports_factory_mode_method() { return false; }
#ifndef SMALL_FLASH_DEVICE
  virtual bool supports_chademo_restart() { return false; }
  virtual bool supports_chademo_stop() { return false; }
#endif  // SMALL_FLASH_DEVICE
  virtual bool supports_balancing() { return false; }
  virtual bool is_balancing_active() { return false; }
  virtual const char* get_balancing_state_string() { return nullptr; }
  // Like supports_balancing(), but renders independent Start and Stop buttons that are BOTH always
  // visible (instead of a single toggle). Used by batteries where balancing is a latching request.
  virtual bool supports_balancing_request() { return false; }
  virtual bool supports_isolation_test() { return false; }

  virtual void request_isolation_test() {}
  virtual void clear_isolation() {}
  virtual void calibrate_SOC() {}
  virtual void reset_BMS() {}
  virtual void reset_SOC() {}
  virtual void reset_crash() {}
  virtual void reset_contactor() {}
  virtual void reset_NVROL() {}
  virtual void reset_DTC() {}
  virtual void read_DTC() {}
#ifndef SMALL_FLASH_DEVICE
  virtual void reset_SOH() {}
#endif
  virtual void reset_BECM() {}
  virtual void request_open_contactors() {}
  virtual void request_close_contactors() {}
  virtual void toggle_SOC_method() {}
  virtual void reset_energy_saving_mode() {}
  virtual void set_factory_mode() {}
#ifndef SMALL_FLASH_DEVICE
  virtual void chademo_restart() {}
  virtual void chademo_stop() {}
#endif  // SMALL_FLASH_DEVICE
  virtual void initiate_balancing() {}
  virtual void end_balancing() {}
  virtual void handle_precharge() {}

  // Fake battery only: set this pack's voltage (V) and SOH (%) from its More Battery Info tab
  virtual void set_fake_voltage(float v) {}
  virtual void set_fake_soh(float soh_percent) {}

  // This allows for battery specific SOC plausibility calculations to be performed.
  virtual bool soc_plausible() { return true; }

  /* Worst charge (max) and discharge (min) current the pack has seen since the previous
     update_values(), in deciamps, for the charge/discharge limit safety check. The default
     hands back the published current, which is exactly what that check used before this
     existed. Drivers that publish a mean rather than an instantaneous current override it,
     so a short excursion inside the averaging window is not hidden from the safety layer. */
  virtual void safety_current_range_dA(int16_t& max_dA, int16_t& min_dA);

  // Battery reports total_charged_battery_Wh and total_discharged_battery_Wh
  virtual bool supports_charged_energy() { return false; }

  // Battery reports insulation/isolation resistance via
  // datalayer status insulation_resistance_kOhm
  virtual bool supports_insulation_resistance() { return false; }

  /* False while the battery's BMS has yet to allow its contactors to close, as a Nissan LEAF LBC
     signals with LB_FRLYON. The GPIO contactor control waits for it before closing anything for this
     pack. Batteries without such a signal always allow it. */
  virtual bool contactors_may_close() { return true; }

  /* True for a battery whose BMS is told about each relay as it closes, and that starts over as if they had
     opened when a BMS reset cuts its power with them kept closed (Nissan LEAF). The contactor control then
     shows them closing again with the timing of a cold start, see datalayer reported_*. */
  virtual bool bms_follows_relays() { return false; }

  virtual BatteryHtmlRenderer& get_status_renderer() { return defaultRenderer; }

  /* Which pack this instance drives: 1, 2 or 3. The same driver code serves every pack, so a
     driver cannot name its own battery in an event without this. Assigned centrally in
     setup_battery() and passed to set_event() as the third argument. */
  uint8_t battery_index = 1;

  /* For drivers that close the pack's own contactors over CAN. True while this pack may close: the
     inverter (or, on an inter-unit node, the controller) allows it. Fault and equipment-stop handling
     stay in the driver.
     On an inter-unit node, pack 2/3 must also join first: pack 1 reports closed and the parallel-battery
     voltage check lets it in (battery2/3_allowed_contactor_closing), the order GPIO contactor control
     uses. Once the pack reports closed it stays allowed while the controller allows it, so drifting
     voltages do not cycle contactors that dislike opening. On a standalone emulator pack 2/3 follow the
     inverter as before (drivers with their own voltage gate keep it, see own_join_gate()). Skipped when
     GPIO contactor control switches the pack, as the relay then joins it. */
  bool pack_may_close_contactors() const;

  /* For drivers that already hold pack 2/3 open on their own copy of battery2/3_allowed_contactor_closing
     (allowed): unchanged on a standalone emulator, while on an inter-unit node pack 2/3 leave the join
     check to pack_may_close_contactors(). Pack 1 and a null pointer pass through as before. */
  bool own_join_gate(const bool* allowed) const;

  // True when this emulator runs as an inter-unit battery node (never on small-flash builds, which have no
  // inter-unit support)
  static bool running_as_node();

  /* For drivers that close the pack's own contactors over CAN: publish this pack's contactor state
     (PACK_CONTACTORS_OPEN, PACK_CONTACTORS_CLOSED or PACK_CONTACTORS_CLOSING). Pack 1 owns the system
     contactors_engaged, pack 2/3 its own contactors_battery2/3_engaged. A pack whose battery CAN has
     gone silent is reported open, as its last state can no longer be trusted. set_dc_bus_live: pack 1
     also sets dc_bus_live (closed = live); pass false for a driver whose state mapping is not proven
     enough to block a standalone inverter on it. Skipped when GPIO contactor control switches that
     pack, as the contactor state machine then owns the fields. */
  static const uint8_t PACK_CONTACTORS_OPEN = 0;
  static const uint8_t PACK_CONTACTORS_CLOSED = 1;
  static const uint8_t PACK_CONTACTORS_CLOSING = 3;  // precharge running, same value as contactors_engaged
  void report_pack_contactor_state(uint8_t state, bool set_dc_bus_live);

 private:
  BatteryDefaultRenderer defaultRenderer;
};

#endif
