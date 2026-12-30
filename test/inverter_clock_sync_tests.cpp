#include <gtest/gtest.h>

#include <Arduino.h>  // set_millis64(), from test/emul

#include "../Software/src/devboard/utils/system_clock.h"
#include "../Software/src/inverter/BYD-CAN.h"
#include "../Software/src/inverter/SMA-BYD-H-CAN.h"
#include "../Software/src/inverter/SMA-BYD-HVS-CAN.h"
#include "../Software/src/inverter/SMA-SBS-BYD-CAN.h"
#include "../Software/src/inverter/SUNGROW-CAN.h"

/* Inverters that send their clock over CAN send it far more often than hourly. The first time
   received sets the ESP32's clock, and after that one an hour does, like the time a Fronius sends
   hourly. */
namespace {

constexpr uint64_t START_MS = 10000;
constexpr uint64_t HOUR_MS = 3600 * 1000;
constexpr uint32_t T0 = 1794299900;  // 2026-11-10 08:38:20 UTC

class InverterClockSyncTest : public ::testing::Test {
 protected:
  void SetUp() override {
    now_ms = START_MS;
    set_millis64(now_ms);
    clock_valid = false;
  }

  void TearDown() override {
    clock_valid = false;
    set_millis64(0);
  }

  // Lets the emulated time, and with it the clock, run on by ms
  void run_for(uint64_t ms) {
    now_ms += ms;
    set_millis64(now_ms);
  }

  uint64_t now_ms = START_MS;
};

CAN_frame big_endian_time(uint32_t id, uint32_t utc_s) {
  CAN_frame frame = {};
  frame.ID = id;
  frame.DLC = 8;
  frame.data.u8[0] = utc_s >> 24;
  frame.data.u8[1] = utc_s >> 16;
  frame.data.u8[2] = utc_s >> 8;
  frame.data.u8[3] = utc_s;
  return frame;
}

CAN_frame little_endian_time(uint32_t id, uint32_t utc_s) {
  CAN_frame frame = {};
  frame.ID = id;
  frame.DLC = 8;
  frame.data.u8[0] = utc_s;
  frame.data.u8[1] = utc_s >> 8;
  frame.data.u8[2] = utc_s >> 16;
  frame.data.u8[3] = utc_s >> 24;
  return frame;
}

}  // namespace

TEST_F(InverterClockSyncTest, TheFirstTimeSetsTheClock) {
  HourlyClockSync sync;
  EXPECT_TRUE(sync.offer(T0));

  EXPECT_TRUE(clock_valid);
  EXPECT_EQ(clock_utc_s(), T0);
}

// The inverter keeps sending its time, a little off from ours. Within the hour the clock runs on by
// itself instead of following it
TEST_F(InverterClockSyncTest, TimesWithinTheHourAreIgnored) {
  HourlyClockSync sync;
  ASSERT_TRUE(sync.offer(T0));

  run_for(10000);
  EXPECT_FALSE(sync.offer(T0 + 10 + 30));
  EXPECT_EQ(clock_utc_s(), T0 + 10);

  run_for(HOUR_MS - 10000 - 1000);  // 59:59 after the first
  EXPECT_FALSE(sync.offer(T0 + 3599 + 30));
  EXPECT_EQ(clock_utc_s(), T0 + 3599);
}

TEST_F(InverterClockSyncTest, AnHourLaterTheNextTimeSetsItAgain) {
  HourlyClockSync sync;
  ASSERT_TRUE(sync.offer(T0));

  run_for(HOUR_MS);
  EXPECT_TRUE(sync.offer(T0 + 3600 + 30));
  EXPECT_EQ(clock_utc_s(), T0 + 3600 + 30);
}

// The hour counts from when a time last set the clock, so an inverter that went quiet for a while
// does not bring the next sync forward
TEST_F(InverterClockSyncTest, TheHourCountsFromTheLastTimeThatSetTheClock) {
  HourlyClockSync sync;
  ASSERT_TRUE(sync.offer(T0));

  run_for(HOUR_MS + 20000);
  ASSERT_TRUE(sync.offer(T0 + 3620));

  run_for(HOUR_MS - 10000);
  EXPECT_FALSE(sync.offer(T0 + 3620 + 3590 + 30));
  run_for(10000);
  EXPECT_TRUE(sync.offer(T0 + 3620 + 3600 + 30));
  EXPECT_EQ(clock_utc_s(), T0 + 3620 + 3600 + 30);
}

// An inverter whose clock was never set sends a time before 2025. It does not set ours, and does not
// hold off the real time that follows for an hour either
TEST_F(InverterClockSyncTest, ATimeThatCannotSetTheClockLeavesTheNextOneToTry) {
  HourlyClockSync sync;
  EXPECT_FALSE(sync.offer(86400));  // 1970-01-02
  EXPECT_FALSE(clock_valid);

  run_for(10000);
  EXPECT_TRUE(sync.offer(T0));
  EXPECT_EQ(clock_utc_s(), T0);
}

