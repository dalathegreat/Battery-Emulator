#include <gtest/gtest.h>
#include <cstring>

#include "../Software/src/devboard/display/display_modes.h"

namespace {

void expect_row(const char* row, const char* text) {
  ASSERT_NE(row, nullptr);
  ASSERT_EQ(std::strlen(row), 21u);
  ASSERT_EQ(std::strncmp(row, text, std::strlen(text)), 0);
  for (size_t i = std::strlen(text); i < 21; i++) {
    EXPECT_EQ(row[i], ' ') << text;
  }
}

}  // namespace

TEST(DisplayModeTests, MissingAndUnknownValuesAreStatus) {
  EXPECT_EQ(display_mode_from_raw(0), DisplayMode::Status);
  EXPECT_EQ(display_mode_from_raw(4), DisplayMode::Status);
  EXPECT_EQ(display_mode_from_raw(99), DisplayMode::Status);
  EXPECT_EQ(display_mode_from_raw(0xFFFFFFFFu), DisplayMode::Status);
}

TEST(DisplayModeTests, KnownValuesRoundTrip) {
  EXPECT_EQ(display_mode_from_raw(1), DisplayMode::Health);
  EXPECT_EQ(display_mode_from_raw(2), DisplayMode::CellBars);
  EXPECT_EQ(display_mode_from_raw(3), DisplayMode::Cycle);
}

TEST(DisplayCycleTests, StatusStaysForOneRoundOfItsPages) {
  EXPECT_EQ(DISPLAY_CYCLE_PAGE_MS, 5000u);
  const uint32_t status_ms = status_dwell_ms(1);
  ASSERT_EQ(status_ms, 12000u);
  EXPECT_EQ(display_cycle_page(0, status_ms), DisplayMode::Status);
  EXPECT_EQ(display_cycle_page(status_ms - 1, status_ms), DisplayMode::Status);
  EXPECT_EQ(display_cycle_page(status_ms, status_ms), DisplayMode::Health);
  EXPECT_EQ(display_cycle_page(status_ms + DISPLAY_CYCLE_PAGE_MS - 1, status_ms), DisplayMode::Health);
  EXPECT_EQ(display_cycle_page(status_ms + DISPLAY_CYCLE_PAGE_MS, status_ms), DisplayMode::CellBars);
  EXPECT_EQ(display_cycle_page(status_ms + DISPLAY_CYCLE_PAGE_MS * 2 - 1, status_ms), DisplayMode::CellBars);
  EXPECT_EQ(display_cycle_page(status_ms + DISPLAY_CYCLE_PAGE_MS * 2, status_ms), DisplayMode::Status);
  EXPECT_EQ(display_cycle_page(status_ms * 2 + DISPLAY_CYCLE_PAGE_MS * 2, status_ms), DisplayMode::Health);

  // A large elapsed value stays on the same ring.
  const uint32_t period = status_ms + DISPLAY_CYCLE_PAGE_MS * 2;
  const uint32_t near_wrap = 0xFFFFF000u;
  EXPECT_EQ(display_cycle_page(near_wrap, status_ms), display_cycle_page(near_wrap % period, status_ms));
}

TEST(DisplayCycleTests, StatusTimeGrowsWithThePackCount) {
  EXPECT_EQ(status_dwell_ms(0), 12000u);
  EXPECT_EQ(status_dwell_ms(1), 12000u);
  EXPECT_EQ(status_dwell_ms(2), 21000u);
  EXPECT_EQ(status_dwell_ms(3), 30000u);

  const uint32_t two = status_dwell_ms(2);
  EXPECT_EQ(display_cycle_page(two - 1, two), DisplayMode::Status);
  EXPECT_EQ(display_cycle_page(two, two), DisplayMode::Health);
  EXPECT_EQ(display_cycle_page(two + DISPLAY_CYCLE_PAGE_MS, two), DisplayMode::CellBars);
}

TEST(StatusPageTests, OneBatteryShowsEachPageThenTheLimits) {
  const StatusPage expected[] = {StatusPage::VoltageEnergy, StatusPage::CellRange, StatusPage::Temperature,
                                 StatusPage::Limits};
  for (uint32_t i = 0; i < 4; i++) {
    const StatusSlot first = status_page_slot(i * STATUS_PAGE_MS, 1);
    const StatusSlot last = status_page_slot((i + 1) * STATUS_PAGE_MS - 1, 1);
    EXPECT_EQ(first.page, expected[i]) << i;
    EXPECT_EQ(last.page, expected[i]) << i;
    EXPECT_EQ(first.battery, 0) << i;
  }
  EXPECT_EQ(status_page_slot(4 * STATUS_PAGE_MS, 1).page, StatusPage::VoltageEnergy);
}

