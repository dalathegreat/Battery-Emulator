#include <gtest/gtest.h>
#include <cstring>
#include <vector>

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

namespace {

struct Line {
  StatusPage page;
  uint8_t battery;
  DisplayMode lower;
  uint32_t dwell_ms;
};

// Walks one round from its start and returns each line with the time it stayed up.
std::vector<Line> walk_round(uint32_t packs, bool health, bool cell_bars) {
  std::vector<Line> lines;
  const uint32_t round_ms = status_round_ms(packs, health, cell_bars);
  for (uint32_t t = 0; t < round_ms;) {
    const StatusSlot slot = status_page_slot(t, packs, health, cell_bars);
    uint32_t end = t + 1;
    while (end < round_ms && status_page_slot(end, packs, health, cell_bars).index == slot.index) {
      end++;
    }
    // The line is the same from its first to its last millisecond.
    const StatusSlot last = status_page_slot(end - 1, packs, health, cell_bars);
    EXPECT_EQ(last.page, slot.page);
    EXPECT_EQ(last.battery, slot.battery);
    EXPECT_EQ(last.lower, slot.lower);
    EXPECT_EQ(slot.index, lines.size());
    EXPECT_EQ(end - t, slot.dwell_ms);
    lines.push_back({slot.page, slot.battery, slot.lower, end - t});
    t = end;
  }
  return lines;
}

void expect_line(const Line& line, StatusPage page, uint8_t battery, DisplayMode lower, uint32_t dwell_ms) {
  EXPECT_EQ(line.page, page);
  EXPECT_EQ(line.battery, battery);
  EXPECT_EQ(line.lower, lower);
  EXPECT_EQ(line.dwell_ms, dwell_ms);
}

}  // namespace

TEST(DisplaySyncTests, NeitherCheckedKeepsStatusOnEveryLine) {
  for (uint32_t packs = 1; packs <= 3; packs++) {
    const std::vector<Line> lines = walk_round(packs, false, false);
    ASSERT_EQ(lines.size(), 3 * packs + 1) << packs;
    for (const Line& line : lines) {
      EXPECT_EQ(line.lower, DisplayMode::Status);
      EXPECT_EQ(line.dwell_ms, 3000u);
    }
    EXPECT_EQ(status_round_ms(packs, false, false), 3000u * (3 * packs + 1));
  }
  EXPECT_EQ(status_round_ms(1, false, false), 12000u);
  EXPECT_EQ(status_round_ms(2, false, false), 21000u);
  EXPECT_EQ(status_round_ms(3, false, false), 30000u);
}

TEST(DisplaySyncTests, HealthShowsForFiveSecondsWithEachPackTemperatureLine) {
  const std::vector<Line> lines = walk_round(2, true, false);
  ASSERT_EQ(lines.size(), 7u);
  expect_line(lines[0], StatusPage::VoltageEnergy, 0, DisplayMode::Status, 3000);
  expect_line(lines[1], StatusPage::CellRange, 0, DisplayMode::Status, 3000);
  expect_line(lines[2], StatusPage::Temperature, 0, DisplayMode::Health, 5000);
  expect_line(lines[3], StatusPage::VoltageEnergy, 1, DisplayMode::Status, 3000);
  expect_line(lines[4], StatusPage::CellRange, 1, DisplayMode::Status, 3000);
  expect_line(lines[5], StatusPage::Temperature, 1, DisplayMode::Health, 5000);
  expect_line(lines[6], StatusPage::Limits, 1, DisplayMode::Status, 3000);
  EXPECT_EQ(status_round_ms(1, true, false), 14000u);
  EXPECT_EQ(status_round_ms(2, true, false), 25000u);
  EXPECT_EQ(status_round_ms(3, true, false), 36000u);
}

