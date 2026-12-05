#include <gtest/gtest.h>

#include <vector>

#include "../../Software/src/battery/FISKER-OCEAN-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"
#include "../../Software/src/devboard/utils/events.h"
#include "../emul/Arduino.h"

void clear_transmitted_frames();
const std::vector<CAN_frame>& get_transmitted_frames();

namespace {

bool has_wake_frame() {
  for (const CAN_frame& frame : get_transmitted_frames()) {
    if (frame.ID == 0x093 || frame.ID == 0x333) {
      return true;
    }
  }
  return false;
}

class FiskerOceanContactorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    set_millis64(1000);
    clear_transmitted_frames();
    init_events();
    reset_all_events();

    datalayer.system.status.system_status = ACTIVE;
    datalayer.system.status.inverter_allows_contactor_closing = true;
    datalayer.system.info.equipment_stop_active = false;

    battery.setup();
  }

  bool sends_wake_traffic(unsigned long now) {
    clear_transmitted_frames();
    battery.transmit_can(now);
    return has_wake_frame();
  }

  FiskerOceanBattery battery;
};

TEST_F(FiskerOceanContactorTest, WakeTrafficStartsAutomaticallyAfterBoot) {
  EXPECT_TRUE(sends_wake_traffic(1000));
}

TEST_F(FiskerOceanContactorTest, ManualOpenStopsWakeTrafficUntilExplicitClose) {
  battery.request_open_contactors();
  EXPECT_FALSE(sends_wake_traffic(1000));
  EXPECT_FALSE(sends_wake_traffic(2000));

  battery.request_close_contactors();
  EXPECT_TRUE(sends_wake_traffic(3000));
}

TEST_F(FiskerOceanContactorTest, EquipmentStopBlocksWakeTraffic) {
  datalayer.system.info.equipment_stop_active = true;
  EXPECT_FALSE(sends_wake_traffic(1000));

  datalayer.system.info.equipment_stop_active = false;
  EXPECT_TRUE(sends_wake_traffic(2000));
}

TEST_F(FiskerOceanContactorTest, InverterPermissionGatesWakeTraffic) {
  datalayer.system.status.inverter_allows_contactor_closing = false;
  EXPECT_FALSE(sends_wake_traffic(1000));

  datalayer.system.status.inverter_allows_contactor_closing = true;
  EXPECT_TRUE(sends_wake_traffic(2000));
}

TEST_F(FiskerOceanContactorTest, FaultBlocksWakeTraffic) {
  datalayer.system.status.system_status = FAULT;
  EXPECT_FALSE(sends_wake_traffic(1000));
}

}  // namespace