TEST(StatusPageTests, PacksTakeTurnsAndLimitsComeOnce) {
  struct {
    StatusPage page;
    uint8_t battery;
  } expected[] = {
      {StatusPage::VoltageEnergy, 0}, {StatusPage::VoltageEnergy, 1}, {StatusPage::CellRange, 0},
      {StatusPage::CellRange, 1},     {StatusPage::Temperature, 0},   {StatusPage::Temperature, 1},
      {StatusPage::Limits, 0},
  };
  for (uint32_t i = 0; i < 7; i++) {
    const StatusSlot slot = status_page_slot(i * STATUS_PAGE_MS + 1500, 2);
    EXPECT_EQ(slot.page, expected[i].page) << i;
    EXPECT_EQ(slot.battery, expected[i].battery) << i;
  }
  EXPECT_EQ(status_page_slot(7 * STATUS_PAGE_MS, 2).page, StatusPage::VoltageEnergy);

  // Three packs: limits is the tenth and last page of the round.
  EXPECT_EQ(status_page_slot(8 * STATUS_PAGE_MS, 3).page, StatusPage::Temperature);
  EXPECT_EQ(status_page_slot(8 * STATUS_PAGE_MS, 3).battery, 2);
  EXPECT_EQ(status_page_slot(9 * STATUS_PAGE_MS, 3).page, StatusPage::Limits);
  EXPECT_EQ(status_page_slot(10 * STATUS_PAGE_MS, 3).page, StatusPage::VoltageEnergy);
}

TEST(StatusFormatTests, PowerRowMatchesTheMockup) {
  char field[STATUS_FIELD_COLS + 1];
  format_power_row(field, 123, 4850, 0);
  EXPECT_STREQ(field, " +12.3A  +4850W");
  format_power_row(field, 305, 11250, 0);
  EXPECT_STREQ(field, " +30.5A +11250W");
}

TEST(StatusFormatTests, PowerRowSignsAndRanges) {
  char field[STATUS_FIELD_COLS + 1];
  format_power_row(field, -123, -4850, 0);
  EXPECT_STREQ(field, " -12.3A  -4850W");
  format_power_row(field, 0, 0, 0);
  EXPECT_STREQ(field, " 0.0A        0W");
  format_power_row(field, 5, 3, 0);
  EXPECT_STREQ(field, " +0.5A      +3W");
  format_power_row(field, -999, -99999, 0);
  EXPECT_STREQ(field, " -99.9A -99999W");
  // Tenths stay at 100 A and up while a blank column is left before the watts.
  format_power_row(field, -1234, -9999, 0);
  EXPECT_STREQ(field, " -123.4A -9999W");
  format_power_row(field, -1234, -100499, 0);
  EXPECT_STREQ(field, " -123.4A -100kW");
  // Otherwise whole amps.
  format_power_row(field, -1234, -12500, 0);
  EXPECT_STREQ(field, " -123A  -12500W");
  format_power_row(field, 32767, 2147483647, 0);
  EXPECT_STREQ(field, " +999A   +999kW");
  format_power_row(field, -32768, -2147483647 - 1, 0);
  EXPECT_STREQ(field, " -999A   -999kW");
}

TEST(StatusFormatTests, PowerRowWithSeveralPacks) {
  char field[STATUS_FIELD_COLS + 1];
  format_power_row(field, 123, 4850, 1);
  EXPECT_STREQ(field, "1 +12.3A +4850W");
  format_power_row(field, 999, 9999, 1);
  EXPECT_STREQ(field, "1 +99.9A +9999W");
  format_power_row(field, 0, 0, 1);
  EXPECT_STREQ(field, "1 0.0A       0W");
  // kW from 10 kW.
  format_power_row(field, -876, -12500, 2);
  EXPECT_STREQ(field, "2 -87.6A  -13kW");
  format_power_row(field, 4, -10000, 3);
  EXPECT_STREQ(field, "3 +0.4A   -10kW");
  // 100 A and up keeps its tenths when they fit.
  format_power_row(field, -1234, -45000, 3);
  EXPECT_STREQ(field, "3 -123.4A -45kW");
  format_power_row(field, -1234, -999, 2);
  EXPECT_STREQ(field, "2 -123.4A -999W");
  // and drops them when they don't.
  format_power_row(field, -1234, -9999, 3);
  EXPECT_STREQ(field, "3 -123A  -9999W");
  format_power_row(field, -32768, 2147483647, 3);
  EXPECT_STREQ(field, "3 -999A  +999kW");
}

