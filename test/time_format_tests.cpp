#include <gtest/gtest.h>

#include <time.h>
#include <string>

#include <WString.h>  // From test/emul, for time_format.h
#include "../Software/src/devboard/utils/time_format.h"

namespace {

std::string utc_timestamp(uint64_t utc_ms) {
  char out[25];
  format_utc_timestamp(out, sizeof(out), utc_ms);
  return out;
}

}  // namespace

TEST(FormatUtcTimestamp, IsAnRfc5424TimestampInUtc) {
  EXPECT_EQ(utc_timestamp(0), "1970-01-01T00:00:00.000Z");
  EXPECT_EQ(utc_timestamp(1794299900123), "2026-11-10T08:38:20.123Z");
  EXPECT_EQ(utc_timestamp(1835481599999), "2028-02-29T23:59:59.999Z");
  EXPECT_EQ(utc_timestamp(4107542400000), "2100-03-01T00:00:00.000Z");
}

// As the general log has it: without the year, and with the space before the message
TEST(FormatUtcTimestamp, IsMonthDayAndTimeForTheGeneralLog) {
  char out[20];
  EXPECT_EQ(format_utc_timestamp(out, sizeof(out), 1794299900123, true), 19);
  EXPECT_STREQ(out, "11.10 08:38:20.123 ");
  format_utc_timestamp(out, sizeof(out), 1835481599999, true);
  EXPECT_STREQ(out, "02.29 23:59:59.999 ");
}

// Every day up to 2200, leap years and the 2100 that is not one included, against the host's gmtime_r()
TEST(FormatUtcTimestamp, MatchesGmtime) {
  for (uint64_t day = 0; day < 84000; day++) {
    const uint64_t utc_ms = day * 86400000 + 45296789;  // 12:34:56.789
    const time_t s = utc_ms / 1000;
    struct tm t;
    gmtime_r(&s, &t);
    char expected[64];
    snprintf(expected, sizeof(expected), "%04d-%02d-%02dT12:34:56.789Z", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    ASSERT_EQ(utc_timestamp(utc_ms), expected) << "day " << day;
  }
}
