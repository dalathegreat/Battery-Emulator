#ifndef DISPLAY_MODES_H
#define DISPLAY_MODES_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

// OLED page selected in Settings. Stored as NVM uint8 DISPMODE.
// 0 Status (today's tall SOC and rotating pages), 1 Health, 2 Cell bars, 3 Cycle.
// A missing key or any other value is Status.
enum class DisplayMode : uint8_t { Status = 0, Health = 1, CellBars = 2, Cycle = 3 };

inline DisplayMode display_mode_from_raw(uint32_t raw) {
  return raw <= 3 ? static_cast<DisplayMode>(raw) : DisplayMode::Status;
}

// Status pages. Each battery gets these in turn, 3 s apiece, then one limits page for the
// whole system closes the round. Battery changes fastest: with two packs the order is
// V/kWh 1, V/kWh 2, cells 1, cells 2, temps 1, temps 2, limits.
enum class StatusPage : uint8_t { VoltageEnergy = 0, CellRange = 1, Temperature = 2, Limits = 3 };
static constexpr uint32_t STATUS_PAGES_PER_BATTERY = 3;
static constexpr uint32_t STATUS_PAGE_MS = 3000;

struct StatusSlot {
  StatusPage page;
  uint8_t battery;  // 0 is pack 1. The limits page shows pack 1 on the top row.
};

inline uint32_t status_slot_count(uint32_t batteries) {
  return STATUS_PAGES_PER_BATTERY * (batteries < 1 ? 1 : batteries) + 1;
}

// One full round of Status pages: 12 s for one battery, 21 s for two, 30 s for three.
inline uint32_t status_dwell_ms(uint32_t batteries) {
  return status_slot_count(batteries) * STATUS_PAGE_MS;
}

// Page for a Status screen that has been up for elapsed_ms.
inline StatusSlot status_page_slot(uint32_t elapsed_ms, uint32_t batteries) {
  const uint32_t packs = batteries < 1 ? 1 : batteries;
  const uint32_t count = status_slot_count(packs);
  const uint32_t slot = (elapsed_ms / STATUS_PAGE_MS) % count;
  if (slot == count - 1) {
    return {StatusPage::Limits, 0};
  }
  return {static_cast<StatusPage>(slot / packs), static_cast<uint8_t>(slot % packs)};
}

// How long Cycle leaves Health and Cell bars up. Status stays for one full round of its pages.
static constexpr uint32_t DISPLAY_CYCLE_PAGE_MS = 5000;

// Page for a Cycle run that has been going for elapsed_ms, with Status up for status_ms.
// With status_ms 12000: 0 Status, 12000 Health, 17000 Cell bars, 22000 Status again.
inline DisplayMode display_cycle_page(uint32_t elapsed_ms, uint32_t status_ms) {
  const uint32_t t = elapsed_ms % (status_ms + 2 * DISPLAY_CYCLE_PAGE_MS);
  if (t < status_ms) {
    return DisplayMode::Status;
  }
  if (t < status_ms + DISPLAY_CYCLE_PAGE_MS) {
    return DisplayMode::Health;
  }
  return DisplayMode::CellBars;
}

// Loaded from DISPMODE in init_stored_settings(). Default Status.
extern DisplayMode user_selected_display_mode;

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