TEST(StatusFormatTests, PackLabelBoxIsWhiteOnAllFourSidesWithAGapBelow) {
  for (uint8_t digit = 0; digit < 10; digit++) {
    uint8_t px[PACK_LABEL_PX];
    pack_label_columns(px, digit);
    EXPECT_EQ(px[0], 0x7F) << (int)digit;  // white left column
    EXPECT_EQ(px[6], 0x7F) << (int)digit;  // white right column
    int dark = 0;
    for (size_t i = 0; i < 7; i++) {
      EXPECT_TRUE(px[i] & 0x01) << (int)digit << " col " << i;   // white top row
      EXPECT_TRUE(px[i] & 0x40) << (int)digit << " col " << i;   // white bottom row of the box
      EXPECT_FALSE(px[i] & 0x80) << (int)digit << " col " << i;  // blank row before the next text row
      for (int bit = 1; bit < 6; bit++) {
        dark += !(px[i] & (1 << bit));
      }
    }
    EXPECT_GT(dark, 0) << (int)digit;  // the digit shows
    for (size_t i = 7; i < PACK_LABEL_PX; i++) {
      EXPECT_EQ(px[i], 0x00) << (int)digit << " col " << i;  // the space after the box stays blank
    }
  }
}

TEST(StatusFormatTests, PackLabelDigitsDiffer) {
  for (uint8_t a = 0; a < 10; a++) {
    for (uint8_t b = a + 1; b < 10; b++) {
      EXPECT_NE(memcmp(PACK_DIGITS_5X5[a], PACK_DIGITS_5X5[b], 5), 0) << (int)a << " vs " << (int)b;
    }
  }
}

TEST(StatusFormatTests, PackLabelOne) {
  uint8_t px[PACK_LABEL_PX];
  pack_label_columns(px, 1);
  const uint8_t expected[PACK_LABEL_PX] = {0x7F, 0x7F, 0x5B, 0x41, 0x5F, 0x7F, 0x7F, 0, 0, 0, 0, 0};
  EXPECT_EQ(memcmp(px, expected, PACK_LABEL_PX), 0);
}

TEST(StatusFormatTests, CellRangeMatchesTheMockups) {
  char field[STATUS_FIELD_COLS + 1];
  format_cell_range(field, 3912, 3924);
  EXPECT_STREQ(field, "3912-3924 12mV ");
  format_cell_range(field, 3812, 3924);
  EXPECT_STREQ(field, "3812-3924 112m ");
  format_cell_range(field, 2900, 3924);
  EXPECT_STREQ(field, "2900-3924 1024m");
}

TEST(StatusFormatTests, CellRangeEdges) {
  char field[STATUS_FIELD_COLS + 1];
  format_cell_range(field, 3900, 3999);
  EXPECT_STREQ(field, "3900-3999 99mV ");
  format_cell_range(field, 3900, 4000);
  EXPECT_STREQ(field, "3900-4000 100m ");
  format_cell_range(field, 3700, 3700);
  EXPECT_STREQ(field, "3700-3700 0mV  ");
  format_cell_range(field, 1000, 9999);
  EXPECT_STREQ(field, "1000-9999 8999m");
  // No reading, or one that cannot be a cell.
  format_cell_range(field, 0, 0);
  EXPECT_STREQ(field, "--             ");
  format_cell_range(field, 0, 3924);
  EXPECT_STREQ(field, "--             ");
  format_cell_range(field, 3924, 3912);
  EXPECT_STREQ(field, "--             ");
  format_cell_range(field, 3900, 10000);
  EXPECT_STREQ(field, "--             ");
}

TEST(StatusFormatTests, LimitsMatchTheMockups) {
  char field[STATUS_FIELD_COLS + 1];
  format_limits(field, 300, 300);
  EXPECT_STREQ(field, "Chg:30A Dis:30A");
  format_limits(field, 300, 1500);
  EXPECT_STREQ(field, "Chg:30A Dis150A");
  format_limits(field, 1500, 1500);
  EXPECT_STREQ(field, "Chg150A Dis150A");
}

