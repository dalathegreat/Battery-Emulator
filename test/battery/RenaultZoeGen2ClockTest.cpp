#include <gtest/gtest.h>
#include <cstring>

#include "../../Software/src/battery/RENAULT-ZOE-GEN2-CLOCK.h"

// The Zoe Gen2 pack must never see the 0x376 vehicle time go backwards, or it gets confused
// (wrong SOC after a power cycle, no balancing, learned values such as the SOH reset).

using Clock = RenaultZoeGen2Clock;

static constexpr uint64_t DEC_15_2026_UTC = 1797336000;  // 2026-12-15 12:00:00 UTC

TEST(RenaultZoeGen2Clock, EncodesLikeTheReferenceImplementation) {
  // ljames28's Python: Year_seg/Hour_seg/Minutes_seg from minutes / 255 / 255
  uint8_t d[3];
  Clock::encode(2183318, d);  // What the emulator sent for April 24, 2025 (captured: 21 93 08)
  EXPECT_EQ(d[0], 0x21);
  EXPECT_EQ(d[1], 0x93);
  EXPECT_EQ(d[2], 0x08);
}

TEST(RenaultZoeGen2Clock, DecodeIsTheInverseOfEncode) {
  for (uint32_t m : {0u, 1u, 254u, 255u, 65024u, 65025u, 2886461u, 3047971u, 16000000u}) {
    uint8_t d[3];
    uint32_t back = 0;
    Clock::encode(m, d);
    ASSERT_TRUE(Clock::decode(d, &back));
    EXPECT_EQ(back, m);
  }
}

TEST(RenaultZoeGen2Clock, EncodingNeverGoesBackwardsMinuteByMinute) {
  uint8_t prev[3];
  Clock::encode(2800000, prev);
  for (uint32_t m = 2800001; m < 2800000 + 200000; m++) {
    uint8_t d[3];
    Clock::encode(m, d);
    const uint32_t a = (prev[0] << 16) | (prev[1] << 8) | prev[2];
    const uint32_t b = (d[0] << 16) | (d[1] << 8) | d[2];
    ASSERT_GT(b, a) << "at minute " << m;
    memcpy(prev, d, 3);
  }
}

TEST(RenaultZoeGen2Clock, RejectsADigitOf255) {
  const uint8_t bad[3] = {0x2C, 0xFF, 0x00};
  uint32_t m = 0;
  EXPECT_FALSE(Clock::decode(bad, &m));
}

TEST(RenaultZoeGen2Clock, ReadsNothingSavedAsTheEpoch) {
  const uint8_t none[3] = {0xFF, 0xFF, 0xFF};  // As after an NVROL reset
  uint32_t m = 123;
  ASSERT_TRUE(Clock::decode(none, &m));
  EXPECT_EQ(m, 0u);
}

TEST(RenaultZoeGen2Clock, HoldsTheTimeBackUntilThePacksTimeIsKnown) {
  Clock c;
  for (int s = 0; s < 600; s++) {
    c.tick(0);
    ASSERT_FALSE(c.known());
  }
  // Not even the real time is enough: what the pack saved might be ahead of it
  c.tick(DEC_15_2026_UTC);
  EXPECT_FALSE(c.known());
}

TEST(RenaultZoeGen2Clock, StartsAtThePacksSavedTimePlusAMinute) {
  Clock c;
  const uint8_t saved[3] = {0x2C, 0x63, 0x74};  // Captured from a pack: August 25, 2026
  uint32_t saved_min = 0;
  ASSERT_TRUE(Clock::decode(saved, &saved_min));
  c.set_pack_saved_minutes(saved_min);

  c.tick(0);
  ASSERT_TRUE(c.known());
  EXPECT_EQ(c.time_source(), Clock::Source::PackSaved);
  EXPECT_EQ(c.minutes_since_epoch(), saved_min + 1);

  uint8_t d[3];
  Clock::encode(c.minutes_since_epoch(), d);
  EXPECT_EQ(d[0], 0x2C);
  EXPECT_EQ(d[1], 0x63);
  EXPECT_EQ(d[2], 0x75);
}