// A restart of the firmware keeps the clock (see system_clock_tests.cpp), but the inverter protocol
// starts afresh, so the first time it receives corrects what the RTC counter drifted on its own
TEST_F(InverterClockSyncTest, AfterARestartTheFirstTimeSetsTheClockAgain) {
  HourlyClockSync before_restart;
  ASSERT_TRUE(before_restart.offer(T0));
  run_for(HOUR_MS / 2);
  clock_valid = false;
  clock_restore();
  ASSERT_TRUE(clock_valid);

  HourlyClockSync after_restart;
  EXPECT_TRUE(after_restart.offer(T0 + 1800 + 5));
  EXPECT_EQ(clock_utc_s(), T0 + 1800 + 5);
}

// BYD HVS/HVM over CAN: a Sungrow sends its clock in 0x111 every 10 s, as Unix seconds, big-endian,
// in bytes 0-3. In a capture: 65 B6 7F 59 00 00 00 00 = 0x65B67F59 = 2024-01-28 16:22:49 UTC
TEST_F(InverterClockSyncTest, BydCanSetsTheClockFrom0x111) {
  BydCanInverter inverter;
  inverter.map_can_frame_to_variable(big_endian_time(0x111, T0));
  EXPECT_TRUE(clock_valid);
  EXPECT_EQ(clock_utc_s(), T0);

  run_for(10000);
  inverter.map_can_frame_to_variable(big_endian_time(0x111, T0 + 10 + 30));
  EXPECT_EQ(clock_utc_s(), T0 + 10);

  run_for(HOUR_MS - 10000);
  inverter.map_can_frame_to_variable(big_endian_time(0x111, T0 + 3600 + 30));
  EXPECT_EQ(clock_utc_s(), T0 + 3600 + 30);
}

TEST_F(InverterClockSyncTest, BydCanIgnoresA0x111TooShortToHoldTheTime) {
  BydCanInverter inverter;
  CAN_frame frame = big_endian_time(0x111, T0);
  frame.DLC = 2;
  inverter.map_can_frame_to_variable(frame);

  EXPECT_FALSE(clock_valid);
}

// Sungrow SBRXXX over CAN: the inverter sends its clock in 0x101 while it starts talking to the
// battery, as Unix seconds, little-endian, in bytes 0-3. In a capture: 38 7F B6 65 00 00 00 00 =
// 0x65B67F38 = 2024-01-28 16:22:16 UTC
TEST_F(InverterClockSyncTest, SungrowSetsTheClockFrom0x101) {
  SungrowInverter inverter;
  inverter.map_can_frame_to_variable(little_endian_time(0x101, T0));
  EXPECT_TRUE(clock_valid);
  EXPECT_EQ(clock_utc_s(), T0);

  // It comes again while the handshake goes on. Within the hour that does not move the clock
  run_for(13000);
  inverter.map_can_frame_to_variable(little_endian_time(0x101, T0 + 13 + 30));
  EXPECT_EQ(clock_utc_s(), T0 + 13);
}

// BYD HVS over SMA CAN, BYD HVS over SMA-SBS CAN and BYD H over SMA CAN: the inverter sends its clock
// in 0x420 every 100 ms, as Unix seconds, big-endian, in bytes 0-3. In a capture from a Sunny Boy
// Storage 2.5 with a BYD Battery-Box H: 65 CC AD F6 00 00 00 00 = 0x65CCADF6 = 2024-02-14 12:11:34 UTC,
// counting up once a second
template <typename Inverter>
class SmaClockSyncTest : public InverterClockSyncTest {};

using SmaInverters = ::testing::Types<SmaBydHvsInverter, SmaSBSBydHvsInverter, SmaBydHInverter>;
TYPED_TEST_SUITE(SmaClockSyncTest, SmaInverters);

TYPED_TEST(SmaClockSyncTest, SetsTheClockFrom0x420) {
  TypeParam inverter;
  inverter.map_can_frame_to_variable(big_endian_time(0x420, T0));
  EXPECT_TRUE(clock_valid);
  EXPECT_EQ(clock_utc_s(), T0);

  // 100 ms later the next one comes, off by a while. Within the hour it does not move the clock
  this->run_for(100);
  inverter.map_can_frame_to_variable(big_endian_time(0x420, T0 + 30));
  EXPECT_EQ(clock_utc_s(), T0);

  this->run_for(HOUR_MS - 100);
  inverter.map_can_frame_to_variable(big_endian_time(0x420, T0 + 3600 + 30));
  EXPECT_EQ(clock_utc_s(), T0 + 3600 + 30);
}

TYPED_TEST(SmaClockSyncTest, IgnoresA0x420TooShortToHoldTheTime) {
  TypeParam inverter;
  CAN_frame frame = big_endian_time(0x420, T0);
  frame.DLC = 2;
  inverter.map_can_frame_to_variable(frame);

  EXPECT_FALSE(clock_valid);
}
