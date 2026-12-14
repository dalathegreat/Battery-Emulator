#include <gtest/gtest.h>

#include "../../Software/src/battery/RANGE-ROVER-PHEV-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"

// CurrentExt is a 24-bit value in bytes 5-7 of 0x102, 0.025 A per bit with offset -209715.175 A.
TEST(RangeRoverPhevTest, CurrentIsDecodedFromThreeBytesAndReportedInDeciamps) {
  RangeRoverPhevBattery battery;
  CAN_frame frame = {.DLC = 8, .ID = 0x102};

  frame.data.u8[5] = 0x7F;  // 0x7FFFFF: about 0 A
  frame.data.u8[6] = 0xFF;
  frame.data.u8[7] = 0xFF;
  battery.handle_incoming_can_frame(frame);
  battery.update_values();
  EXPECT_EQ(datalayer.battery.status.current_dA, -1);

  frame.data.u8[5] = 0x80;  // 0x8000FF: 256 bits above zero, about 6.4 A discharge
  frame.data.u8[6] = 0x00;
  battery.handle_incoming_can_frame(frame);
  battery.update_values();
  EXPECT_EQ(datalayer.battery.status.current_dA, -65);
}
