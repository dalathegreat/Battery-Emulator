#ifndef RENAULT_ZOE_GEN2_CLOCK_H
#define RENAULT_ZOE_GEN2_CLOCK_H

#include <stdint.h>
#include <cstring>  // strlen(), strncmp()

/* The vehicle time the Zoe Gen2 pack (LBC) is sent in CAN frame 0x376.

   The pack copies this time and must never see it go backwards: if it does, it goes into the
   "confused" state (wrong SOC after a power cycle, no balancing, values it had learned such as the
   SOH reset), which takes an NVROL reset to get out of. See
   https://github.com/ljames28/Renault-Zoe-PH2-ZE50-Canbus-LBC-Information and issue #587.

   The emulator used to start at the same fixed date (April 2025) at every boot, so the time went
   back at each restart, and stayed behind the time a pack that came out of a car had saved.

   This clock starts from the pack's own saved vehicle time (UDS 0x9261) plus one minute, and holds
   0x376 back until that has been read. From there it counts on, and only ever moves forward: to a
   later real time (the emulator's clock, clock_utc_s(), whatever set it) when there is one, or to a
   later saved time if the pack reports one. A real time that is behind is ignored, so without any
   real time, or with one that is wrong and behind, the pack still sees its time run on. A real time
   more than MAX_AHEAD_OF_BUILD_S past the firmware's build date is ignored too: a broken inverter
   clock (2099, 2106) would otherwise take the pack's time there for good, as it never comes back.

   A restart of the firmware leaves the pack powered, and with the time last sent in its memory, which
   is later than the one it saved. So the time last sent is kept through the restart too (in RTC
   memory, by the battery integration) and the clock starts from it when it is later. Nothing is
   stored in flash. Should the time ever have to go back, an NVROL reset clears the pack's saved
   time.

   Times are in seconds since PRODUCTION_UTC_S, the epoch the 0x376 encoding counts from. */
class RenaultZoeGen2Clock {
 public:
  enum class Source : uint8_t { None, PackSaved, KeptThroughRestart, RealTime };

  // Epoch of the 0x376 encoding: February 25, 2021 08:08:27 UTC (from ljames28's captures)
  static constexpr uint32_t PRODUCTION_UTC_S = 1614454107;

  // A real time more than this far past the build date is taken for a broken clock (5 years)
  static constexpr uint64_t MAX_AHEAD_OF_BUILD_S = 5ull * 366u * 86400u;

  /* Unix time of midnight UTC on a date written like __DATE__ ("Dec 15 2026", "Jan  5 2027"), or 0
     if it cannot be read. */
  static uint64_t utc_from_build_date(const char* date) {
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    if (date == nullptr || std::strlen(date) != 11) {
      return 0;
    }
    int month = 0;
    for (int i = 0; i < 12; i++) {
      if (std::strncmp(date, months + i * 3, 3) == 0) {
        month = i + 1;
      }
    }
    const bool digits = (date[4] == ' ' || is_digit(date[4])) && is_digit(date[5]) && is_digit(date[7]) &&
                        is_digit(date[8]) && is_digit(date[9]) && is_digit(date[10]);
    if (month == 0 || !digits) {
      return 0;
    }
    const int day = (date[4] == ' ' ? 0 : date[4] - '0') * 10 + (date[5] - '0');
    const int year = (date[7] - '0') * 1000 + (date[8] - '0') * 100 + (date[9] - '0') * 10 + (date[10] - '0');
    // Days since 1970-01-01 (the days_from_civil algorithm, years from 0 on)
    const int y = year - (month <= 2 ? 1 : 0);
    const int era = y / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = (int64_t)era * 146097 + doe - 719468;
    return days > 0 ? (uint64_t)days * 86400u : 0;
  }

  /* Encodes minutes since the epoch the way 0x376 carries them: three base-255 digits
     (ljames28: Year_seg, Hour_seg, Minutes_seg). Integer maths, so it is strictly monotonic. */
  static void encode(uint32_t minutes, uint8_t out[3]) {
    out[0] = (uint8_t)((minutes / (255u * 255u)) & 0xFF);
    out[1] = (uint8_t)((minutes / 255u) % 255u);
    out[2] = (uint8_t)(minutes % 255u);
  }

