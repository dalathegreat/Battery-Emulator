#include "Battery.h"
#include "../communication/contactorcontrol/comm_contactorcontrol.h"
#include "../datalayer/datalayer.h"

void Battery::safety_current_range_dA(int16_t& max_dA, int16_t& min_dA) {
  int16_t current_dA = datalayer.battery.status.current_dA;
  if (battery_index == 2) {
    current_dA = datalayer.battery2.status.current_dA;
  } else if (battery_index == 3) {
    current_dA = datalayer.battery3.status.current_dA;
  }
  max_dA = current_dA;
  min_dA = current_dA;
}

bool Battery::pack_may_close_contactors() const {
  const auto& status = datalayer.system.status;
  if (!status.inverter_allows_contactor_closing) {
    return false;
  }
  // Pack 2/3 join only once pack 1 is closed, like GPIO contactor control does
  const bool pack1_closed = (status.contactors_engaged == PACK_CONTACTORS_CLOSED);
  if (battery_index == 2) {
    return contactor_control_enabled_double_battery || (status.battery2_allowed_contactor_closing && pack1_closed);
  }
  if (battery_index == 3) {
    return contactor_control_enabled_triple_battery || (status.battery3_allowed_contactor_closing && pack1_closed);
  }
  return true;
}

void Battery::report_pack_contactor_state(uint8_t state, bool set_dc_bus_live) {
  auto& status = datalayer.system.status;
  const DATALAYER_BATTERY_TYPE& pack = (battery_index == 2)   ? datalayer.battery2
                                       : (battery_index == 3) ? datalayer.battery3
                                                              : datalayer.battery;
  if (pack.status.CAN_battery_still_alive == 0) {
    state = PACK_CONTACTORS_OPEN;  // Battery CAN lost: the last reported state is stale
  }
  if (battery_index == 2) {
    if (!contactor_control_enabled_double_battery) {
      status.contactors_battery2_engaged = (state == PACK_CONTACTORS_CLOSED);
    }
  } else if (battery_index == 3) {
    if (!contactor_control_enabled_triple_battery) {
      status.contactors_battery3_engaged = (state == PACK_CONTACTORS_CLOSED);
    }
  } else if (!contactor_control_enabled) {
    status.contactors_engaged = state;
    if (set_dc_bus_live) {
      status.dc_bus_live = (state == PACK_CONTACTORS_CLOSED);
    }
  }
}
