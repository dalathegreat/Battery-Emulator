#include <gtest/gtest.h>
#include "../Software/src/devboard/webserver/soc_format.h"

static std::string soc_text(uint16_t pptt, uint8_t precision) {
  char buf[8];
  format_soc_pptt(buf, sizeof(buf), pptt, precision);
  return buf;
}

TEST(SocFormatTest, OneDecimalHasNoTrailingZeroDigit) {
  EXPECT_EQ(soc_text(2430, 1), "24.3");
  EXPECT_EQ(soc_text(2460, 1), "24.6");
  EXPECT_EQ(soc_text(2400, 1), "24.0");
  EXPECT_EQ(soc_text(0, 1), "0.0");
  EXPECT_EQ(soc_text(10000, 1), "100.0");
}

TEST(SocFormatTest, FinerThanTenthsRoundsToNearest) {
  EXPECT_EQ(soc_text(2434, 1), "24.3");
  EXPECT_EQ(soc_text(2435, 1), "24.4");
  EXPECT_EQ(soc_text(9994, 1), "99.9");
  EXPECT_EQ(soc_text(9995, 1), "100.0");
}

TEST(SocFormatTest, WholePercentShowsNoDecimals) {
  EXPECT_EQ(soc_text(2400, 0), "24");
  EXPECT_EQ(soc_text(0, 0), "0");
  EXPECT_EQ(soc_text(10000, 0), "100");
  EXPECT_EQ(soc_text(2449, 0), "24");
  EXPECT_EQ(soc_text(2450, 0), "25");
}

TEST(SocFormatTest, TwoDecimalsKeepTrailingZeros) {
  EXPECT_EQ(soc_text(2437, 2), "24.37");
  EXPECT_EQ(soc_text(2430, 2), "24.30");
  EXPECT_EQ(soc_text(2400, 2), "24.00");
  EXPECT_EQ(soc_text(5, 2), "0.05");
  EXPECT_EQ(soc_text(0, 2), "0.00");
  EXPECT_EQ(soc_text(10000, 2), "100.00");
}

TEST(SocFormatTest, LargestValueFitsTheBuffer) {
  EXPECT_EQ(soc_text(65535, 0), "655");
  EXPECT_EQ(soc_text(65535, 1), "655.4");
  EXPECT_EQ(soc_text(65535, 2), "655.35");
}