TEST(RenaultZoeGen2Clock, CountsOnOneSecondPerTick) {
  Clock c;
  c.set_pack_saved_minutes(2886461);
  c.tick(0);
  const uint32_t start = c.seconds_since_epoch();
  for (int s = 0; s < 60; s++) {
    c.tick(0);
  }
  EXPECT_EQ(c.seconds_since_epoch(), start + 60);
}

TEST(RenaultZoeGen2Clock, JumpsForwardToALaterRealTime) {
  Clock c;
  c.set_pack_saved_minutes(2886461);  // August 25, 2026
  c.tick(0);
  c.tick(DEC_15_2026_UTC);  // Real time arrives: forward is fine
  EXPECT_EQ(c.time_source(), Clock::Source::RealTime);
  EXPECT_EQ(c.utc_s(), DEC_15_2026_UTC);

  uint8_t d[3];
  Clock::encode(c.minutes_since_epoch(), d);  // 2E DF 10: after the 2C 63 74 the pack saved
  EXPECT_EQ(d[0], 0x2E);
  EXPECT_EQ(d[1], 0xDF);
  EXPECT_EQ(d[2], 0x10);
}

TEST(RenaultZoeGen2Clock, NeverFollowsARealTimeBehindThePack) {
  Clock c;
  c.set_pack_saved_minutes(2886461);                  // August 25, 2026
  c.tick(Clock::PRODUCTION_UTC_S + 2000000ull * 60);  // A clock in 2024
  EXPECT_EQ(c.time_source(), Clock::Source::PackSaved);
  EXPECT_EQ(c.minutes_since_epoch(), 2886462u);
}

TEST(RenaultZoeGen2Clock, NeverFollowsTheRealTimeBackwards) {
  Clock c;
  c.set_pack_saved_minutes(2886461);
  c.tick(DEC_15_2026_UTC);
  c.tick(DEC_15_2026_UTC - 3600);  // A resync, or an inverter clock, an hour behind
  EXPECT_EQ(c.utc_s(), DEC_15_2026_UTC + 1);
}

TEST(RenaultZoeGen2Clock, DoesNotGoBackWhenThePacksSavedTimeIsReset) {
  Clock c;
  c.set_pack_saved_minutes(2886461);
  c.tick(0);
  const uint32_t before = c.seconds_since_epoch();
  c.set_pack_saved_minutes(0);  // NVROL reset while running
  c.tick(0);
  EXPECT_EQ(c.seconds_since_epoch(), before + 1);
}

TEST(RenaultZoeGen2Clock, MovesForwardWhenThePackSavesALaterTime) {
  Clock c;
  c.set_pack_saved_minutes(2886461);
  c.tick(0);
  c.set_pack_saved_minutes(2886461 + 1440);  // The pack reports a time a day later
  c.tick(0);
  EXPECT_EQ(c.minutes_since_epoch(), 2886461u + 1440 + 1);
}

TEST(RenaultZoeGen2Clock, StartsFromTheTimeSentBeforeARestart) {
  // A restart of the firmware: the pack stayed powered and last saw December 15, not its saved
  // August 25, and there is no real time
  const uint32_t sent_before = (uint32_t)(DEC_15_2026_UTC - Clock::PRODUCTION_UTC_S);
  Clock c;
  c.set_restart_floor(sent_before);
  c.tick(0);
  EXPECT_FALSE(c.known());  // Still waits for the pack's saved time first
  c.set_pack_saved_minutes(2886461);
  c.tick(0);
  EXPECT_EQ(c.time_source(), Clock::Source::KeptThroughRestart);
  EXPECT_EQ(c.seconds_since_epoch(), sent_before);
  c.tick(0);
  EXPECT_EQ(c.seconds_since_epoch(), sent_before + 1);
}

