#ifndef DISPLAY_MODES_H
#define DISPLAY_MODES_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

// OLED pages. Every page keeps the same top two rows: the tall SOC and the rotating Status lines.
// Under them, Status shows events, IP and Wi-Fi, Health the pack's health and Cell bars its cells.
// Settings picks which pages join the rotation with two checkboxes, NVM bools DISPHEALTH and
// DISPCELLBAR. The lower view follows the top line: with Cell bars checked, a pack's cell range
// line shows that pack's Cell bars for 5 s, and with Health checked, a pack's temperature line
// shows that pack's Health for 5 s. Every other line shows Status for 3 s.
enum class DisplayMode : uint8_t { Status = 0, Health = 1, CellBars = 2 };

// Lines of the top two rows. Each battery gets its three in a row, then one limits line for the
// whole system closes the round. The whole screen shows the pack on the top row, so a pack's
// lines stay together: with two packs the order is V/kWh 1, cells 1, temps 1, V/kWh 2, cells 2,
// temps 2, limits (shown with pack 2).
enum class StatusPage : uint8_t { VoltageEnergy = 0, CellRange = 1, Temperature = 2, Limits = 3 };
static constexpr uint32_t STATUS_PAGES_PER_BATTERY = 3;
static constexpr uint32_t STATUS_PAGE_MS = 3000;
static constexpr uint32_t STATUS_VIEW_PAGE_MS = 5000;

struct StatusSlot {
  StatusPage page;
  uint8_t battery;    // 0 is pack 1. The limits line shows the last pack, so it stays on screen.
  DisplayMode lower;  // View under the top two rows while this line is shown
  uint32_t index;     // Line number in the round, 0 for the first line of pack 1
  uint32_t dwell_ms;  // How long this line stays up
};

// Packs the OLED rotates through: at least one, and at most three.
inline uint32_t status_pack_count(uint32_t batteries) {
  const uint32_t packs = batteries < 1 ? 1 : batteries;
  return packs > 3 ? 3 : packs;  // only three packs are supported, and the per-pack holds have three entries
}

// One full round of lines, from the Health and Cell bars checkboxes. With neither checked every
// line is 3 s: 12 s for one pack, 21 s for two, 30 s for three. With both checked each pack adds
// 13 s: 16 s, 29 s and 42 s.
inline uint32_t status_round_ms(uint32_t batteries, bool health, bool cell_bars) {
  const uint32_t per_pack = STATUS_PAGE_MS + (cell_bars ? STATUS_VIEW_PAGE_MS : STATUS_PAGE_MS) +
                            (health ? STATUS_VIEW_PAGE_MS : STATUS_PAGE_MS);
  return status_pack_count(batteries) * per_pack + STATUS_PAGE_MS;
}

// Line and lower view for a screen that has been up for elapsed_ms.
inline StatusSlot status_page_slot(uint32_t elapsed_ms, uint32_t batteries, bool health, bool cell_bars) {
  const uint32_t packs = status_pack_count(batteries);
  uint32_t t = elapsed_ms % status_round_ms(packs, health, cell_bars);
  uint32_t index = 0;
  for (uint32_t pack = 0; pack < packs; pack++) {
    for (uint32_t i = 0; i < STATUS_PAGES_PER_BATTERY; i++, index++) {
      const StatusPage page = static_cast<StatusPage>(i);
      DisplayMode lower = DisplayMode::Status;
      uint32_t dwell = STATUS_PAGE_MS;
      if (page == StatusPage::CellRange && cell_bars) {
        lower = DisplayMode::CellBars;
        dwell = STATUS_VIEW_PAGE_MS;
      } else if (page == StatusPage::Temperature && health) {
        lower = DisplayMode::Health;
        dwell = STATUS_VIEW_PAGE_MS;
      }
      if (t < dwell) {
        return {page, static_cast<uint8_t>(pack), lower, index, dwell};
      }
      t -= dwell;
    }
  }
  return {StatusPage::Limits, static_cast<uint8_t>(packs - 1), DisplayMode::Status, index, STATUS_PAGE_MS};
}