TEST(DisplaySyncTests, CellBarsShowForFiveSecondsWithEachPackCellRangeLine) {
  const std::vector<Line> lines = walk_round(2, false, true);
  ASSERT_EQ(lines.size(), 7u);
  expect_line(lines[0], StatusPage::VoltageEnergy, 0, DisplayMode::Status, 3000);
  expect_line(lines[1], StatusPage::CellRange, 0, DisplayMode::CellBars, 5000);
  expect_line(lines[2], StatusPage::Temperature, 0, DisplayMode::Status, 3000);
  expect_line(lines[3], StatusPage::VoltageEnergy, 1, DisplayMode::Status, 3000);
  expect_line(lines[4], StatusPage::CellRange, 1, DisplayMode::CellBars, 5000);
  expect_line(lines[5], StatusPage::Temperature, 1, DisplayMode::Status, 3000);
  expect_line(lines[6], StatusPage::Limits, 1, DisplayMode::Status, 3000);
  EXPECT_EQ(status_round_ms(1, false, true), 14000u);
  EXPECT_EQ(status_round_ms(2, false, true), 25000u);
  EXPECT_EQ(status_round_ms(3, false, true), 36000u);
}

TEST(DisplaySyncTests, BothCheckedShowCellBarsThenHealthForEachPack) {
  const std::vector<Line> lines = walk_round(1, true, true);
  ASSERT_EQ(lines.size(), 4u);
  expect_line(lines[0], StatusPage::VoltageEnergy, 0, DisplayMode::Status, 3000);
  expect_line(lines[1], StatusPage::CellRange, 0, DisplayMode::CellBars, 5000);
  expect_line(lines[2], StatusPage::Temperature, 0, DisplayMode::Health, 5000);
  expect_line(lines[3], StatusPage::Limits, 0, DisplayMode::Status, 3000);

  // Boundaries for one pack: 0-3 Status, 3-8 Cell bars, 8-13 Health, 13-16 Status.
  EXPECT_EQ(status_page_slot(2999, 1, true, true).lower, DisplayMode::Status);
  EXPECT_EQ(status_page_slot(3000, 1, true, true).lower, DisplayMode::CellBars);
  EXPECT_EQ(status_page_slot(7999, 1, true, true).lower, DisplayMode::CellBars);
  EXPECT_EQ(status_page_slot(8000, 1, true, true).lower, DisplayMode::Health);
  EXPECT_EQ(status_page_slot(12999, 1, true, true).lower, DisplayMode::Health);
  EXPECT_EQ(status_page_slot(13000, 1, true, true).lower, DisplayMode::Status);
  EXPECT_EQ(status_page_slot(15999, 1, true, true).page, StatusPage::Limits);
  // The next round starts again on the first line of pack 1.
  EXPECT_EQ(status_page_slot(16000, 1, true, true).page, StatusPage::VoltageEnergy);
  EXPECT_EQ(status_page_slot(16000, 1, true, true).index, 0u);

  EXPECT_EQ(status_round_ms(1, true, true), 16000u);
  EXPECT_EQ(status_round_ms(2, true, true), 29000u);
  EXPECT_EQ(status_round_ms(3, true, true), 42000u);
}

TEST(DisplaySyncTests, LowerViewShowsThePackOnTheTopRow) {
  for (bool health : {false, true}) {
    for (bool cell_bars : {false, true}) {
      const std::vector<Line> lines = walk_round(3, health, cell_bars);
      ASSERT_EQ(lines.size(), 10u);
      for (size_t i = 0; i < lines.size(); i++) {
        const Line& line = lines[i];
        if (line.lower == DisplayMode::CellBars) {
          EXPECT_TRUE(cell_bars);
          EXPECT_EQ(line.page, StatusPage::CellRange) << i;
          EXPECT_EQ(line.battery, i / 3) << i;
        } else if (line.lower == DisplayMode::Health) {
          EXPECT_TRUE(health);
          EXPECT_EQ(line.page, StatusPage::Temperature) << i;
          EXPECT_EQ(line.battery, i / 3) << i;
        }
        if (line.page == StatusPage::Limits) {
          EXPECT_EQ(line.lower, DisplayMode::Status);
          EXPECT_EQ(line.battery, 2);
        }
      }
      uint32_t cell_bar_lines = 0;
      uint32_t health_lines = 0;
      for (const Line& line : lines) {
        cell_bar_lines += line.lower == DisplayMode::CellBars ? 1 : 0;
        health_lines += line.lower == DisplayMode::Health ? 1 : 0;
      }
      EXPECT_EQ(cell_bar_lines, cell_bars ? 3u : 0u);
      EXPECT_EQ(health_lines, health ? 3u : 0u);
      // Pack order on the top row: 1, 1, 1, 2, 2, 2, 3, 3, 3, limits with 3.
      const uint8_t expected_battery[] = {0, 0, 0, 1, 1, 1, 2, 2, 2, 2};
      for (size_t i = 0; i < lines.size(); i++) {
        EXPECT_EQ(lines[i].battery, expected_battery[i]) << i;
      }
    }
  }
}