TEST(StatusFormatTests, LimitsEdges) {
  char field[STATUS_FIELD_COLS + 1];
  format_limits(field, 0, 50);
  EXPECT_STREQ(field, "Chg: 0A Dis: 5A");
  format_limits(field, 994, 995);
  EXPECT_STREQ(field, "Chg:99A Dis100A");
  format_limits(field, 9994, 65535);
  EXPECT_STREQ(field, "Chg999A Dis999A");
}

TEST(HealthFormatTests, HalfUpBoundaries) {
  EXPECT_EQ(round_half_up(149, 100), 1u);  // 1.49
  EXPECT_EQ(round_half_up(150, 100), 2u);  // 1.50
  EXPECT_EQ(round_half_up(0, 10), 0u);
}

TEST(HealthFormatTests, MockFrameAndFullPrecisionCac) {
  HealthInputs in{};
  in.soc = true;
  in.soc_pptt = 7200;
  in.capacity = true;
  in.capacity_x10 = 821;
  in.soh = true;
  in.soh_current_x10 = 821;
  in.soh_new_x10 = 1000;
  in.imbalance = true;
  in.imbalance_mV = 18;
  // 178.4-181.6 Ah. Rounded endpoints would be 178 and 182 (delta 4); the real delta is 3.2 Ah.
  in.cac = true;
  in.cac_min_x10 = 1784;
  in.cac_max_x10 = 1816;
  in.cac_avg_x10 = 1800;
  in.socimb = true;
  in.soc_min_x10 = 710;
  in.soc_max_x10 = 720;

  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[0], "SOC 72%");
  expect_row(rows.line[1], "CAPACITY 82.1kWh");
  expect_row(rows.line[2], "SOH 82% (82.1/100kWh)");
  expect_row(rows.line[3], "CELL IMBAL 18mV");
  expect_row(rows.line[4], "CAC 178 - 182Ah");
  expect_row(rows.line[5], "CAC IMBAL 3Ah  2%");
  expect_row(rows.line[6], "SOC IMBAL 1%");
  expect_row(rows.line[7], "");
}

TEST(HealthFormatTests, CacPercentUsesUnroundedDeltaAndAverage) {
  HealthInputs in{};
  in.cac = true;
  in.cac_min_x10 = 1784;
  in.cac_max_x10 = 1816;
  // 3.2 / 213.4 Ah = 1.499% -> 1. Subtracting the rounded endpoints (4 Ah) would show 2%.
  in.cac_avg_x10 = 2134;
  in.socimb = true;
  in.soc_min_x10 = 104;  // 10.4%
  in.soc_max_x10 = 116;  // 11.6%; delta 1.2 -> 1, not 12-10

  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[4], "CAC 178 - 182Ah");
  expect_row(rows.line[5], "CAC IMBAL 3Ah  1%");
  expect_row(rows.line[6], "SOC IMBAL 1%");
}

TEST(HealthFormatTests, ValidZeroAndUnavailable) {
  HealthInputs zeros{};
  zeros.soc = true;
  zeros.soc_pptt = 0;
  zeros.imbalance = true;
  zeros.imbalance_mV = 0;
  zeros.socimb = true;
  zeros.soc_min_x10 = 500;
  zeros.soc_max_x10 = 500;

  HealthRows rows{};
  format_health(zeros, rows);
  expect_row(rows.line[0], "SOC 0%");
  expect_row(rows.line[1], "CAPACITY --");
  expect_row(rows.line[2], "SOH --");
  expect_row(rows.line[3], "CELL IMBAL 0mV");
  expect_row(rows.line[4], "CAC --");
  expect_row(rows.line[5], "CAC IMBAL --");
  expect_row(rows.line[6], "SOC IMBAL 0%");

  HealthInputs none{};
  format_health(none, rows);
  expect_row(rows.line[0], "SOC --");
  expect_row(rows.line[3], "CELL IMBAL --");
  expect_row(rows.line[6], "SOC IMBAL --");
}

TEST(HealthFormatTests, SohDropsParensWhenFullLineDoesNotFit) {
  HealthInputs in{};
  in.soh = true;
  // "SOH 100% (82.1/82.5kWh)" is 23 chars. 82.1/82.5 is 99.5% -> 100.
  in.soh_current_x10 = 821;
  in.soh_new_x10 = 825;

  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[2], "SOH 100% 82.1/82.5");
}