// Loaded from DISPHEALTH and DISPCELLBAR in init_stored_settings(). Default off.
extern bool user_selected_display_health;
extern bool user_selected_display_cell_bars;

// Last good reading stays on the glass this long after it stops being live, then the row is "--".
static constexpr uint32_t DISPLAY_VALUE_HOLD_MS = 30UL * 60UL * 1000UL;

// live updates the stamp. Otherwise the previous reading is kept until the hold expires.
inline bool display_hold_current(bool live, bool* known, uint32_t* stamp_ms, uint32_t now_ms) {
  if (live) {
    *known = true;
    *stamp_ms = now_ms;
    return true;
  }
  if (*known && (uint32_t)(now_ms - *stamp_ms) <= DISPLAY_VALUE_HOLD_MS) {
    return true;
  }
  *known = false;
  return false;
}

// Nonnegative half-up division. 3.2 Ah in tenths (32/10) is 3; 1.50 (150/100) is 2; 1.49 is 1.
inline uint32_t round_half_up(uint32_t numerator, uint32_t denominator) {
  return (numerator + denominator / 2u) / denominator;
}

// The Status screen's small text runs from column 6 to 20, right of the tall SOC.
static constexpr size_t STATUS_FIELD_COLS = 15;

// Copies text into dest, padded with spaces to exactly cols columns.
inline void pad_text(char* dest, size_t cols, const char* text) {
  memset(dest, ' ', cols);
  dest[cols] = '\0';
  size_t n = strlen(text);
  if (n > cols) {
    n = cols;
  }
  memcpy(dest, text, n);
}

// Signed reading as text. Zero has no sign, + is charging, - is discharging.
inline const char* status_sign(int32_t value) {
  return value > 0 ? "+" : (value < 0 ? "-" : "");
}

// Several packs put the pack number and a space, "1 ", in the first two columns of the top row.
// The display draws the number in a white box: see pack_label_columns().
static constexpr size_t STATUS_PACK_LABEL_COLS = 2;
static constexpr size_t PACK_LABEL_PX = STATUS_PACK_LABEL_COLS * 6;

// Digits 0-9 drawn 5 wide and 5 tall for the pack label, one byte per column, bit 0 at the top.
static constexpr uint8_t PACK_DIGITS_5X5[10][5] = {
    {0x0E, 0x11, 0x11, 0x11, 0x0E},  // 0
    {0x00, 0x12, 0x1F, 0x10, 0x00},  // 1
    {0x12, 0x19, 0x15, 0x15, 0x12},  // 2
    {0x11, 0x11, 0x15, 0x15, 0x0A},  // 3
    {0x08, 0x0C, 0x0A, 0x1F, 0x08},  // 4
    {0x17, 0x15, 0x15, 0x15, 0x09},  // 5
    {0x0E, 0x15, 0x15, 0x15, 0x08},  // 6
    {0x01, 0x11, 0x09, 0x05, 0x03},  // 7
    {0x0A, 0x15, 0x15, 0x15, 0x0A},  // 8
    {0x02, 0x15, 0x15, 0x15, 0x0E},  // 9
};

// Pixel columns for the pack label: a 7x7 white box with the digit cut out of it one pixel down,
// so the box is white on all four sides. The bottom pixel row stays blank, which keeps the box
// apart from the text row below. Then 5 blank columns for the space after it.
static constexpr uint8_t PACK_LABEL_BOX = 0x7F;
inline void pack_label_columns(uint8_t out[PACK_LABEL_PX], uint8_t digit) {
  const uint8_t* glyph = PACK_DIGITS_5X5[digit % 10];
  out[0] = PACK_LABEL_BOX;
  for (size_t i = 0; i < 5; i++) {
    out[1 + i] = (uint8_t)(PACK_LABEL_BOX & ~(glyph[i] << 1));
  }
  out[6] = PACK_LABEL_BOX;
  for (size_t i = 7; i < PACK_LABEL_PX; i++) {
    out[i] = 0x00;
  }
}