TEST(DisplaySyncTests, RoundsRepeatAndSurviveTheMillisWrap) {
  const uint32_t round_ms = status_round_ms(3, true, true);
  for (uint32_t t = 0; t < round_ms; t += 250) {
    const StatusSlot a = status_page_slot(t, 3, true, true);
    const StatusSlot b = status_page_slot(t + 5 * round_ms, 3, true, true);
    EXPECT_EQ(a.index, b.index) << t;
    EXPECT_EQ(a.lower, b.lower) << t;
  }
  // elapsed_ms is an unsigned millis difference, so it stays right across the 32-bit wrap.
  const uint32_t origin = 0xFFFFF000u;
  const uint32_t now = origin + 8000u;  // wrapped
  EXPECT_EQ(status_page_slot((uint32_t)(now - origin), 1, true, true).lower, DisplayMode::Health);
}

TEST(StatusPageTests, MoreThanThreePacksAreShownAsThree) {
  // Four or more packs follow the three-pack round, so the pack index never goes past 2.
  EXPECT_EQ(status_round_ms(0, true, true), status_round_ms(1, true, true));
  EXPECT_EQ(status_round_ms(4, true, true), status_round_ms(3, true, true));
  for (uint32_t i = 0; i < 200; i++) {
    const StatusSlot slot = status_page_slot(i * 250, 4, true, true);
    const StatusSlot three = status_page_slot(i * 250, 3, true, true);
    EXPECT_LE(slot.battery, 2) << i;
    EXPECT_EQ(slot.battery, three.battery) << i;
    EXPECT_EQ(slot.page, three.page) << i;
    EXPECT_EQ(status_page_slot(i * 250, 0, false, false).battery, status_page_slot(i * 250, 1, false, false).battery)
        << i;
  }
  EXPECT_EQ(status_page_slot(9 * STATUS_PAGE_MS, 4, false, false).page, StatusPage::Limits);
  EXPECT_EQ(status_page_slot(10 * STATUS_PAGE_MS, 4, false, false).page, StatusPage::VoltageEnergy);
  EXPECT_EQ(status_page_slot(10 * STATUS_PAGE_MS, 4, false, false).battery, 0);
}

TEST(StatusPageTests, OneBatteryShowsEachPageThenTheLimits) {
  const StatusPage expected[] = {StatusPage::VoltageEnergy, StatusPage::CellRange, StatusPage::Temperature,
                                 StatusPage::Limits};
  for (uint32_t i = 0; i < 4; i++) {
    const StatusSlot first = status_page_slot(i * STATUS_PAGE_MS, 1, false, false);
    const StatusSlot last = status_page_slot((i + 1) * STATUS_PAGE_MS - 1, 1, false, false);
    EXPECT_EQ(first.page, expected[i]) << i;
    EXPECT_EQ(last.page, expected[i]) << i;
    EXPECT_EQ(first.battery, 0) << i;
  }
  EXPECT_EQ(status_page_slot(4 * STATUS_PAGE_MS, 1, false, false).page, StatusPage::VoltageEnergy);
}