// Copies text into dest, padded with spaces to exactly 15 columns.
inline void status_field(char dest[STATUS_FIELD_COLS + 1], const char* text) {
  memset(dest, ' ', STATUS_FIELD_COLS);
  dest[STATUS_FIELD_COLS] = '\0';
  size_t n = strlen(text);
  if (n > STATUS_FIELD_COLS) {
    n = STATUS_FIELD_COLS;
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
// One pack (battery_num 0): " +12.3A  +4850W". Amps from column 7, watts up to 7 characters, kW
// from 100 kW.
// Several packs: "1 +12.3A +4850W". Amps right after the label, watts up to 6 characters, kW
// from 10 kW.
// Amps keep their tenths whenever that still leaves a blank column before the watts, and only
// then drop to whole amps ("-123A", capped at 999). The decimal drops only at 100 A and up.
inline void format_power_row(char dest[STATUS_FIELD_COLS + 1], int16_t current_dA, int32_t power_W,
                             uint8_t battery_num) {
  char amps_text[12];
  char watts_text[12];
  status_field(dest, "");

  const uint32_t watts = power_W < 0 ? (uint32_t)(-(int64_t)power_W) : (uint32_t)power_W;
  if (watts <= (battery_num == 0 ? 99999u : 9999u)) {
    snprintf(watts_text, sizeof watts_text, "%s%luW", status_sign(power_W), (unsigned long)watts);
  } else {
    uint32_t kw = round_half_up(watts, 1000);
    if (kw > 999) {
      kw = 999;
    }
    snprintf(watts_text, sizeof watts_text, "%s%lukW", status_sign(power_W), (unsigned long)kw);
  }
  const size_t watts_len = strlen(watts_text);

  const size_t amps_at = battery_num == 0 ? 1 : STATUS_PACK_LABEL_COLS;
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

  if (battery_num != 0) {
    dest[0] = (char)('0' + battery_num % 10u);
    dest[1] = ' ';
  }
  memcpy(dest + amps_at, amps_text, strlen(amps_text));
  memcpy(dest + STATUS_FIELD_COLS - watts_len, watts_text, watts_len);
}

// Cell range and imbalance: "3912-3924 12mV", and from a 100 mV spread "3812-3924 112m".
// Never more than 15 columns. "--" when there is no reading.
inline void format_cell_range(char dest[STATUS_FIELD_COLS + 1], uint16_t min_mV, uint16_t max_mV) {
  if (min_mV == 0 || max_mV < min_mV || max_mV > 9999) {
    status_field(dest, "--");
    return;
  }
  char text[24];
  const unsigned delta = (unsigned)(max_mV - min_mV);
  snprintf(text, sizeof text, delta < 100 ? "%u-%u %umV" : "%u-%u %um", (unsigned)min_mV, (unsigned)max_mV, delta);
  status_field(dest, text);
}

// "Chg:30A", "Chg: 5A", "Chg150A": always 7 columns, whole amps, capped at 999.
inline void format_limit(char dest[8], const char* label, uint16_t limit_dA) {
  uint32_t amps = round_half_up(limit_dA, 10);
  if (amps > 999) {
    amps = 999;
  }
  snprintf(dest, 8, amps < 100 ? "%.3s:%2uA" : "%.3s%3uA", label, (unsigned)amps);
}

// System charge and discharge current limits: "Chg:30A Dis150A". The colon is there under
// 100 A, so Dis always starts at the same column.
inline void format_limits(char dest[STATUS_FIELD_COLS + 1], uint16_t charge_dA, uint16_t discharge_dA) {
  char chg[8];
  char dis[8];
  format_limit(chg, "Chg", charge_dA);
  format_limit(dis, "Dis", discharge_dA);
  char text[24];
  snprintf(text, sizeof text, "%s %s", chg, dis);
  status_field(dest, text);
}

// One health frame. Flags are independent: a missing CAC does not blank SOC.
// Capacity and the SOH operands are 0.1 kWh. CAC is 0.1 Ah. SOC is 0.01 %. Brick SOC is 0.1 %.
struct HealthInputs {
  bool soc = false;
  uint16_t soc_pptt = 0;
  bool capacity = false;
  uint16_t capacity_x10 = 0;
  bool soh = false;
  uint16_t soh_current_x10 = 0;
  uint16_t soh_new_x10 = 0;
  bool imbalance = false;
  uint16_t imbalance_mV = 0;
  bool cac = false;
  uint16_t cac_min_x10 = 0;
  uint16_t cac_max_x10 = 0;
  uint16_t cac_avg_x10 = 0;
  bool socimb = false;
  uint16_t soc_min_x10 = 0;
  uint16_t soc_max_x10 = 0;
};

struct HealthHold {
  bool soc_known = false;
  bool capacity_known = false;
  bool soh_known = false;
  bool imbalance_known = false;
  bool cac_known = false;
  bool socimb_known = false;
  uint32_t soc_ms = 0;
  uint32_t capacity_ms = 0;
  uint32_t soh_ms = 0;
  uint32_t imbalance_ms = 0;
  uint32_t cac_ms = 0;
  uint32_t socimb_ms = 0;
  HealthInputs saved{};
};

struct HealthRows {
  char line[8][22];
};

inline void health_pad(char dest[22], const char* text) {
  memset(dest, ' ', 21);
  dest[21] = '\0';
  size_t n = strlen(text);
  if (n > 21) {
    n = 21;
  }
  memcpy(dest, text, n);
}

inline HealthInputs health_hold_step(HealthHold& hold, const HealthInputs& live, uint32_t now_ms) {
  if (live.soc) {
    hold.saved.soc_pptt = live.soc_pptt;
  }
  if (live.capacity) {
    hold.saved.capacity_x10 = live.capacity_x10;
  }
  if (live.soh) {
    hold.saved.soh_current_x10 = live.soh_current_x10;
    hold.saved.soh_new_x10 = live.soh_new_x10;
  }
  if (live.imbalance) {
    hold.saved.imbalance_mV = live.imbalance_mV;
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

  HealthInputs shown = hold.saved;
  shown.soc = display_hold_current(live.soc, &hold.soc_known, &hold.soc_ms, now_ms);
  shown.capacity = display_hold_current(live.capacity, &hold.capacity_known, &hold.capacity_ms, now_ms);
  shown.soh = display_hold_current(live.soh, &hold.soh_known, &hold.soh_ms, now_ms);
  shown.imbalance = display_hold_current(live.imbalance, &hold.imbalance_known, &hold.imbalance_ms, now_ms);
  shown.cac = display_hold_current(live.cac, &hold.cac_known, &hold.cac_ms, now_ms);
  shown.socimb = display_hold_current(live.socimb, &hold.socimb_known, &hold.socimb_ms, now_ms);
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

  if (!in.soc || in.soc_pptt > 10000) {
    health_pad(rows.line[0], "SOC --");
  } else {
    snprintf(tmp, sizeof tmp, "SOC %u%%", (unsigned)round_half_up(in.soc_pptt, 100));
    health_pad(rows.line[0], tmp);
  }

  if (!in.capacity) {
    health_pad(rows.line[1], "CAPACITY --");
  } else {
    snprintf(tmp, sizeof tmp, "CAPACITY %u.%ukWh", (unsigned)(in.capacity_x10 / 10u),
             (unsigned)(in.capacity_x10 % 10u));
    health_pad(rows.line[1], strlen(tmp) <= 21 ? tmp : "CAPACITY --");
  }

  if (!in.soh || in.soh_current_x10 == 0 || in.soh_new_x10 == 0) {
    health_pad(rows.line[2], "SOH --");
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
    health_pad(rows.line[2], strlen(tmp) <= 21 ? tmp : "SOH --");
  }

  if (!in.imbalance) {
    health_pad(rows.line[3], "CELL IMBAL --");
  } else {
    snprintf(tmp, sizeof tmp, "CELL IMBAL %umV", (unsigned)in.imbalance_mV);
    health_pad(rows.line[3], strlen(tmp) <= 21 ? tmp : "CELL IMBAL --");
  }

  if (!in.cac || in.cac_max_x10 < in.cac_min_x10) {
    health_pad(rows.line[4], "CAC --");
    health_pad(rows.line[5], "CAC IMBAL --");
  } else {
    const unsigned lo = (unsigned)round_half_up(in.cac_min_x10, 10);
    const unsigned hi = (unsigned)round_half_up(in.cac_max_x10, 10);
    snprintf(tmp, sizeof tmp, "CAC %u - %uAh", lo, hi);
    health_pad(rows.line[4], strlen(tmp) <= 21 ? tmp : "CAC --");

    const uint32_t delta_x10 = (uint32_t)in.cac_max_x10 - in.cac_min_x10;
    const unsigned delta_ah = (unsigned)round_half_up(delta_x10, 10);
    if (in.cac_avg_x10 == 0) {
      snprintf(tmp, sizeof tmp, "CAC IMBAL %uAh --%%", delta_ah);
    } else {
      const unsigned pct = (unsigned)round_half_up(delta_x10 * 100u, in.cac_avg_x10);
      snprintf(tmp, sizeof tmp, "CAC IMBAL %uAh  %u%%", delta_ah, pct);
    }
    health_pad(rows.line[5], strlen(tmp) <= 21 ? tmp : "CAC IMBAL --");
  }

  if (!in.socimb || in.soc_max_x10 < in.soc_min_x10 || in.soc_max_x10 > 1000) {
    health_pad(rows.line[6], "SOC IMBAL --");
  } else {
    const unsigned pct = (unsigned)round_half_up((uint32_t)in.soc_max_x10 - in.soc_min_x10, 10);
    snprintf(tmp, sizeof tmp, "SOC IMBAL %u%%", pct);
    health_pad(rows.line[6], strlen(tmp) <= 21 ? tmp : "SOC IMBAL --");
  }

  health_pad(rows.line[7], "");
}

// Cell bars. One column per cell on the 56px under the text row, centered in 128.
// Same scale as the web cell monitor (cellmonitor_html.cpp): bottom = lowest cell - 20 mV,
// top = highest cell + 20 mV, linear, plus a 10% floor. Heights round to the nearest pixel.
// A missing cell (0 mV) is a 1px dot, never a bar.
static constexpr uint16_t CELL_BAR_PAD_MV = 20;
static constexpr uint8_t CELL_BAR_PX = 56;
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

// column[x] is 0 (empty padding), 1 (missing cell) or 6..56 (bar).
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

inline bool format_cell_header(char dest[22], uint16_t min_mV, uint16_t max_mV) {
  if (max_mV < min_mV) {
    return false;
  }
  const unsigned delta = (unsigned)(max_mV - min_mV);
  int n = snprintf(dest, 22, "%u.%03u-%u.%03uV  %umV", (unsigned)(min_mV / 1000u), (unsigned)(min_mV % 1000u),
                   (unsigned)(max_mV / 1000u), (unsigned)(max_mV % 1000u), delta);
  if (n < 0 || n > 21) {
    n = snprintf(dest, 22, "%u.%03u-%u.%03uV %umV", (unsigned)(min_mV / 1000u), (unsigned)(min_mV % 1000u),
                 (unsigned)(max_mV / 1000u), (unsigned)(max_mV % 1000u), delta);
  }
  return n >= 0 && n <= 21;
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
