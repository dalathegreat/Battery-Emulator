#include <gtest/gtest.h>

#include <string>

#include "../Software/src/devboard/utils/events.h"
#include "../Software/src/devboard/utils/types.h"

class EventReportingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    user_selected_inverter_offgrid = false;
    init_events();
    reset_all_events();
  }
  void TearDown() override { user_selected_inverter_offgrid = false; }
};

TEST_F(EventReportingTest, LevelNamesLeaveOutOnlyTheEventLevelPrefix) {
  EXPECT_STREQ(get_event_level_string(EVENT_LEVEL_INFO), "INFO");
  EXPECT_STREQ(get_event_level_string(EVENT_LEVEL_DEBUG), "DEBUG");
  EXPECT_STREQ(get_event_level_string(EVENT_LEVEL_WARNING), "WARNING");
  EXPECT_STREQ(get_event_level_string(EVENT_LEVEL_UPDATE), "UPDATE");
  EXPECT_STREQ(get_event_level_string(EVENT_LEVEL_ERROR), "ERROR");
}

TEST_F(EventReportingTest, OccurrenceCountStopsAt255InsteadOfWrappingToZero) {
  for (int i = 0; i < 300; i++) {
    set_event(EVENT_TASK_OVERRUN, 0);
  }
  EXPECT_EQ(get_event_pointer(EVENT_TASK_OVERRUN)->occurences, 255);
}

TEST_F(EventReportingTest, LevelOfAnEventIsTheOneAfterTheOffgridDowngrade) {
  EXPECT_EQ(get_event_level(EVENT_CAN_INVERTER_MISSING), EVENT_LEVEL_ERROR);
  user_selected_inverter_offgrid = true;
  EXPECT_EQ(get_event_level(EVENT_CAN_INVERTER_MISSING), EVENT_LEVEL_WARNING);
  EXPECT_STREQ(get_event_level_string(EVENT_CAN_INVERTER_MISSING), "WARNING");
}

static std::string message(EVENTS_ENUM_TYPE event) {
  return std::string(get_event_message_string(event).c_str());
}

TEST_F(EventReportingTest, OpenContactorMessageFollowsWhatOpenedThem) {
  set_event(EVENT_ERROR_OPEN_CONTACTOR, 1);
  EXPECT_EQ(message(EVENT_ERROR_OPEN_CONTACTOR).find("Equipment stop:"), 0u);
  set_event(EVENT_ERROR_OPEN_CONTACTOR, 0);
  EXPECT_EQ(message(EVENT_ERROR_OPEN_CONTACTOR).find("Too much time spent in error state."), 0u);
}

TEST_F(EventReportingTest, RecoveryEndMessageTellsAnAbortFromTheTimeLimit) {
  set_event(EVENT_RECOVERY_END, 255);
  EXPECT_EQ(message(EVENT_RECOVERY_END).find("Emergency charge recovery aborted"), 0u);
  set_event(EVENT_RECOVERY_END, 0);
  EXPECT_EQ(message(EVENT_RECOVERY_END).find("Emergency charge recovery max time reached."), 0u);
}