// Top row next to the SOC: amps from the left, watts at the right.
// One pack (several false): " +12.3A  +4850W". Amps from column 7, watts up to 7 characters, kW
// from 100 kW.
// Several packs (several true): "  +12.3A +4850W" (first two columns left blank for the pack label).
// Amps keep their tenths whenever that still leaves a blank column before the watts, and only
// then drop to whole amps ("-123A", capped at 999). The decimal drops only at 100 A and up.
inline void format_power_row(char dest[STATUS_FIELD_COLS + 1], int16_t current_dA, int32_t power_W, bool several) {
  char amps_text[12];
  char watts_text[12];
  pad_text(dest, STATUS_FIELD_COLS, "");

  const uint32_t watts = power_W < 0 ? (uint32_t)(-(int64_t)power_W) : (uint32_t)power_W;
  if (watts <= (several ? 9999u : 99999u)) {
    snprintf(watts_text, sizeof watts_text, "%s%luW", status_sign(power_W), (unsigned long)watts);
  } else {
    uint32_t kw = round_half_up(watts, 1000);
    if (kw > 999) {
      kw = 999;
    }
    snprintf(watts_text, sizeof watts_text, "%s%lukW", status_sign(power_W), (unsigned long)kw);
  }
  const size_t watts_len = strlen(watts_text);

  const size_t amps_at = several ? STATUS_PACK_LABEL_COLS : 1;
  const size_t amps_room = STATUS_FIELD_COLS - amps_at - 1 - watts_len;  // keeps one blank column
  const uint32_t amps_dA = current_dA < 0 ? (uint32_t)(-(int32_t)current_dA) : (uint32_t)current_dA;
  bool tenths = false;
  if (amps_dA < 10000) {
    snprintf(amps_text, sizeof amps_text, "%s%u.%uA", status_sign(current_dA), (unsigned)(amps_dA / 10u),
             (unsigned)(amps_dA % 10u));
    tenths = strlen(amps_text) <= amps_room;
  }
  if (!tenths) {
    uint32_t amps = round_half_up(amps_dA, 10);
    if (amps > 999) {
      amps = 999;
    }
    snprintf(amps_text, sizeof amps_text, "%s%uA", amps == 0 ? "" : status_sign(current_dA), (unsigned)amps);
  }

  memcpy(dest + amps_at, amps_text, strlen(amps_text));
  memcpy(dest + STATUS_FIELD_COLS - watts_len, watts_text, watts_len);
}

// Cell range and imbalance: "3912-3924 12mV", and from a 100 mV spread "3812-3924 112m".
// Never more than 15 columns. "--" when there is no reading.
inline void format_cell_range(char dest[STATUS_FIELD_COLS + 1], uint16_t min_mV, uint16_t max_mV) {
  if (min_mV == 0 || max_mV < min_mV || max_mV > 9999) {
    pad_text(dest, STATUS_FIELD_COLS, "--");
    return;
  }
  char text[24];
  const unsigned delta = (unsigned)(max_mV - min_mV);
  snprintf(text, sizeof text, delta < 100 ? "%u-%u %umV" : "%u-%u %um", (unsigned)min_mV, (unsigned)max_mV, delta);
  pad_text(dest, STATUS_FIELD_COLS, text);
}

// System charge and discharge current limits: "Chg:30A Dis150A". The colon is there under
// 100 A, so Dis always starts at the same column. Whole amps, capped at 999.
inline void format_limits(char dest[STATUS_FIELD_COLS + 1], uint16_t charge_dA, uint16_t discharge_dA) {
  uint32_t chg = round_half_up(charge_dA, 10);
  uint32_t dis = round_half_up(discharge_dA, 10);
  if (chg > 999) {
    chg = 999;
  }
  if (dis > 999) {
    dis = 999;
  }
  snprintf(dest, 8, chg < 100 ? "Chg:%2uA" : "Chg%3uA", (unsigned)chg);
  dest[7] = ' ';
  snprintf(dest + 8, 8, dis < 100 ? "Dis:%2uA" : "Dis%3uA", (unsigned)dis);
}

