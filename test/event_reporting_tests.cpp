#include <gtest/gtest.h>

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
