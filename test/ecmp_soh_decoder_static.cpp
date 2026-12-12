#include "../Software/src/battery/ECMP-SOH.h"

namespace {
constexpr bool discord_capture() {
  const uint8_t payload[] = {0x01, 0x06, 0x06};
  uint16_t raw = 0;
  return ecmp_soh::decode_d860(payload, sizeof(payload), raw) && raw == 1542 && ecmp_soh::to_pptt(raw) == 9638;
}
constexpr bool invalid_samples_preserve_last_reading() {
  const uint8_t truncated[] = {0x01, 0x06};
  const uint8_t zero[] = {0x01, 0x00, 0x00};
  const uint8_t sentinel[] = {0x01, 0xFF, 0xFF};
  const uint8_t extra[] = {0x01, 0x06, 0x06, 0x00};
  uint16_t raw = 1542;
  return !ecmp_soh::decode_d860(truncated, sizeof(truncated), raw) && raw == 1542 &&
         !ecmp_soh::decode_d860(zero, sizeof(zero), raw) && raw == 1542 &&
         !ecmp_soh::decode_d860(sentinel, sizeof(sentinel), raw) && raw == 1542 &&
         !ecmp_soh::decode_d860(extra, sizeof(extra), raw) && raw == 1542;
}
static_assert(discord_capture(), "Discord D860 capture must give 96.38%, not 67078 Wh");
static_assert(invalid_samples_preserve_last_reading(), "Invalid samples must not replace valid SOH");
static_assert(ecmp_soh::to_pptt(1293) == 8081, "Degraded pack SOH must remain 80.81%");
static_assert(ecmp_soh::to_pptt(1600) == 10000, "1600 must mean 100%");
static_assert(ecmp_soh::to_pptt(1653) == 10000, "Display SOH above 100% must be capped");
static_assert(ecmp_soh::to_pptt(1494) == 9338, "Cell minimum example must round to 93.38%");
}  // namespace
