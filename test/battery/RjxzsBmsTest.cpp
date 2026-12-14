#include <gtest/gtest.h>

#include "../../Software/src/battery/RJXZS-BMS.h"
#include "../../Software/src/datalayer/datalayer.h"
#include "../../Software/src/devboard/utils/events.h"

namespace {

CAN_frame protection_record(uint8_t record) {
  CAN_frame frame = {};
  frame.ID = 0xF5;
  frame.ext_ID = true;
  frame.DLC = 8;
  frame.data.u8[0] = 0x53;
  frame.data.u8[7] = record;
  return frame;
}

EVENTS_STATE_TYPE state(EVENTS_ENUM_TYPE event) {
  return get_event_pointer(event)->state;
}

class RjxzsProtectionRecordTest : public ::testing::Test {
 protected:
  void SetUp() override { init_events(); }

  RjxzsBms bms;
};

}  // namespace

TEST_F(RjxzsProtectionRecordTest, RecordIsReportedWithItsKindAsData) {
  bms.handle_incoming_can_frame(protection_record(0x04));

  EXPECT_EQ(state(EVENT_RJXZS_LOG), EVENT_STATE_ACTIVE);
  EXPECT_EQ(get_event_pointer(EVENT_RJXZS_LOG)->data, 0x04);
  EXPECT_STREQ(get_event_level_string(EVENT_RJXZS_LOG), "WARNING");
}

TEST_F(RjxzsProtectionRecordTest, RecordsOfMeasuredLimitsLeaveTheSafetyEventsAlone) {
  for (uint8_t record : {0x01, 0x02, 0x03, 0x04, 0x09, 0x0A}) {
    bms.handle_incoming_can_frame(protection_record(record));
  }

  EXPECT_EQ(get_event_pointer(EVENT_DISCHARGE_LIMIT_EXCEEDED)->occurences, 0);
  EXPECT_EQ(get_event_pointer(EVENT_BATTERY_UNDERVOLTAGE)->occurences, 0);
  EXPECT_EQ(get_event_pointer(EVENT_BATTERY_OVERVOLTAGE)->occurences, 0);
  EXPECT_EQ(get_event_pointer(EVENT_BATTERY_OVERHEAT)->occurences, 0);
  EXPECT_EQ(get_event_pointer(EVENT_VOLTAGE_DIFFERENCE_BAT2)->occurences, 0);
  EXPECT_EQ(get_event_pointer(EVENT_BATTERY_FROZEN)->occurences, 0);
}

TEST_F(RjxzsProtectionRecordTest, EventsOfTheirOwnClearWithTheRecord) {
  bms.handle_incoming_can_frame(protection_record(0x06));
  ASSERT_EQ(state(EVENT_BATTERY_CHG_STOP_REQ), EVENT_STATE_ACTIVE);

  bms.handle_incoming_can_frame(protection_record(0x00));

  EXPECT_EQ(state(EVENT_BATTERY_CHG_STOP_REQ), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_RJXZS_LOG), EVENT_STATE_INACTIVE);
}

TEST_F(RjxzsProtectionRecordTest, ANewRecordClearsTheEventOfThePreviousOne) {
  bms.handle_incoming_can_frame(protection_record(0x05));
  ASSERT_EQ(state(EVENT_BATTERY_CAUTION), EVENT_STATE_ACTIVE);

  bms.handle_incoming_can_frame(protection_record(0x08));

  EXPECT_EQ(state(EVENT_BATTERY_CAUTION), EVENT_STATE_INACTIVE);
  EXPECT_EQ(state(EVENT_12V_LOW), EVENT_STATE_ACTIVE);
}