TEST(HealthFormatTests, RejectsReversedCacAndOverlongSoh) {
  HealthInputs in{};
  in.cac = true;
  in.cac_min_x10 = 1816;
  in.cac_max_x10 = 1784;
  in.cac_avg_x10 = 1800;
  in.soh = true;
  in.soh_current_x10 = 381;  // "SOH 4% (38.1/999.9kWh)" is 22 chars; drop parens+unit.
  in.soh_new_x10 = 9999;

  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[2], "SOH 4% 38.1/999.9");
  expect_row(rows.line[4], "CAC --");
  expect_row(rows.line[5], "CAC IMBAL --");
}

TEST(HealthFormatTests, CacPercentUnavailableWhenAverageMissing) {
  HealthInputs in{};
  in.cac = true;
  in.cac_min_x10 = 1780;
  in.cac_max_x10 = 1820;
  in.cac_avg_x10 = 0;

  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[4], "CAC 178 - 182Ah");
  expect_row(rows.line[5], "CAC IMBAL 4Ah --%");
}

TEST(HealthFormatTests, CacImbalanceTwoDigitValuesFit) {
  HealthInputs in{};
  in.cac = true;
  // "CAC IMBAL 12Ah  7%" is 17 characters, so no shortened label is needed.
  in.cac_min_x10 = 1780;
  in.cac_max_x10 = 1900;
  in.cac_avg_x10 = 1800;

  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[5], "CAC IMBAL 12Ah  7%");
}

TEST(HealthFormatTests, SocRoundsHalfUp) {
  HealthInputs in{};
  in.soc = true;
  in.soc_pptt = 7249;
  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[0], "SOC 72%");
  in.soc_pptt = 7250;
  format_health(in, rows);
  expect_row(rows.line[0], "SOC 73%");
  in.soc_pptt = 10000;
  format_health(in, rows);
  expect_row(rows.line[0], "SOC 100%");
}

TEST(HealthFormatTests, HoldKeepsEachFieldForThirtyMinutes) {
  HealthHold hold{};
  HealthInputs live{};
  live.soc = true;
  live.soc_pptt = 7200;
  live.imbalance = true;
  live.imbalance_mV = 0;

  const uint32_t t0 = 1000;
  HealthInputs shown = health_hold_step(hold, live, t0);
  EXPECT_TRUE(shown.soc);
  EXPECT_EQ(shown.soc_pptt, 7200);
  EXPECT_TRUE(shown.imbalance);
  EXPECT_EQ(shown.imbalance_mV, 0u);
  EXPECT_FALSE(shown.cac);

  HealthInputs gone{};
  shown = health_hold_step(hold, gone, t0 + DISPLAY_VALUE_HOLD_MS);
  EXPECT_TRUE(shown.soc);
  EXPECT_EQ(shown.soc_pptt, 7200);
  EXPECT_TRUE(shown.imbalance);

  shown = health_hold_step(hold, gone, t0 + DISPLAY_VALUE_HOLD_MS + 1);
  EXPECT_FALSE(shown.soc);
  EXPECT_FALSE(shown.imbalance);
  EXPECT_FALSE(shown.capacity);
}

TEST(CellBarTests, HeaderMatchesMock) {
  char line[22];
  ASSERT_TRUE(format_cell_header(line, 3912, 3930));
  EXPECT_STREQ(line, "3.912-3.930V  18mV");
  ASSERT_TRUE(format_cell_header(line, 3912, 3912));
  EXPECT_STREQ(line, "3.912-3.912V  0mV");
}

// Same scale as the web cell monitor: bottom = min - 20 mV, top = max + 20 mV, 10% floor.
TEST(CellBarTests, ScaleIsTheWebCellMonitorScale) {
  const uint16_t mv[] = {3912, 3920, 0, 3912};
  const CellScale scale = cell_voltage_scale(mv, 4);
  EXPECT_TRUE(scale.have);
  EXPECT_EQ(scale.min_mV, 3912);
  EXPECT_EQ(scale.max_mV, 3920);
  EXPECT_EQ(scale.span_mV, 48u);
  EXPECT_EQ(cell_bar_height(0, scale), CELL_BAR_DOT_PX);
}

TEST(CellBarTests, HeightsMatchTheMockups) {
  struct Case {
    uint16_t min_mV;
    uint16_t max_mV;
    uint8_t low_px;
    uint8_t high_px;
  };
  // NCA/NCM mid SOC, NCA/NCM low SOC, LFP.
  const Case cases[] = {{3860, 3915, 16, 45}, {3430, 3470, 18, 43}, {3292, 3308, 24, 38}};
  for (const Case& c : cases) {
    const uint16_t mv[] = {c.min_mV, c.max_mV};
    const CellScale scale = cell_voltage_scale(mv, 2);
    EXPECT_EQ(cell_bar_height(c.min_mV, scale), c.low_px) << c.min_mV;
    EXPECT_EQ(cell_bar_height(c.max_mV, scale), c.high_px) << c.max_mV;
  }
}

