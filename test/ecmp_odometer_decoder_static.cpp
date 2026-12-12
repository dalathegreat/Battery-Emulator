#include "../Software/src/battery/ECMP-ODOMETER.h"

namespace {
constexpr bool known_scale_examples() {
  const uint8_t expected_8297[] = {0x00, 0x81, 0xA4, 0x00};
  const uint8_t published_sample[] = {0x03, 0x99, 0x80, 0x00};
  uint32_t raw = 0;
  return ecmp_odometer::decode(expected_8297, 4, raw) && raw == 8496128 && ecmp_odometer::km_1024(raw) == 8297.0 &&
         ecmp_odometer::km_1000(raw) == 8496.128 && ecmp_odometer::decode(published_sample, 4, raw) &&
         ecmp_odometer::km_1024(raw) == 58976.0;
}
constexpr bool invalid_samples_preserve_value() {
  const uint8_t short_reply[] = {0x00, 0x81, 0xA4};
  const uint8_t long_reply[] = {0x00, 0x81, 0xA4, 0x00, 0x01};
  const uint8_t sentinel[] = {0xFF, 0xFF, 0xFF, 0xFF};
  const uint8_t zero[] = {0, 0, 0, 0};
  uint32_t raw = 8496128;
  return !ecmp_odometer::decode(short_reply, 3, raw) && raw == 8496128 && !ecmp_odometer::decode(long_reply, 5, raw) &&
         raw == 8496128 && !ecmp_odometer::decode(sentinel, 4, raw) && raw == 8496128 &&
         ecmp_odometer::decode(zero, 4, raw) && raw == 0;
}
static_assert(known_scale_examples(), "Big-endian D49C examples must decode at the correct scale");
static_assert(invalid_samples_preserve_value(), "Malformed D49C replies must preserve the last valid value");
constexpr bool lifetime_words_decode_independently() {
  // Published D42E sample: word 2 is 58985 km; separate D49C sample is 58976 km.
  const uint8_t sample[] = {0x00, 0x03, 0x23, 0xC5, 0x00, 0x02, 0xC5, 0x3F, 0x00, 0x00, 0xE6, 0x69};
  uint32_t in = 0, out = 0, km = 0;
  if (!ecmp_odometer::decode_d42e(sample, 12, in, out, km))
    return false;
  if (in != 0x323C5 || out != 0x2C53F || km != 58985)
    return false;
  if (ecmp_odometer::decode_d42e(sample, 8, in, out, km) || km != 58985)
    return false;
  const uint8_t sentinel[] = {0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF};
  return !ecmp_odometer::decode_d42e(sentinel, 12, in, out, km) && in == 0x323C5 && out == 0x2C53F && km == 58985;
}
constexpr bool actual_user_capture() {
  const uint8_t sample[] = {0x03, 0x5E, 0xD4, 0x00};
  uint32_t raw = 0;
  return ecmp_odometer::decode(sample, 4, raw) && raw == 56546304 && ecmp_odometer::km_1024(raw) == 55221.0;
}
static_assert(lifetime_words_decode_independently(), "D42E must use word 2 for the distance candidate");
static_assert(actual_user_capture(), "User capture must remain 55221 /1024, never force-fit to 8297");
}  // namespace