// One health frame. The scaled SOC and the cell voltage imbalance are on the top rows, so they are not
// repeated here. Row 5 shows the real (unscaled) SOC and the brick SOC imbalance.
// Flags are independent: a missing CAC does not blank capacity.
// Capacity and the SOH operands are 0.1 kWh. CAC is 0.1 Ah. Brick SOC is 0.1 %. Real SOC is 0.01 %.
struct HealthInputs {
  bool capacity = false;
  uint16_t capacity_x10 = 0;
  bool soh = false;
  uint16_t soh_current_x10 = 0;
  uint16_t soh_new_x10 = 0;
  bool cac = false;
  uint16_t cac_min_x10 = 0;
  uint16_t cac_max_x10 = 0;
  uint16_t cac_avg_x10 = 0;
  bool socimb = false;
  uint16_t soc_min_x10 = 0;
  uint16_t soc_max_x10 = 0;
  bool soc = false;
  uint16_t real_soc = 0;
};

struct HealthHold {
  bool capacity_known = false;
  bool soh_known = false;
  bool cac_known = false;
  bool socimb_known = false;
  bool soc_known = false;
  uint32_t capacity_ms = 0;
  uint32_t soh_ms = 0;
  uint32_t cac_ms = 0;
  uint32_t socimb_ms = 0;
  uint32_t soc_ms = 0;
  HealthInputs saved{};
};

// Five rows under the dashed row: capacity, SOH, CAC range, CAC imbalance, real SOC and brick SOC imbalance.
static constexpr int HEALTH_ROWS = 5;
struct HealthRows {
  char line[HEALTH_ROWS][22];
};

inline HealthInputs health_hold_step(HealthHold& hold, const HealthInputs& live, uint32_t now_ms) {
  if (live.capacity) {
    hold.saved.capacity_x10 = live.capacity_x10;
  }
  if (live.soh) {
    hold.saved.soh_current_x10 = live.soh_current_x10;
    hold.saved.soh_new_x10 = live.soh_new_x10;
  }
  if (live.cac) {
    hold.saved.cac_min_x10 = live.cac_min_x10;
    hold.saved.cac_max_x10 = live.cac_max_x10;
    hold.saved.cac_avg_x10 = live.cac_avg_x10;
  }
  if (live.socimb) {
    hold.saved.soc_min_x10 = live.soc_min_x10;
    hold.saved.soc_max_x10 = live.soc_max_x10;
  }
  if (live.soc) {
    hold.saved.real_soc = live.real_soc;
  }

  HealthInputs shown = hold.saved;
  shown.capacity = display_hold_current(live.capacity, &hold.capacity_known, &hold.capacity_ms, now_ms);
  shown.soh = display_hold_current(live.soh, &hold.soh_known, &hold.soh_ms, now_ms);
  shown.cac = display_hold_current(live.cac, &hold.cac_known, &hold.cac_ms, now_ms);
  shown.socimb = display_hold_current(live.socimb, &hold.socimb_known, &hold.socimb_ms, now_ms);
  shown.soc = display_hold_current(live.soc, &hold.soc_known, &hold.soc_ms, now_ms);
  return shown;
}

inline void format_kwh_token(char* dest, size_t n, uint16_t x10) {
  if ((x10 % 10u) == 0) {
    snprintf(dest, n, "%u", (unsigned)(x10 / 10u));
  } else {
    snprintf(dest, n, "%u.%u", (unsigned)(x10 / 10u), (unsigned)(x10 % 10u));
  }
}