TEST(StatusPageTests, EachPackKeepsItsLinesTogetherAndLimitsComeOnce) {
  struct {
    StatusPage page;
    uint8_t battery;
  } expected[] = {
      {StatusPage::VoltageEnergy, 0}, {StatusPage::CellRange, 0}, {StatusPage::Temperature, 0},
      {StatusPage::VoltageEnergy, 1}, {StatusPage::CellRange, 1}, {StatusPage::Temperature, 1},
      {StatusPage::Limits, 1},
  };
  for (uint32_t i = 0; i < 7; i++) {
    const StatusSlot slot = status_page_slot(i * STATUS_PAGE_MS + 1500, 2, false, false);
    EXPECT_EQ(slot.page, expected[i].page) << i;
    EXPECT_EQ(slot.battery, expected[i].battery) << i;
  }
  EXPECT_EQ(status_page_slot(7 * STATUS_PAGE_MS, 2, false, false).page, StatusPage::VoltageEnergy);
  EXPECT_EQ(status_page_slot(7 * STATUS_PAGE_MS, 2, false, false).battery, 0);

  // Three packs: limits is the tenth and last line of the round, shown with pack 3.
  EXPECT_EQ(status_page_slot(8 * STATUS_PAGE_MS, 3, false, false).page, StatusPage::Temperature);
  EXPECT_EQ(status_page_slot(8 * STATUS_PAGE_MS, 3, false, false).battery, 2);
  EXPECT_EQ(status_page_slot(9 * STATUS_PAGE_MS, 3, false, false).page, StatusPage::Limits);
  EXPECT_EQ(status_page_slot(9 * STATUS_PAGE_MS, 3, false, false).battery, 2);
  EXPECT_EQ(status_page_slot(10 * STATUS_PAGE_MS, 3, false, false).page, StatusPage::VoltageEnergy);
  EXPECT_EQ(status_page_slot(10 * STATUS_PAGE_MS, 3, false, false).battery, 0);
}

TEST(StatusFormatTests, PowerRowFormatting) {
  struct {
    int16_t current_dA;
    int32_t power_W;
    bool several;
    const char* expected;
  } cases[] = {
      {123, 4850, false, " +12.3A  +4850W"},
      {305, 11250, false, " +30.5A +11250W"},
      {-123, -4850, false, " -12.3A  -4850W"},
      {0, 0, false, " 0.0A        0W"},
      {5, 3, false, " +0.5A      +3W"},
      {-999, -99999, false, " -99.9A -99999W"},
      {-1234, -9999, false, " -123.4A -9999W"},
      {-1234, -100499, false, " -123.4A -100kW"},
      {-1234, -12500, false, " -123A  -12500W"},
      {32767, 2147483647, false, " +999A   +999kW"},
      {-32768, -2147483647 - 1, false, " -999A   -999kW"},
      {123, 4850, true, "  +12.3A +4850W"},
      {999, 9999, true, "  +99.9A +9999W"},
      {0, 0, true, "  0.0A       0W"},
      {-876, -12500, true, "  -87.6A  -13kW"},
      {4, -10000, true, "  +0.4A   -10kW"},
      {-1234, -45000, true, "  -123.4A -45kW"},
      {-1234, -999, true, "  -123.4A -999W"},
      {-1234, -9999, true, "  -123A  -9999W"},
      {-32768, 2147483647, true, "  -999A  +999kW"},
  };
  char field[STATUS_FIELD_COLS + 1];
  for (const auto& c : cases) {
    format_power_row(field, c.current_dA, c.power_W, c.several);
    EXPECT_STREQ(field, c.expected) << c.current_dA << "dA " << c.power_W << "W several=" << c.several;
  }
}

TEST(StatusFormatTests, PackLabelBoxAndDigits) {
  for (uint8_t digit = 0; digit < 10; digit++) {
    uint8_t px[PACK_LABEL_PX];
    pack_label_columns(px, digit);
    EXPECT_EQ(px[0], 0x7F) << (int)digit;
    EXPECT_EQ(px[6], 0x7F) << (int)digit;
    int dark = 0;
    for (size_t i = 0; i < 7; i++) {
      EXPECT_TRUE(px[i] & 0x01) << (int)digit << " col " << i;
      EXPECT_TRUE(px[i] & 0x40) << (int)digit << " col " << i;
      EXPECT_FALSE(px[i] & 0x80) << (int)digit << " col " << i;
      for (int bit = 1; bit < 6; bit++) {
        dark += !(px[i] & (1 << bit));
      }
    }
    EXPECT_GT(dark, 0) << (int)digit;
    for (size_t i = 7; i < PACK_LABEL_PX; i++) {
      EXPECT_EQ(px[i], 0x00) << (int)digit << " col " << i;
    }
    for (uint8_t other = digit + 1; other < 10; other++) {
      EXPECT_NE(memcmp(PACK_DIGITS_5X5[digit], PACK_DIGITS_5X5[other], 5), 0) << (int)digit << " vs " << (int)other;
    }
  }
  uint8_t px[PACK_LABEL_PX];
  pack_label_columns(px, 1);
  const uint8_t expected[PACK_LABEL_PX] = {0x7F, 0x7F, 0x5B, 0x41, 0x5F, 0x7F, 0x7F, 0, 0, 0, 0, 0};
  EXPECT_EQ(memcmp(px, expected, PACK_LABEL_PX), 0);
}

