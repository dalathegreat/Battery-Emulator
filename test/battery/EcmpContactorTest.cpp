#include <gtest/gtest.h>

#include "../../Software/src/battery/ECMP-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"
#include "../../Software/src/devboard/utils/events.h"
#include "../emul/Arduino.h"

namespace {

constexpr uint8_t kOpen = 0;
constexpr uint8_t kPrecharge = 1;
constexpr uint8_t kClosed = 2;

class TestEcmpBattery : public EcmpBattery {
 public:
  using EcmpBattery::handle_pid;
};

class EcmpContactorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    set_millis64(1000);
    init_events();
    reset_all_events();
    datalayer.system.status.system_status = ACTIVE;
    battery.setup();
  }

  void feed_state(uint8_t state) {
    CAN_frame frame = {};
    frame.ID = 0x125;
    frame.DLC = 8;
    // Based on a frame from a real pack with closed contactors: 3d 10 01 c0 32 5a 20 00
    const uint8_t real[8] = {0x3d, 0x10, 0x01, 0xc0, 0x32, 0x5a, 0x20, 0x00};
    memcpy(frame.data.u8, real, sizeof(real));
    frame.data.u8[1] = (real[1] & ~0x18) | (state << 3);
    battery.handle_incoming_can_frame(frame);
    battery.update_values();
  }

  void feed_pid(uint16_t pid, uint32_t value) { battery.handle_pid(pid, value, nullptr, 0); }

  bool open_event_active() { return get_event_pointer(EVENT_CONTACTOR_OPEN)->state == EVENT_STATE_ACTIVE; }

  TestEcmpBattery battery;
};

TEST_F(EcmpContactorTest, NoEventBeforeContactorsHaveClosed) {
  feed_state(kOpen);
  feed_state(kPrecharge);
  feed_state(kOpen);
  EXPECT_FALSE(open_event_active());
}

TEST_F(EcmpContactorTest, WarningLevelFaultWithClosedContactorsIsNotAnOpening) {
  feed_pid(0xD812, 7);
  feed_pid(0xD482, 0x20);
  feed_state(kClosed);
  EXPECT_FALSE(open_event_active());
}

TEST_F(EcmpContactorTest, UnexpectedOpeningReportsFaultCodeAndClearsOnReclose) {
  feed_state(kClosed);
  feed_state(kOpen);
  EXPECT_TRUE(open_event_active());

  // The fault code may be polled only after the opening
  feed_pid(0xD481, 649);
  feed_state(kOpen);
  EXPECT_EQ(get_event_pointer(EVENT_CONTACTOR_OPEN)->data, 649);

  feed_state(kPrecharge);
  EXPECT_TRUE(open_event_active());
  feed_state(kClosed);
  EXPECT_FALSE(open_event_active());
}

TEST_F(EcmpContactorTest, RequestedOpeningIsNotReported) {
  feed_state(kClosed);
  datalayer.system.status.system_status = FAULT;
  feed_state(kClosed);  // The BMS takes a while to open
  feed_state(kOpen);
  datalayer.system.status.system_status = ACTIVE;
  feed_state(kOpen);
  EXPECT_FALSE(open_event_active());
}

TEST_F(EcmpContactorTest, FaultPidsArePolledRegularly) {
  // Follow the detours handle_pid() asks for, as the UDS layer does, over 10 scan list entries (first at 4, then every 3)
  int seen_code = 0, seen_level = 0, seen_reason = 0, current = 0, total = 0;
  for (int entry = 0; entry < 10; entry++) {
    uint16_t pid = 0xD814;
    while (pid != 0) {
      ASSERT_LT(++total, 100);
      seen_code += pid == 0xD481;
      seen_level += pid == 0xD482;
      seen_reason += pid == 0xD812;
      current += pid == 0xD816;
      pid = battery.handle_pid(pid, 0, nullptr, 0);
    }
  }
  EXPECT_EQ(seen_code, 1);
  EXPECT_EQ(seen_level, 1);
  EXPECT_EQ(seen_reason, 1);
  EXPECT_EQ(current * 2, total);  // Current keeps every other request
}

}  // namespace
