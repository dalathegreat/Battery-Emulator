#ifndef ECMP_SOH_H
#define ECMP_SOH_H

#include <stddef.h>
#include <stdint.h>

namespace ecmp_soh {
// Test decoder: D860 payload is A B C; only B:C encodes SOH in 1/16 percent.
constexpr uint16_t MAX_RAW = 110 * 16;
constexpr bool valid_raw(uint16_t raw) {
  return raw > 0 && raw <= MAX_RAW;
}
constexpr bool decode_d860(const uint8_t* data, size_t length, uint16_t& raw) {
  if (length != 3) {
    return false;
  }
  const uint16_t candidate = (uint16_t(data[1]) << 8) | data[2];
  if (!valid_raw(candidate)) {
    return false;
  }
  raw = candidate;
  return true;
}
// Datalayer uses hundredths of one percent. Round once, without float truncation.
constexpr uint16_t to_pptt(uint16_t raw) {
  return raw >= 1600 ? 10000 : (uint32_t(raw) * 100 + 8) / 16;
}
}  // namespace ecmp_soh

#endif
