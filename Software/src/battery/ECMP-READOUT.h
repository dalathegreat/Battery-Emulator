#ifndef ECMP_READOUT_H
#define ECMP_READOUT_H
#include <stddef.h>
#include <stdint.h>

namespace ecmp_readout {
constexpr bool decode_energy(const uint8_t* data, size_t length, uint16_t& raw) {
  if (length != 2)
    return false;
  const uint16_t candidate = (uint16_t(data[0]) << 8) | data[1];
  if (candidate == UINT16_MAX)
    return false;
  raw = candidate;
  return true;
}
constexpr double energy_kwh(uint32_t raw, uint16_t divisor) {
  return divisor ? raw / double(divisor) : 0.0;
}
constexpr bool stale(uint32_t now, uint32_t received) {
  return uint32_t(now - received) > 120000;
}
constexpr bool bcd_byte(uint8_t raw) {
  return (raw & 15) <= 9 && (raw >> 4) <= 9;
}
constexpr uint8_t from_bcd(uint8_t raw) {
  return (raw >> 4) * 10 + (raw & 15);
}
constexpr bool decode_date(uint32_t raw, uint16_t& year, uint8_t& month, uint8_t& day) {
  if (raw > 0xFFFFFF)
    return false;
  const uint8_t d = (raw >> 16) & 255, m = (raw >> 8) & 255, y = raw & 255;
  if (!bcd_byte(d) || !bcd_byte(m) || !bcd_byte(y))
    return false;
  const uint16_t yy = 2000 + from_bcd(y);
  const uint8_t mm = from_bcd(m), dd = from_bcd(d);
  if (mm < 1 || mm > 12 || dd == 0)
    return false;
  const uint8_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (yy % 4 == 0 && (yy % 100 != 0 || yy % 400 == 0));
  if (dd > days[mm - 1] + (mm == 2 && leap ? 1 : 0))
    return false;
  year = yy;
  month = mm;
  day = dd;
  return true;
}
}  // namespace ecmp_readout
#endif
