#include "../Software/src/battery/ECMP-READOUT.h"

namespace {
constexpr bool energy_keeps_high_byte_and_valid_255() {
  const uint8_t sample[] = {0x09, 0x2D};
  const uint8_t low[] = {0x00, 0xFF};
  const uint8_t zero[] = {0, 0};
  const uint8_t sentinel[] = {0xFF, 0xFF};
  uint16_t raw = 0;
  if (!ecmp_readout::decode_energy(sample, 2, raw) || raw != 2349 || ecmp_readout::energy_kwh(raw, 64) != 36.703125)
    return false;
  if (ecmp_readout::decode_energy(sample, 1, raw) || raw != 2349)
    return false;
  if (ecmp_readout::decode_energy(sentinel, 2, raw) || raw != 2349)
    return false;
  return ecmp_readout::decode_energy(low, 2, raw) && raw == 255 && ecmp_readout::decode_energy(zero, 2, raw) &&
         raw == 0;
}
constexpr bool dates_are_bcd_and_calendar_checked() {
  uint16_t year = 0;
  uint8_t month = 0, day = 0;
  if (!ecmp_readout::decode_date(0x270220, year, month, day) || year != 2020 || month != 2 || day != 27)
    return false;
  if (!ecmp_readout::decode_date(0x290224, year, month, day) || day != 29)
    return false;
  return !ecmp_readout::decode_date(0x290223, year, month, day) &&
         !ecmp_readout::decode_date(0x310424, year, month, day) &&
         !ecmp_readout::decode_date(0x1A0124, year, month, day) &&
         !ecmp_readout::decode_date(0x080000, year, month, day) &&
         !ecmp_readout::decode_date(0x01080123, year, month, day) && year == 2024 && month == 2 && day == 29;
}
static_assert(energy_keeps_high_byte_and_valid_255(),
              "D865 energy must not truncate to eight bits or treat 255 as N/A");
static_assert(dates_are_bcd_and_calendar_checked(), "Manufacture date must decode BCD and reject invalid dates");
static_assert(!ecmp_readout::stale(0x1000, 0xFFFFFF00), "Freshness must survive millis wrap");
static_assert(ecmp_readout::stale(120001, 0), "Old readings must be marked stale");
}  // namespace
