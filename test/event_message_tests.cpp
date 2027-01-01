#include <gtest/gtest.h>

#include <string>

#include "../Software/src/devboard/utils/events.h"

class EventMessageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    init_events();
    reset_all_events();
  }

  static std::string message(EVENTS_ENUM_TYPE event) { return std::string(get_event_message_string(event).c_str()); }
};

TEST_F(EventMessageTest, OpenContactorMessageFollowsWhatOpenedThem) {
  set_event(EVENT_ERROR_OPEN_CONTACTOR, 1);
  EXPECT_EQ(message(EVENT_ERROR_OPEN_CONTACTOR).find("Equipment stop:"), 0u);
  set_event(EVENT_ERROR_OPEN_CONTACTOR, 2);
  EXPECT_EQ(message(EVENT_ERROR_OPEN_CONTACTOR).find("Restart:"), 0u);
  set_event(EVENT_ERROR_OPEN_CONTACTOR, 0);
  EXPECT_EQ(message(EVENT_ERROR_OPEN_CONTACTOR).find("Too much time spent in error state."), 0u);
}

TEST_F(EventMessageTest, RecoveryEndMessageTellsAnAbortFromTheTimeLimit) {
  set_event(EVENT_RECOVERY_END, 255);
  EXPECT_EQ(message(EVENT_RECOVERY_END).find("Emergency charge recovery aborted"), 0u);
  set_event(EVENT_RECOVERY_END, 0);
  EXPECT_EQ(message(EVENT_RECOVERY_END).find("Emergency charge recovery max time reached."), 0u);
}
