#include <gtest/gtest.h>

#include "../../Software/src/battery/MG-GEN1-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"

namespace {

struct Case {
  uint32_t type;
  uint32_t capacity_Wh;
};

// The detected pack sets the capacity, replacing both the datalayer default and
// any value previously saved in the settings.
TEST(MgGen1CapacityTest, DetectedPackSetsCapacity) {
  const Case cases[] = {
      {0x46504544, 16600},  // "FPED" HS PHEV
      {0x4C50454C, 44500},  // "LPEL" ZS 44kWh
      {0x3650424B, 50300},  // "6PBK" MG5 50kWh LFP
      {0x36504544, 52000},  // "6PED" MG5 52kWh
      {0x4C504550, 61100},  // "LPEP" MG5 61kWh
      {0x4C50454E, 69900},  // "LPEN" MG5 69.9kWh
  };
  for (const uint32_t initial : {0u, 30000u, 12345u}) {
    for (const auto& c : cases) {
      datalayer = DataLayer();
      MgGen1Battery battery;
      battery.setup();
      datalayer.battery.info.total_capacity_Wh = initial;
      battery.got_battery_type(c.type);
      EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, c.capacity_Wh) << "initial " << initial;
    }
  }
}

TEST(MgGen1CapacityTest, UnknownPackLeavesCapacityAlone) {
  datalayer = DataLayer();
  MgGen1Battery battery;
  battery.setup();
  datalayer.battery.info.total_capacity_Wh = 12345;
  battery.got_battery_type(0x58585858);
  EXPECT_EQ(datalayer.battery.info.total_capacity_Wh, 12345u);
}

}  // namespace