  /* Decodes the three bytes of the pack's saved vehicle time (UDS 0x9261) back into minutes.
     FF FF FF means nothing is saved. Otherwise returns false for a digit of 255, which the encoding
     never produces. */
  static bool decode(const uint8_t in[3], uint32_t* minutes) {
    if (in[0] == 0xFF && in[1] == 0xFF && in[2] == 0xFF) {
      *minutes = 0;  // Nothing saved (as after an NVROL reset): start from the epoch
      return true;
    }
    if (in[1] >= 255 || in[2] >= 255) {
      return false;
    }
    *minutes = (uint32_t)in[0] * 255u * 255u + (uint32_t)in[1] * 255u + in[2];
    return true;
  }

  /* Called once a second. utc_s is the real time in Unix seconds, or 0 while there is none. */
  void tick(uint64_t utc_s) {
    if (source != Source::None) {
      seconds++;  // Count on; the jumps below only ever move it forward
    }
    if (!pack_saved_known) {
      return;  // Nothing is sent before the pack's own time is known
    }
    raise_to(pack_floor_s(), Source::PackSaved);
    if (restart_floor_known) {
      raise_to(restart_floor_s, Source::KeptThroughRestart);
    }
    if (utc_s > PRODUCTION_UTC_S && utc_s <= latest_real_utc_s) {
      raise_to((uint32_t)(utc_s - PRODUCTION_UTC_S), Source::RealTime);
    }
  }

  // The pack's saved vehicle time (UDS 0x9261), in minutes since the epoch
  void set_pack_saved_minutes(uint32_t minutes) {
    pack_saved_minutes = minutes;
    pack_saved_known = true;
  }

  // The latest real time taken as right; by default MAX_AHEAD_OF_BUILD_S past the build date
  void set_latest_real_utc(uint64_t utc_s) { latest_real_utc_s = utc_s; }

  // The time last sent before a restart of the firmware, in seconds since the epoch
  void set_restart_floor(uint32_t seconds_since_epoch) {
    restart_floor_s = seconds_since_epoch;
    restart_floor_known = true;
  }

  // Whether 0x376 may be sent
  bool known() const { return source != Source::None; }
  Source time_source() const { return source; }
  uint32_t seconds_since_epoch() const { return seconds; }
  uint32_t minutes_since_epoch() const { return seconds / 60u; }
  uint64_t utc_s() const { return (uint64_t)PRODUCTION_UTC_S + seconds; }
  bool has_pack_saved() const { return pack_saved_known; }
  uint32_t pack_saved() const { return pack_saved_minutes; }

  static const char* source_name(Source s) {
    switch (s) {
      case Source::RealTime:
        return "real time (emulator clock)";
      case Source::KeptThroughRestart:
        return "time sent before the restart";
      case Source::PackSaved:
        return "time saved in the pack + 1 min";
      default:
        return "waiting for the time saved in the pack";
    }
  }

 private:
  static bool is_digit(char c) { return c >= '0' && c <= '9'; }

  static uint64_t latest_real_utc_from(uint64_t build_utc_s) {
    const uint64_t epoch_limit = (uint64_t)PRODUCTION_UTC_S + UINT32_MAX;  // What 32-bit seconds can hold
    if (build_utc_s == 0 || build_utc_s + MAX_AHEAD_OF_BUILD_S > epoch_limit) {
      return epoch_limit;
    }
    return build_utc_s + MAX_AHEAD_OF_BUILD_S;
  }

  uint32_t pack_floor_s() const { return (pack_saved_minutes + 1u) * 60u; }

  void raise_to(uint32_t candidate_s, Source new_source) {
    if (source == Source::None || candidate_s > seconds) {
      seconds = candidate_s;
      source = new_source;
    }
  }

  Source source = Source::None;
  uint32_t seconds = 0;
  bool pack_saved_known = false;
  uint32_t pack_saved_minutes = 0;
  bool restart_floor_known = false;
  uint32_t restart_floor_s = 0;
  uint64_t latest_real_utc_s = latest_real_utc_from(utc_from_build_date(__DATE__));
};

#endif
