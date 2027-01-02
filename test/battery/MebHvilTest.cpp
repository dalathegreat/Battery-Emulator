#include <gtest/gtest.h>

#include "../../Software/src/battery/MEB-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"
#include "../../Software/src/devboard/utils/events.h"

namespace {

class MebUnderTest : public MebBattery {
 public:
  using MebBattery::vw_crc_calc;
};

CAN_frame bms_04(MebUnderTest& meb, uint8_t interlock_bits) {
  CAN_frame frame = {};
  frame.ID = 0x5A2;
  frame.DLC = 8;
  frame.data.u8[1] = interlock_bits;
  frame.data.u8[0] = meb.vw_crc_calc(frame.data.u8, frame.DLC, frame.ID);
  return frame;
}

constexpr uint8_t kServiceDisconnectMissing = 0x20;
constexpr uint8_t kPilotLineOpen = 0x10;

class MebHvilTest : public ::testing::Test {
 protected:
  void SetUp() override { init_events(); }

  const EVENTS_STRUCT_TYPE* hvil() { return get_event_pointer(EVENT_HVIL_FAILURE); }

  MebUnderTest meb;
};

}  // namespace

TEST_F(MebHvilTest, MissingServiceDisconnectAloneHoldsHvilFailure) {
  meb.handle_incoming_can_frame(bms_04(meb, kServiceDisconnectMissing));
  meb.update_values();

  EXPECT_EQ(hvil()->state, EVENT_STATE_ACTIVE);
  EXPECT_EQ(hvil()->data, 1);
}

TEST_F(MebHvilTest, OpenPilotLineIsReportedEvenWithTheServiceDisconnectMissing) {
  meb.handle_incoming_can_frame(bms_04(meb, kServiceDisconnectMissing | kPilotLineOpen));
  meb.update_values();

  EXPECT_EQ(hvil()->state, EVENT_STATE_ACTIVE);
  EXPECT_EQ(hvil()->data, 2);
}

TEST_F(MebHvilTest, HvilFailureClearsOnceBothAreClosed) {
  meb.handle_incoming_can_frame(bms_04(meb, kServiceDisconnectMissing));
  meb.update_values();
  ASSERT_EQ(hvil()->state, EVENT_STATE_ACTIVE);

  meb.handle_incoming_can_frame(bms_04(meb, 0));
  meb.update_values();

  EXPECT_EQ(hvil()->state, EVENT_STATE_INACTIVE);
}