TEST(StatusFormatTests, CellRangeFormatting) {
  struct {
    uint16_t min_mV;
    uint16_t max_mV;
    const char* expected;
  } cases[] = {
      {3912, 3924, "3912-3924 12mV "}, {3812, 3924, "3812-3924 112m "},  {2900, 3924, "2900-3924 1024m"},
      {3900, 3999, "3900-3999 99mV "}, {3900, 4000, "3900-4000 100m "},  {3700, 3700, "3700-3700 0mV  "},
      {1000, 9999, "1000-9999 8999m"}, {0, 0, "--             "},        {0, 3924, "--             "},
      {3924, 3912, "--             "}, {3900, 10000, "--             "},
  };
  char field[STATUS_FIELD_COLS + 1];
  for (const auto& c : cases) {
    format_cell_range(field, c.min_mV, c.max_mV);
    EXPECT_STREQ(field, c.expected) << c.min_mV << "-" << c.max_mV;
  }
}

TEST(StatusFormatTests, LimitsFormatting) {
  struct {
    uint16_t charge_dA;
    uint16_t discharge_dA;
    const char* expected;
  } cases[] = {
      {300, 300, "Chg:30A Dis:30A"}, {300, 1500, "Chg:30A Dis150A"}, {1500, 1500, "Chg150A Dis150A"},
      {0, 50, "Chg: 0A Dis: 5A"},    {994, 995, "Chg:99A Dis100A"},  {9994, 65535, "Chg999A Dis999A"},
  };
  char field[STATUS_FIELD_COLS + 1];
  for (const auto& c : cases) {
    format_limits(field, c.charge_dA, c.discharge_dA);
    EXPECT_STREQ(field, c.expected) << c.charge_dA << "/" << c.discharge_dA;
  }
}

TEST(HealthFormatTests, HalfUpBoundaries) {
  EXPECT_EQ(round_half_up(149, 100), 1u);  // 1.49
  EXPECT_EQ(round_half_up(150, 100), 2u);  // 1.50
  EXPECT_EQ(round_half_up(0, 10), 0u);
}

TEST(HealthFormatTests, MockFrameAndFullPrecisionCac) {
  HealthInputs in{};
  in.capacity = true;
  in.capacity_x10 = 821;
  in.soh = true;
  in.soh_current_x10 = 821;
  in.soh_new_x10 = 1000;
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
  expect_row(rows.line[0], "CAPACITY 82.1kWh");
  expect_row(rows.line[1], "SOH 82% (82.1/100kWh)");
  expect_row(rows.line[2], "CAC 178 - 182Ah");
  expect_row(rows.line[3], "CAC IMBAL 3Ah  2%");
  expect_row(rows.line[4], "SOC --  IMBAL 1%");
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
  expect_row(rows.line[2], "CAC 178 - 182Ah");
  expect_row(rows.line[3], "CAC IMBAL 3Ah  1%");
  expect_row(rows.line[4], "SOC --  IMBAL 1%");
}

TEST(HealthFormatTests, ValidZeroAndUnavailable) {
  HealthInputs zeros{};
  zeros.socimb = true;
  zeros.soc_min_x10 = 500;
  zeros.soc_max_x10 = 500;

  HealthRows rows{};
  format_health(zeros, rows);
  expect_row(rows.line[0], "CAPACITY --");
  expect_row(rows.line[1], "SOH --");
  expect_row(rows.line[2], "CAC --");
  expect_row(rows.line[3], "CAC IMBAL --");
  expect_row(rows.line[4], "SOC --  IMBAL 0%");

  HealthInputs none{};
  format_health(none, rows);
  expect_row(rows.line[4], "SOC --  IMBAL --");
}

