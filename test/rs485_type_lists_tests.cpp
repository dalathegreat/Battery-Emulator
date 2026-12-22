#include <gtest/gtest.h>

#include <cstdlib>

#include "../Software/src/battery/BATTERIES.h"
#include "../Software/src/battery/RS485Battery.h"
#include "../Software/src/devboard/hal/hal.h"
#include "../Software/src/inverter/INVERTERS.h"

/* The unified settings page offers the RS485 interface to the integrations that
   inverter_type_uses_rs485() and battery_type_uses_rs485() list, and the CAN
   interfaces to the rest. Both lists are kept by hand, so a new RS485 or Modbus
   integration left out of them could not be given its interface. These tests set
   up every integration and check it against its list.

   Setting one up registers it with the CAN and RS485 code for good, so each is set
   up in a child process that only reports whether its list is right. */

namespace {

enum ListCheck { ListRight = 0, ListWrong = 1, NotCreated = 2 };

[[noreturn]] void check_inverter(InverterProtocolType type) {
  init_hal();
  user_selected_inverter_protocol = type;
  inverter = nullptr;
  setup_inverter();
  if (!inverter) {
#ifndef SMALL_FLASH_DEVICE
    // The Inter-Unit Node runs node CAN and has no inverter object
    if (type == InverterProtocolType::InterUnitNode) {
      std::exit(inverter_type_uses_rs485(type) ? ListWrong : ListRight);
    }
#endif
    std::exit(NotCreated);
  }
  bool rs485 = inverter->interface_type() != InverterInterfaceType::Can;
  std::exit(rs485 == inverter_type_uses_rs485(type) ? ListRight : ListWrong);
}

[[noreturn]] void check_battery(BatteryType type) {
  init_hal();
  user_selected_battery_type = type;
  battery = nullptr;
  setup_battery();
  if (!battery) {
    std::exit(NotCreated);
  }
  bool rs485 = dynamic_cast<RS485Battery*>(battery) != nullptr;
  std::exit(rs485 == battery_type_uses_rs485(type) ? ListRight : ListWrong);
}

}  // namespace

TEST(Rs485TypeListsTests, EveryRs485OrModbusInverterIsListed) {
  for (int i = 1; i < static_cast<int>(InverterProtocolType::Highest); i++) {
    auto type = static_cast<InverterProtocolType>(i);
    const char* name = name_for_inverter_type(type);
    if (!name) {
      continue;  // Not in this build
    }
    EXPECT_EXIT(check_inverter(type), ::testing::ExitedWithCode(ListRight), "")
        << name << ": inverter_type_uses_rs485() returns " << inverter_type_uses_rs485(type)
        << ", which does not match its protocol class (exit code 1), or it could not be set up (2)";
  }
}

TEST(Rs485TypeListsTests, EveryRs485BatteryIsListed) {
  for (int i = 1; i < static_cast<int>(BatteryType::Highest); i++) {
    auto type = static_cast<BatteryType>(i);
    const char* name = name_for_battery_type(type);
    if (!name) {
      continue;  // Not in this build
    }
    EXPECT_EXIT(check_battery(type), ::testing::ExitedWithCode(ListRight), "")
        << name << ": battery_type_uses_rs485() returns " << battery_type_uses_rs485(type)
        << ", which does not match its class (exit code 1), or it could not be set up (2)";
  }
}