inline void format_health(const HealthInputs& in, HealthRows& rows) {
  char tmp[40];

  if (!in.capacity) {
    pad_text(rows.line[0], 21, "CAPACITY --");
  } else {
    snprintf(tmp, sizeof tmp, "CAPACITY %u.%ukWh", (unsigned)(in.capacity_x10 / 10u),
             (unsigned)(in.capacity_x10 % 10u));
    pad_text(rows.line[0], 21, strlen(tmp) <= 21 ? tmp : "CAPACITY --");
  }

  if (!in.soh || in.soh_current_x10 == 0 || in.soh_new_x10 == 0) {
    pad_text(rows.line[1], 21, "SOH --");
  } else {
    char current_kwh[8];
    char new_kwh[8];
    format_kwh_token(current_kwh, sizeof current_kwh, in.soh_current_x10);
    format_kwh_token(new_kwh, sizeof new_kwh, in.soh_new_x10);
    const unsigned pct = (unsigned)round_half_up((uint32_t)in.soh_current_x10 * 100u, in.soh_new_x10);
    snprintf(tmp, sizeof tmp, "SOH %u%% (%s/%skWh)", pct, current_kwh, new_kwh);
    if (strlen(tmp) > 21) {
      snprintf(tmp, sizeof tmp, "SOH %u%% %s/%s", pct, current_kwh, new_kwh);
    }
    if (strlen(tmp) > 21) {
      snprintf(tmp, sizeof tmp, "SOH %u%% %u/%u", pct, (unsigned)round_half_up(in.soh_current_x10, 10),
               (unsigned)round_half_up(in.soh_new_x10, 10));
    }
    pad_text(rows.line[1], 21, strlen(tmp) <= 21 ? tmp : "SOH --");
  }

  if (!in.cac || in.cac_max_x10 < in.cac_min_x10) {
    pad_text(rows.line[2], 21, "CAC --");
    pad_text(rows.line[3], 21, "CAC IMBAL --");
  } else {
    const unsigned lo = (unsigned)round_half_up(in.cac_min_x10, 10);
    const unsigned hi = (unsigned)round_half_up(in.cac_max_x10, 10);
    snprintf(tmp, sizeof tmp, "CAC %u - %uAh", lo, hi);
    pad_text(rows.line[2], 21, strlen(tmp) <= 21 ? tmp : "CAC --");

    const uint32_t delta_x10 = (uint32_t)in.cac_max_x10 - in.cac_min_x10;
    const unsigned delta_ah = (unsigned)round_half_up(delta_x10, 10);
    if (in.cac_avg_x10 == 0) {
      snprintf(tmp, sizeof tmp, "CAC IMBAL %uAh --%%", delta_ah);
    } else {
      const unsigned pct = (unsigned)round_half_up(delta_x10 * 100u, in.cac_avg_x10);
      snprintf(tmp, sizeof tmp, "CAC IMBAL %uAh  %u%%", delta_ah, pct);
    }
    pad_text(rows.line[3], 21, strlen(tmp) <= 21 ? tmp : "CAC IMBAL --");
  }

  // Real SOC drops its fraction, as the tall SOC on the top row does. The imbalance rounds to the
  // nearest whole percent, as the SOC IMBAL row did before.
  char soc[12];
  char imbal[12];
  if (!in.soc || in.real_soc > 10000) {
    snprintf(soc, sizeof soc, "--");
  } else {
    snprintf(soc, sizeof soc, "%u%%", (unsigned)(in.real_soc / 100u));
  }
  if (!in.socimb || in.soc_max_x10 < in.soc_min_x10 || in.soc_max_x10 > 1000) {
    snprintf(imbal, sizeof imbal, "--");
  } else {
    snprintf(imbal, sizeof imbal, "%u%%", (unsigned)round_half_up((uint32_t)in.soc_max_x10 - in.soc_min_x10, 10));
  }
  snprintf(tmp, sizeof tmp, "SOC %s  IMBAL %s", soc, imbal);
  pad_text(rows.line[4], 21, strlen(tmp) <= 21 ? tmp : "SOC --  IMBAL --");
}

// Cell bars. One column per cell on the 48px under the top two rows, centered in 128.
// Same scale as the web cell monitor (cellmonitor_html.cpp): bottom = lowest cell - 20 mV,
// top = highest cell + 20 mV, linear, plus a 10% floor. Heights round to the nearest pixel.
// A missing cell (0 mV) is a 1px dot, never a bar.
static constexpr uint16_t CELL_BAR_PAD_MV = 20;
static constexpr uint8_t CELL_BAR_PX = 48;
static constexpr uint8_t CELL_BAR_DOT_PX = 1;
static constexpr uint16_t CELL_BAR_MAX_CELLS = 128;