// Health row 5, Option 1: the pack's real SOC and the brick SOC imbalance, both in whole percent.
TEST(HealthFormatTests, SocRowShowsRealSocAndImbalance) {
  HealthInputs in{};
  in.capacity = true;
  in.capacity_x10 = 659;
  in.soh = true;
  in.soh_current_x10 = 659;
  in.soh_new_x10 = 821;
  in.cac = true;
  in.cac_min_x10 = 2022;
  in.cac_max_x10 = 2033;
  in.cac_avg_x10 = 2028;
  in.soc = true;
  in.real_soc = 9220;  // 92.2%
  in.socimb = true;
  in.soc_min_x10 = 897;
  in.soc_max_x10 = 932;  // 3.5%

  HealthRows rows{};
  format_health(in, rows);
  // Rows 1-4 keep their old format.
  expect_row(rows.line[0], "CAPACITY 65.9kWh");
  expect_row(rows.line[1], "SOH 80% 65.9/82.1");
  expect_row(rows.line[2], "CAC 202 - 203Ah");
  expect_row(rows.line[3], "CAC IMBAL 1Ah  1%");
  expect_row(rows.line[4], "SOC 92%  IMBAL 4%");

  // Real SOC drops its fraction, as the tall SOC on the top row does.
  in.real_soc = 9299;
  format_health(in, rows);
  expect_row(rows.line[4], "SOC 92%  IMBAL 4%");
}

TEST(HealthFormatTests, SocRowWorstCaseFitsTheLine) {
  HealthInputs in{};
  in.soc = true;
  in.real_soc = 10000;
  in.socimb = true;
  in.soc_min_x10 = 0;
  in.soc_max_x10 = 1000;

  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[4], "SOC 100%  IMBAL 100%");
  EXPECT_LE(std::strlen("SOC 100%  IMBAL 100%"), 21u);
}

TEST(HealthFormatTests, SocRowZeroAndMissingValues) {
  HealthRows rows{};

  // A real 0% is shown, not treated as missing.
  HealthInputs zero{};
  zero.soc = true;
  zero.real_soc = 0;
  zero.socimb = true;
  zero.soc_min_x10 = 0;
  zero.soc_max_x10 = 0;
  format_health(zero, rows);
  expect_row(rows.line[4], "SOC 0%  IMBAL 0%");

  // Real SOC not known yet, imbalance known.
  HealthInputs no_soc{};
  no_soc.socimb = true;
  no_soc.soc_min_x10 = 897;
  no_soc.soc_max_x10 = 932;
  format_health(no_soc, rows);
  expect_row(rows.line[4], "SOC --  IMBAL 4%");

  // Real SOC out of range is not shown.
  no_soc.soc = true;
  no_soc.real_soc = 10001;
  format_health(no_soc, rows);
  expect_row(rows.line[4], "SOC --  IMBAL 4%");

  // Imbalance missing or invalid (max below min, max above 100%), SOC known.
  HealthInputs no_imbal{};
  no_imbal.soc = true;
  no_imbal.real_soc = 9220;
  format_health(no_imbal, rows);
  expect_row(rows.line[4], "SOC 92%  IMBAL --");
  no_imbal.socimb = true;
  no_imbal.soc_min_x10 = 500;
  no_imbal.soc_max_x10 = 400;
  format_health(no_imbal, rows);
  expect_row(rows.line[4], "SOC 92%  IMBAL --");
  no_imbal.soc_min_x10 = 500;
  no_imbal.soc_max_x10 = 1001;
  format_health(no_imbal, rows);
  expect_row(rows.line[4], "SOC 92%  IMBAL --");
}

