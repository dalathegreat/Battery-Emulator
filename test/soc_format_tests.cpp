#include <gtest/gtest.h>
#include "../Software/src/devboard/webserver/soc_format.h"

static std::string soc_text(uint16_t pptt, bool whole_percent) {
  char buf[8];
  format_soc_pptt(buf, sizeof(buf), pptt, whole_percent);
  return buf;
}

TEST(SocFormatTest, OneDecimalHasNoTrailingZeroDigit) {
  EXPECT_EQ(soc_text(2430, false), "24.3");
  EXPECT_EQ(soc_text(2460, false), "24.6");
  EXPECT_EQ(soc_text(2400, false), "24.0");
  EXPECT_EQ(soc_text(0, false), "0.0");
  EXPECT_EQ(soc_text(10000, false), "100.0");
}

TEST(SocFormatTest, FinerThanTenthsRoundsToNearest) {
  EXPECT_EQ(soc_text(2434, false), "24.3");
  EXPECT_EQ(soc_text(2435, false), "24.4");
  EXPECT_EQ(soc_text(9995, false), "100.0");
}

TEST(SocFormatTest, WholePercentShowsNoDecimals) {
  EXPECT_EQ(soc_text(2400, true), "24");
  EXPECT_EQ(soc_text(0, true), "0");
  EXPECT_EQ(soc_text(10000, true), "100");
}
