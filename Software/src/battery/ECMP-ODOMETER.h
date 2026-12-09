#ifndef ECMP_ODOMETER_H
#define ECMP_ODOMETER_H

#include <stddef.h>
#include <stdint.h>

namespace ecmp_odometer {
constexpr uint32_t read_be32(const uint8_t* data) {
  return (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) | (uint32_t(data[2]) << 8) | uint32_t(data[3]);
}
// Experimental BMS D49C interpretation: four-byte unsigned big-endian value.
// The /1024 scale must be checked against the donor vehicle's known mileage.
constexpr bool decode(const uint8_t* data, size_t length, uint32_t& raw) {
  if (length != 4)
    return false;
  const uint32_t candidate = read_be32(data);
  if (candidate == UINT32_MAX)
    return false;
  raw = candidate;
  return true;
}
constexpr double km_1024(uint32_t raw) {
  return raw / 1024.0;
}
constexpr double km_1000(uint32_t raw) {
  return raw / 1000.0;
}
// D42E contains three separate 32-bit words. Never decode only the first word
// as distance: community recordings identify that word as energy into the pack.
constexpr bool decode_d42e(const uint8_t* data, size_t length, uint32_t& energy_in, uint32_t& energy_out,
                           uint32_t& distance) {
  if (length != 12)
    return false;
  const uint32_t in = read_be32(data);
  const uint32_t out = read_be32(data + 4);
  const uint32_t km = read_be32(data + 8);
  if (in == UINT32_MAX || out == UINT32_MAX || km == UINT32_MAX)
    return false;
  energy_in = in;
  energy_out = out;
  distance = km;
  return true;
}
}  // namespace ecmp_odometer

#endif