TEST(HealthFormatTests, SocHoldKeepsRealSocForThirtyMinutes) {
  HealthHold hold{};
  HealthInputs live{};
  live.soc = true;
  live.real_soc = 0;  // a held 0% stays 0%

  const uint32_t t0 = 5000;
  HealthInputs shown = health_hold_step(hold, live, t0);
  EXPECT_TRUE(shown.soc);
  EXPECT_EQ(shown.real_soc, 0);

  HealthInputs gone{};
  shown = health_hold_step(hold, gone, t0 + DISPLAY_VALUE_HOLD_MS);
  EXPECT_TRUE(shown.soc);
  EXPECT_EQ(shown.real_soc, 0);

  live.real_soc = 9220;
  shown = health_hold_step(hold, live, t0 + DISPLAY_VALUE_HOLD_MS + 1);
  EXPECT_TRUE(shown.soc);
  EXPECT_EQ(shown.real_soc, 9220);

  shown = health_hold_step(hold, gone, t0 + 2 * DISPLAY_VALUE_HOLD_MS + 1);
  EXPECT_TRUE(shown.soc);
  shown = health_hold_step(hold, gone, t0 + 2 * DISPLAY_VALUE_HOLD_MS + 2);
  EXPECT_FALSE(shown.soc);
}

TEST(HealthFormatTests, SohDropsParensWhenFullLineDoesNotFit) {
  HealthInputs in{};
  in.soh = true;
  // "SOH 100% (82.1/82.5kWh)" is 23 chars. 82.1/82.5 is 99.5% -> 100.
  in.soh_current_x10 = 821;
  in.soh_new_x10 = 825;

  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[1], "SOH 100% 82.1/82.5");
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
  expect_row(rows.line[1], "SOH 4% 38.1/999.9");
  expect_row(rows.line[2], "CAC --");
  expect_row(rows.line[3], "CAC IMBAL --");
}

TEST(HealthFormatTests, CacPercentUnavailableWhenAverageMissing) {
  HealthInputs in{};
  in.cac = true;
  in.cac_min_x10 = 1780;
  in.cac_max_x10 = 1820;
  in.cac_avg_x10 = 0;

  HealthRows rows{};
  format_health(in, rows);
  expect_row(rows.line[2], "CAC 178 - 182Ah");
  expect_row(rows.line[3], "CAC IMBAL 4Ah --%");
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
  expect_row(rows.line[3], "CAC IMBAL 12Ah  7%");
}

TEST(HealthFormatTests, HoldKeepsEachFieldForThirtyMinutes) {
  HealthHold hold{};
  HealthInputs live{};
  live.socimb = true;
  live.soc_min_x10 = 710;
  live.soc_max_x10 = 720;
  live.capacity = true;
  live.capacity_x10 = 0;

  const uint32_t t0 = 1000;
  HealthInputs shown = health_hold_step(hold, live, t0);
  EXPECT_TRUE(shown.socimb);
  EXPECT_EQ(shown.soc_max_x10, 720);
  EXPECT_TRUE(shown.capacity);
  EXPECT_EQ(shown.capacity_x10, 0u);
  EXPECT_FALSE(shown.cac);

  HealthInputs gone{};
  shown = health_hold_step(hold, gone, t0 + DISPLAY_VALUE_HOLD_MS);
  EXPECT_TRUE(shown.socimb);
  EXPECT_EQ(shown.soc_max_x10, 720);
  EXPECT_TRUE(shown.capacity);

  shown = health_hold_step(hold, gone, t0 + DISPLAY_VALUE_HOLD_MS + 1);
  EXPECT_FALSE(shown.socimb);
  EXPECT_FALSE(shown.capacity);
  EXPECT_FALSE(shown.soh);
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
  const Case cases[] = {{3860, 3915, 14, 39}, {3430, 3470, 16, 37}, {3292, 3308, 20, 33}};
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
  // 20 + 180 * 20 / 40 = 110 of 200 on the web, 26.4 of 48 here.
  EXPECT_EQ(cell_bar_height(3912, scale), 26);
}

TEST(CellBarTests, BarsStayBetweenTheFloorAndFullHeight) {
  for (uint16_t delta = 0; delta <= 3000; delta++) {
    const uint16_t mv[] = {2500, (uint16_t)(2500 + delta)};
    const CellScale scale = cell_voltage_scale(mv, 2);
    uint8_t last = 0;
    for (uint16_t v = 2500; v <= 2500 + delta; v++) {
      const uint8_t h = cell_bar_height(v, scale);
      ASSERT_GE(h, 5) << delta << " " << v;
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