TEST(RenaultZoeGen2Clock, IgnoresATimeKeptThroughARestartBehindThePack) {
  Clock c;
  c.set_restart_floor(2886000u * 60);  // Before the pack's saved time
  c.set_pack_saved_minutes(2886461);
  c.tick(0);
  EXPECT_EQ(c.time_source(), Clock::Source::PackSaved);
  EXPECT_EQ(c.minutes_since_epoch(), 2886462u);
}

TEST(RenaultZoeGen2Clock, ALaterRealTimeWinsOverTheTimeKeptThroughARestart) {
  Clock c;
  c.set_restart_floor((uint32_t)(DEC_15_2026_UTC - Clock::PRODUCTION_UTC_S) - 3600);
  c.set_pack_saved_minutes(2886461);
  c.tick(DEC_15_2026_UTC);
  EXPECT_EQ(c.time_source(), Clock::Source::RealTime);
  EXPECT_EQ(c.utc_s(), DEC_15_2026_UTC);
}

TEST(RenaultZoeGen2Clock, ReadsTheBuildDate) {
  EXPECT_EQ(Clock::utc_from_build_date("Dec 15 2026"), DEC_15_2026_UTC - 12 * 3600);
  EXPECT_EQ(Clock::utc_from_build_date("Jan  1 1970"), 0u);
  EXPECT_EQ(Clock::utc_from_build_date("Feb 29 2028"), 1835395200u);
  EXPECT_EQ(Clock::utc_from_build_date("Mar  1 2025"), 1740787200u);
  EXPECT_EQ(Clock::utc_from_build_date("Foo 15 2026"), 0u);
  EXPECT_EQ(Clock::utc_from_build_date("Dec 15 20x6"), 0u);
  EXPECT_EQ(Clock::utc_from_build_date(""), 0u);
  EXPECT_GT(Clock::utc_from_build_date(__DATE__), 1735689600u);  // This build: after 2025
}

TEST(RenaultZoeGen2Clock, IgnoresARealTimeFarInTheFuture) {
  Clock c;
  c.set_latest_real_utc(DEC_15_2026_UTC + Clock::MAX_AHEAD_OF_BUILD_S);
  c.set_pack_saved_minutes(2886461);
  c.tick(4102444800ull);  // 2100-01-01: a broken inverter clock
  EXPECT_EQ(c.time_source(), Clock::Source::PackSaved);
  EXPECT_EQ(c.minutes_since_epoch(), 2886462u);
  c.tick(DEC_15_2026_UTC);  // A right time later still counts
  EXPECT_EQ(c.time_source(), Clock::Source::RealTime);
  EXPECT_EQ(c.utc_s(), DEC_15_2026_UTC);
}

TEST(RenaultZoeGen2Clock, TakesARealTimeUpToTheLimit) {
  Clock c;
  const uint64_t limit = DEC_15_2026_UTC + Clock::MAX_AHEAD_OF_BUILD_S;
  c.set_latest_real_utc(limit);
  c.set_pack_saved_minutes(2886461);
  c.tick(limit + 1);
  EXPECT_EQ(c.time_source(), Clock::Source::PackSaved);
  c.tick(limit);
  EXPECT_EQ(c.time_source(), Clock::Source::RealTime);
  EXPECT_EQ(c.utc_s(), limit);
}

TEST(RenaultZoeGen2Clock, LimitsByDefaultFromTheBuildDate) {
  Clock c;
  c.set_pack_saved_minutes(2886461);
  c.tick(Clock::utc_from_build_date(__DATE__) + Clock::MAX_AHEAD_OF_BUILD_S + 86400);
  EXPECT_EQ(c.time_source(), Clock::Source::PackSaved);
  c.tick(Clock::utc_from_build_date(__DATE__) + 86400);
  EXPECT_EQ(c.time_source(), Clock::Source::RealTime);
}