TEST(CellBarTests, EqualCellsSitAtMidHeight) {
  const uint16_t mv[] = {3912, 3912, 3912};
  const CellScale scale = cell_voltage_scale(mv, 3);
  EXPECT_EQ(scale.span_mV, 40u);
  // 20 + 180 * 20 / 40 = 110 of 200 on the web, 30.8 of 56 here.
  EXPECT_EQ(cell_bar_height(3912, scale), 31);
}

TEST(CellBarTests, BarsStayBetweenTheFloorAndFullHeight) {
  for (uint16_t delta = 0; delta <= 3000; delta++) {
    const uint16_t mv[] = {2500, (uint16_t)(2500 + delta)};
    const CellScale scale = cell_voltage_scale(mv, 2);
    uint8_t last = 0;
    for (uint16_t v = 2500; v <= 2500 + delta; v++) {
      const uint8_t h = cell_bar_height(v, scale);
      ASSERT_GE(h, 6) << delta << " " << v;
      ASSERT_LE(h, CELL_BAR_PX) << delta << " " << v;
      ASSERT_GE(h, last) << delta << " " << v;
      last = h;
    }
  }
}

TEST(CellBarTests, ColumnsAreCenteredWithNoGaps) {
  uint16_t mv[128];
  for (int i = 0; i < 128; i++) {
    mv[i] = 4000;
  }
  uint8_t column[128];

  auto expect_centered = [&](uint16_t count, uint16_t origin) {
    ASSERT_TRUE(layout_cell_bars(mv, count, column));
    if (origin > 0) {
      EXPECT_EQ(column[origin - 1], 0);
    }
    for (uint16_t x = origin; x < origin + count; x++) {
      EXPECT_GT(column[x], CELL_BAR_DOT_PX) << x;
    }
    if (origin + count < 128) {
      EXPECT_EQ(column[origin + count], 0);
    }
  };

  expect_centered(96, 16);
  expect_centered(84, 22);
  expect_centered(83, 22);
  expect_centered(108, 10);
  expect_centered(110, 9);

  mv[3] = 0;
  ASSERT_TRUE(layout_cell_bars(mv, 96, column));
  EXPECT_EQ(column[16 + 3], CELL_BAR_DOT_PX);
  EXPECT_GT(column[16], CELL_BAR_DOT_PX);
}

TEST(CellBarTests, MissingPackAndThirtyMinuteHold) {
  uint8_t column[128] = {};
  const uint16_t zeros[8] = {};
  EXPECT_FALSE(layout_cell_bars(zeros, 8, column));
  EXPECT_FALSE(layout_cell_bars(nullptr, 0, column));

  CellHold hold{};
  const uint16_t cells[] = {3912, 3930, 0, 3920};
  EXPECT_TRUE(cell_hold_step(hold, true, cells, 4, 50));
  EXPECT_EQ(hold.count, 4u);
  EXPECT_TRUE(cell_hold_step(hold, false, nullptr, 0, 50 + DISPLAY_VALUE_HOLD_MS));
  EXPECT_TRUE(hold.known);
  EXPECT_EQ(hold.mv[1], 3930);
  EXPECT_FALSE(cell_hold_step(hold, false, nullptr, 0, 50 + DISPLAY_VALUE_HOLD_MS + 1));
  EXPECT_FALSE(hold.known);
  EXPECT_EQ(hold.count, 0u);
}

TEST(HealthFormatTests, HoldSurvivesMillisWrap) {
  HealthHold hold{};
  HealthInputs live{};
  live.capacity = true;
  live.capacity_x10 = 821;
  const uint32_t t0 = 0xFFFF0000u;
  HealthInputs shown = health_hold_step(hold, live, t0);
  EXPECT_TRUE(shown.capacity);

  HealthInputs gone{};
  const uint32_t at_limit = t0 + DISPLAY_VALUE_HOLD_MS;
  shown = health_hold_step(hold, gone, at_limit);
  EXPECT_TRUE(shown.capacity);
  EXPECT_EQ(shown.capacity_x10, 821);
  shown = health_hold_step(hold, gone, at_limit + 1);
  EXPECT_FALSE(shown.capacity);
}