struct CellScale {
  bool have = false;
  uint16_t min_mV = 0;
  uint16_t max_mV = 0;
  uint32_t span_mV = 2u * CELL_BAR_PAD_MV;
};

inline CellScale cell_voltage_scale(const uint16_t* mv, uint16_t count) {
  CellScale scale;
  if (mv == nullptr || count == 0) {
    return scale;
  }
  const uint16_t n = count > CELL_BAR_MAX_CELLS ? CELL_BAR_MAX_CELLS : count;
  bool any = false;
  uint16_t min_mV = 0;
  uint16_t max_mV = 0;
  for (uint16_t i = 0; i < n; i++) {
    if (mv[i] == 0) {
      continue;
    }
    if (!any || mv[i] < min_mV) {
      min_mV = mv[i];
    }
    if (!any || mv[i] > max_mV) {
      max_mV = mv[i];
    }
    any = true;
  }
  if (!any) {
    return scale;
  }
  scale.have = true;
  scale.min_mV = min_mV;
  scale.max_mV = max_mV;
  scale.span_mV = (uint32_t)(max_mV - min_mV) + 2u * CELL_BAR_PAD_MV;
  return scale;
}

// Web: (mV - bottom) * 180 / span + 20 of 200px. Here: bar_px * (span + 9 * above) / (10 * span), rounded.
inline uint8_t cell_bar_height(uint16_t mv, const CellScale& scale) {
  if (!scale.have || mv == 0) {
    return CELL_BAR_DOT_PX;
  }
  const uint32_t lifted_mV = (uint32_t)mv + CELL_BAR_PAD_MV;
  uint32_t above = lifted_mV > scale.min_mV ? lifted_mV - scale.min_mV : 0;
  if (above > scale.span_mV) {
    above = scale.span_mV;
  }
  const uint32_t den = 10u * scale.span_mV;
  return (uint8_t)(((uint32_t)CELL_BAR_PX * (scale.span_mV + 9u * above) + den / 2u) / den);
}

// column[x] is 0 (empty padding), 1 (missing cell) or 5..48 (bar).
// False when there is no valid cell to scale against.
inline bool layout_cell_bars(const uint16_t* mv, uint16_t count, uint8_t column[128]) {
  memset(column, 0, 128);
  if (mv == nullptr || count == 0) {
    return false;
  }
  const uint16_t n = count > CELL_BAR_MAX_CELLS ? CELL_BAR_MAX_CELLS : count;
  const CellScale scale = cell_voltage_scale(mv, n);
  if (!scale.have) {
    return false;
  }

  uint16_t x = (uint16_t)((128u - n) / 2u);
  for (uint16_t i = 0; i < n; i++, x++) {
    column[x] = mv[i] == 0 ? CELL_BAR_DOT_PX : cell_bar_height(mv[i], scale);
  }
  return true;
}

struct CellHold {
  bool known = false;
  uint32_t ms = 0;
  uint16_t count = 0;
  uint16_t mv[CELL_BAR_MAX_CELLS]{};
};

// A live sample needs one non-zero cell. After that the same columns stay up for 30 minutes.
inline bool cell_hold_step(CellHold& hold, bool live, const uint16_t* mv, uint16_t count, uint32_t now_ms) {
  const uint16_t n = count > CELL_BAR_MAX_CELLS ? CELL_BAR_MAX_CELLS : count;
  bool sample = false;
  if (live && mv != nullptr && n > 0) {
    for (uint16_t i = 0; i < n; i++) {
      if (mv[i] != 0) {
        sample = true;
        break;
      }
    }
  }
  if (sample) {
    hold.known = true;
    hold.ms = now_ms;
    hold.count = n;
    memcpy(hold.mv, mv, n * sizeof(uint16_t));
    return true;
  }
  if (hold.known && (uint32_t)(now_ms - hold.ms) <= DISPLAY_VALUE_HOLD_MS) {
    return true;
  }
  hold.known = false;
  hold.count = 0;
  return false;
}

#endif  // DISPLAY_MODES_H
